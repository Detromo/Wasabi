// "Edit title, artist, album…": the tags are read on a thread, then the dialog, then the save on a thread in savers.
#include <algorithm>
#include "app.h"
#include "loudness.h"
#include "tag_box.h"

namespace {

constexpr int FIELDS = 6, TRACK = 3, YEAR = 4, FIRST = 100, HINT = 120;
constexpr int MOST_TEXT = 4000, MOST_NUMBER = 32;  // characters that can be typed
constexpr const wchar_t* YEAR_HINT = L"Four digits, such as 1998";
Str TagFields::* const MEMBER[FIELDS] = {&TagFields::title, &TagFields::artist, &TagFields::album,
                                         &TagFields::track, &TagFields::year, &TagFields::genre};

struct Form {
    const TagFields& typed;
    TagFields& now;
    bool strict_year;
    Str name, shown[FIELDS];  // as the boxes held them before anything was typed
};

Str text_of(HWND dialog, int id) {
    wchar_t text[MOST_TEXT + 100];
    GetDlgItemTextW(dialog, id, text, MOST_TEXT + 100);
    return text;
}

INT_PTR CALLBACK answers(HWND dialog, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_INITDIALOG) {
        SetWindowLongPtrW(dialog, DWLP_USER, l);
        Form& box = *reinterpret_cast<Form*>(l);
        SetWindowTextW(dialog, (L"Song details: " + box.name).c_str());
        for (int f = 0; f < FIELDS; f++) {
            SendDlgItemMessageW(dialog, FIRST + f, EM_SETLIMITTEXT, f == TRACK || f == YEAR ? MOST_NUMBER : MOST_TEXT, 0);
            SetDlgItemTextW(dialog, FIRST + f, (box.typed.*MEMBER[f]).c_str());
            box.shown[f] = text_of(dialog, FIRST + f);
        }
        // Over the window it belongs to, and all of it on that screen
        HWND owner = GetWindow(dialog, GW_OWNER);
        RECT o, d;
        MONITORINFO screen{sizeof screen, {}, {}, 0};
        GetWindowRect(owner, &o);
        GetWindowRect(dialog, &d);
        GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &screen);
        const LONG wide = d.right - d.left, high = d.bottom - d.top;
        const LONG x = std::max(screen.rcWork.left, std::min((o.left + o.right - wide) / 2, screen.rcWork.right - wide));
        const LONG y = std::max(screen.rcWork.top, std::min(o.top + (o.bottom - o.top - high) / 4, screen.rcWork.bottom - high));
        SetWindowPos(dialog, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        return TRUE;
    }
    if (m != WM_COMMAND) return FALSE;
    if (HIWORD(w) == EN_CHANGE && LOWORD(w) == FIRST + YEAR) SetDlgItemTextW(dialog, HINT, YEAR_HINT);  // none if any year goes
    if (HIWORD(w) == EN_SETFOCUS && LOWORD(w) >= FIRST && LOWORD(w) < FIRST + FIELDS) {
        // A text too long for its box shows its beginning, with the caret there; a short one stays all selected.
        // Posted, as the dialog selects all after this. Not for a click, which puts the caret where it was made
        const HWND box = HWND(l);
        const Str text = text_of(dialog, LOWORD(w));
        RECT r{};
        SIZE wide{};
        SendMessageW(box, EM_GETRECT, 0, LPARAM(&r));
        const HDC dc = GetDC(box);
        const HGDIOBJ before = SelectObject(dc, HGDIOBJ(SendMessageW(box, WM_GETFONT, 0, 0)));
        GetTextExtentPoint32W(dc, text.c_str(), int(text.size()), &wide);
        SelectObject(dc, before);
        ReleaseDC(box, dc);
        const bool too_long = wide.cx > r.right - r.left;
        if (too_long && GetKeyState(VK_LBUTTON) >= 0) {
            PostMessageW(box, EM_SETSEL, 0, 0);
            PostMessageW(box, EM_SCROLLCARET, 0, 0);
        }
        return TRUE;
    }
    if (LOWORD(w) == IDCANCEL) return EndDialog(dialog, IDCANCEL), TRUE;
    if (LOWORD(w) != IDOK) return FALSE;
    Form& box = *reinterpret_cast<Form*>(GetWindowLongPtrW(dialog, DWLP_USER));
    box.now = box.typed;
    for (int f = 0; f < FIELDS; f++) {
        Str text = text_of(dialog, FIRST + f);
        if (text == box.shown[f]) continue;
        for (wchar_t& c : text)
            if (c < 32 || (c >= 127 && c < 160)) c = L' ';  // control characters, as of a pasted tab, cannot be saved
        box.now.*MEMBER[f] = text;
    }
    const Str& year = box.now.year;
    if (box.strict_year && year != box.shown[YEAR] && !year.empty()
        && (year.size() != 4 || year.find_first_not_of(L"0123456789") != Str::npos)) {
        MessageBeep(MB_ICONWARNING);
        SetDlgItemTextW(dialog, HINT, L"Type four digits, or leave it empty");  // said beside the box it is about
        NotifyWinEvent(EVENT_SYSTEM_ALERT, GetDlgItem(dialog, HINT), OBJID_CLIENT, CHILDID_SELF);
        SendMessageW(dialog, WM_NEXTDLGCTL, WPARAM(GetDlgItem(dialog, FIRST + YEAR)), TRUE);
        return TRUE;
    }
    return EndDialog(dialog, IDOK), TRUE;
}

// A dialog template built here, so that app.rc need not hold it. Sizes are in dialog units, which follow the font.
struct Template {
    std::vector<WORD> words;
    void word(int value) { words.push_back(WORD(value)); }
    void both(DWORD value) { word(LOWORD(value)), word(HIWORD(value)); }
    void text(const wchar_t* s) {
        do word(*s);
        while (*s++);
    }
    void item(WORD kind, const wchar_t* label, DWORD style, int x, int y, int w, int h, int id) {
        if (words.size() % 2) word(0);  // each starts at a multiple of four bytes
        both(style | WS_CHILD | WS_VISIBLE), both(0);
        word(x), word(y), word(w), word(h), word(id), word(0xFFFF), word(kind);
        text(label), word(0);
        words[4]++;
    }
};

}  // namespace

bool tag_box(HWND owner, HINSTANCE instance, const Str& name, const TagFields& was, const TagFields& typed, bool strict_year, TagFields& now) {
    constexpr WORD BUTTON = 0x80, EDIT = 0x81, STATIC = 0x82;
    // The label before each box names it: for the eye, for Alt and its letter, and for a screen reader
    static const wchar_t* const LABELS[FIELDS] = {L"&Title", L"A&rtist", L"A&lbum", L"Trac&k", L"&Year", L"&Genre"};
    Template t;
    t.both(DS_MODALFRAME | DS_SETFONT | WS_POPUP | WS_CAPTION | WS_SYSMENU), t.both(0);
    t.word(0), t.word(0), t.word(0), t.word(250), t.word(148);  // how many items, x, y, width, height
    t.word(0), t.word(0), t.text(L"Song details"), t.word(9), t.text(L"Segoe UI");
    for (int f = 0; f < FIELDS; f++) {
        const int y = 8 + f * 19, wide = f == TRACK || f == YEAR ? 40 : 196;
        t.item(STATIC, LABELS[f], SS_LEFT, 7, y + 2, 36, 9, -1);
        // No higher than its text needs: Windows writes at the top of a box
        t.item(EDIT, L"", WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, 47, y + 1, wide, 11, FIRST + f);
        if (f == YEAR && strict_year) t.item(STATIC, YEAR_HINT, SS_LEFT, 92, y + 2, 150, 9, HINT);
    }
    t.item(BUTTON, L"&Save", BS_DEFPUSHBUTTON | WS_TABSTOP, 139, 127, 50, 14, IDOK);
    t.item(BUTTON, L"Cancel", BS_PUSHBUTTON | WS_TABSTOP, 193, 127, 50, 14, IDCANCEL);
    Form box{typed, now, strict_year, name, {}};
    std::vector<DWORD> aligned((t.words.size() + 1) / 2);
    memcpy(aligned.data(), t.words.data(), t.words.size() * sizeof(WORD));
    return DialogBoxIndirectParamW(instance, reinterpret_cast<DLGTEMPLATE*>(aligned.data()), owner, answers, LPARAM(&box)) == IDOK
        && std::any_of(MEMBER, MEMBER + FIELDS, [&](auto m) { return was.*m != now.*m; });
}

// ---- the window's side

namespace {

struct Read {  // what a thread found in the file
    int request;
    TrackId id;
    Str path, why;
    TagFields fields;
    bool strict_year;
};

struct Tagged {
    TrackId id;
    Str path, error;
    bool saved = false, strict_year = false;
    TagFields was, typed;  // for the dialog again, if it fails
    Tags tags;             // read anew
    App::Released released;
    int token = 0;  // if it is another by now, something else was asked to play or stop
};

bool same_file(const Str& a, const Str& b) { return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL; }
Str file_of(const Str& path) { return path.substr(path.find_last_of(L'\\') + 1); }
bool ends_with(const Str& path, const wchar_t* ending) {
    const size_t n = wcslen(ending);
    return path.size() > n && same_file(path.substr(path.size() - n), ending);
}
bool listed(const App& a, TrackId id) { return std::find(a.list.tracks.begin(), a.list.tracks.end(), id) != a.list.tracks.end(); }
bool has(const Str& text, const wchar_t* part) { return text.find(part) != Str::npos; }

bool id3_24(const Str& path) {  // the one kind of MP3 tag that takes more than four digits for a year
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    char head[4] = {};
    DWORD got = 0;
    ReadFile(file, head, 4, &got, nullptr);
    CloseHandle(file);
    return got == 4 && !memcmp(head, "ID3\x04", 4);
}

// A refusal about what is inside the file means nothing to most people: they are told what it comes to
constexpr const wchar_t* UNSAFE = L"Wasabi cannot safely edit this file";
bool about_the_inside(const Str& why) { return !has(why, L"kept as") && (has(why, L"tag") || has(why, L"inside")); }

Str not_saved(const Str& path, const Str& error, bool closing) {
    const bool kept = has(error, L"kept as");  // then something was changed, and the reason names where it is
    Str text = L"The changes to " + file_of(path) + L" were not saved. " + (about_the_inside(error) ? Str(UNSAFE) : error) + L".";
    if (closing) {  // no trying again now
        if (!kept) text += L" Wasabi is closing, so please make the changes again next time.";
    } else if (has(error, L"Another program is using")) text += L" Close that program and try again.";
    else if (has(error, L"not enough room")) text += L" Free some space on the disk and try again.";
    else if (has(error, L"read-only")) text += L" Untick Read-only in the file's properties and try again.";
    else if (has(error, L"does not allow")) text += L" Check that you may change files in that folder.";
    else if (has(error, L"meanwhile")) text += L" Try again.";
    if (!kept) text += L" Wasabi did not change the song.";
    return text;
}

// The dialog, and after Save the save itself
void editor(App& a, TrackId id, const Str& path, const TagFields& was, const TagFields& typed, bool strict_year) {
    a.cancel_edit();
    TagFields now;
    a.asking = true;
    const bool save = tag_box(a.window, a.instance, file_of(path), was, typed, strict_year, now);
    a.asking = false;
    if (a.closing) return;
    if (a.leaving) {  // the window was asked to close meanwhile: nothing starts now
        EnableWindow(a.window, FALSE);  // closing the dialog enabled it
        if (save) a.tell_box(L"The changes to " + file_of(path) + L" were not saved. Wasabi is closing.");
        return a.close_if_done();
    }
    if (!save || a.busy(id)) return;  // a lot can happen while a dialog is open: the list may be another one by now
    if (a.tagging.empty() && a.converting.empty() && !a.saving) {  // all have ended
        for (auto& thread : a.savers) thread.join();
        a.savers.clear();
    }
    if (a.measuring && std::any_of(a.meter_todo.begin(), a.meter_todo.end(), [&](const Track& t) { return same_file(t.audio(), path); }))
        a.owed.push_back(path);
    std::vector<Track> songs{a.list.at(id)};  // what was measured of this file goes over to its new date and size
    for (TrackId one : a.list.tracks)
        if (one != id && same_file(a.list.at(one).audio(), path)) songs.push_back(a.list.at(one));
    const App::Released released = a.release(id);
    // Kept as the place to go on from, so that it is not lost if Wasabi is closed during the save
    if (released.at >= 0) a.resume = released.track, a.resume_at = released.at;
    a.tagging.push_back(path);
    LoudnessScan* loud = a.meter.get();  // it and the store live until this thread has been joined
    a.savers.emplace_back([=, store = a.loudness.get(), window = a.window, wait = a.tag_ms, token = a.token] {
        auto* done = new Tagged{id, path, {}, false, strict_year, was, now, {}, released, token};
        if (loud) loud->release(path, 5000);  // can take that long: never on the window's thread
        Sleep(wait);
        store->wait(5000);
        std::vector<std::pair<const Track*, Loudness>> measured;
        for (const Track& song : songs)
            if (Loudness known; store->find(song, known)) measured.emplace_back(&song, known);
        for (int tries = 0; tries < 10; tries++) {  // a thread may still be closing the file
            done->saved = write_tags(path, was, now, done->error);
            if (done->saved || done->error != L"Another program is using the file") break;
            Sleep(50);
        }
        if (Stamp stamp; done->saved && stamp_of(path, stamp))
            for (const auto& [song, known] : measured) store->put(*song, stamp, known);
        done->tags = read_tags(path);
        if (!PostMessageW(window, WM_TAGGED, 0, LPARAM(done))) delete done;
    });
    a.scan();  // release() stopped it
    a.show();
    if (a.problem.empty()) a.message.clear();  // note_shown says that it is saving, until it has
    a.message_news();
    a.dirty_live();
}

}  // namespace

bool App::saving_tags(TrackId id) {
    const Str& file = list.at(id).audio();
    return std::any_of(tagging.begin(), tagging.end(), [&](const Str& one) { return same_file(one, file); });
}

Str App::no_tags(TrackId id) {  // no look at the disk: the menu must not wait
    const Track& t = list.at(id);
    if (t.piece()) return L" (not for part of a larger file)";
    if (recorder && same_file(t.path, recorder->path())) return L" (being recorded)";
    for (const Str& wav : converting)
        if (same_file(wav, t.path)) return L" (being made into FLAC)";
    if (!ends_with(t.path, L".mp3") && !ends_with(t.path, L".flac")) return L" (MP3 and FLAC only)";
    return saving_tags(id) ? L" (still saving)" : L"";
}

void App::edit_tags(TrackId id) {  // the one the menu was opened on
    if (id < 0 || !listed(*this, id) || refused({id}) || busy(id)) return;
    reading = true;  // note_shown says so
    if (problem.empty()) message.clear();
    message_news();
    dirty_live();
    // On a thread that nothing waits for: a drive that is away can hold it for a long time
    std::thread([request = ++asked, id, path = list.at(id).path, window = window, wait = ask_ms] {
        auto* found = new Read{request, id, path, {}, {}, false};
        Sleep(wait);
        if (read_tag_fields(path, found->fields, found->why)) found->strict_year = ends_with(path, L".mp3") && !id3_24(path);
        if (!PostMessageW(window, WM_TAGS_READ, 0, LPARAM(found))) delete found;
    }).detach();
}

void App::tags_read(void* result) {
    std::unique_ptr<Read> found(static_cast<Read*>(result));
    const TrackId id = found->id;
    if (found->request != asked || closing) return;
    GUITHREADINFO gui{};
    gui.cbSize = sizeof gui;
    if (GetGUIThreadInfo(GetCurrentThreadId(), &gui) && (gui.flags & GUI_INMENUMODE)) {
        // A menu was opened while the file was read, and this runs inside its loop: end it, and come back after
        EndMenu();
        if (PostMessageW(window, WM_TAGS_READ, 0, LPARAM(found.get()))) found.release();
        return;
    }
    reading = false;
    message_news();
    dirty_live();
    // Nor over a question that waits for an answer
    if (leaving || asking || GetLastActivePopup(window) != window || !listed(*this, id) || list.at(id).path != found->path) return;
    if (!found->why.empty())  // each fits the two lines of the window
        return say(about_the_inside(found->why) ? Str(UNSAFE) + L". It was not changed."
                   : has(found->why, L"read-only") ? found->why + L". Untick Read-only in its properties" : found->why);
    if (busy(id)) return;
    editor(*this, id, found->path, found->fields, found->fields, found->strict_year);
}

void App::tell_box(const Str& text) {
    boxes++;
    MessageBoxW(window, text.c_str(), L"Wasabi", MB_ICONWARNING);
    boxes--;
    if (closing) return;
    if (leaving) EnableWindow(window, FALSE);  // closing the box enabled it
    close_if_done();
}

void App::close_if_done() {
    if (leaving && !closing && !boxes && !asking && tagging.empty() && converting.empty()) DestroyWindow(window);
}

void App::tags_saved(void* result) {
    std::unique_ptr<Tagged> done(static_cast<Tagged*>(result));
    auto saving_it = std::find(tagging.begin(), tagging.end(), done->path);
    if (saving_it != tagging.end()) tagging.erase(saving_it);
    if (closing) return;
    if (done->saved) {
        for (const auto* rows : {&list.tracks, &undone.tracks})
            for (TrackId id : *rows)
                if (Track& t = list.at(id); !t.piece() && same_file(t.path, done->path)) t.tags = done->tags, t.scanned = t.seconds >= 0;
        const bool here = selected() == done->id;
        if ((set.sort == L"title" || set.sort == L"album") && !list.folder.empty() && !edit) {  // as after a scan
            const int row = top_row;
            list.arrange();
            refilter();  // brings the selected row into view
            if (!here && (chosen < row || chosen >= row + room())) scroll(row - top_row);
        }
    }
    const Released& was = done->released;
    // Not if something else was asked for meanwhile, the row was taken off, or the window is only waiting to close
    if (was.at >= 0 && !leaving && !playing && !recorder && token == done->token && current == was.track)
        play(was.track, was.at, was.paused, false);
    if (after_save >= 0 && !saving_tags(after_save)) {  // its turn came during the save
        const TrackId id = after_save;
        after_save = -1;
        if (!leaving && !playing && !recorder && token == after_save_token && listed(*this, id)) follow(id);
    }
    if (was.cut && !leaving) cut_load();
    plan_next();
    scan();
    // The scan was to measure it: now it can
    if (std::erase_if(owed, [&](const Str& one) { return same_file(one, done->path); }) && !leaving) {
        Loudness known;
        if (!measuring) measure(false);
        else if (!loudness->find(list.at(done->id), known)) {
            meter->start({list.at(done->id)});
            meter_todo.push_back(list.at(done->id));
        }
    }
    name_window();
    show();
    dirty_all();
    if (done->saved && done->error.empty()) say(L"Song details saved");
    else {
        if (problem.empty()) message.clear();
        dirty_live();
        if (IsIconic(window)) show_window();
        tell_box(done->saved ? done->error + L"." : not_saved(done->path, done->error, leaving));
        // Again, with what was typed. Not if the message is about where a file is now
        if (!done->saved && !has(done->error, L"kept as") && !closing && !leaving && !asking && !busy(done->id))
            return editor(*this, done->id, done->path, done->was, done->typed, done->strict_year);
    }
    close_if_done();
}
