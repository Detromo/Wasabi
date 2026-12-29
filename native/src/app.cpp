// Start, Windows messages and everything the buttons and keys do.
#define _WIN32_WINNT 0x0A00
#include "app.h"
#include "cue.h"
#include "flac_write.h"
#include <windowsx.h>
#include <commdlg.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <mmdeviceapi.h>
#include <algorithm>
#include <cwctype>
#include <map>

// The C++ library's name decoder is only for crash messages; without it the program is 134 KB smaller.
extern "C" char* __cxa_demangle(const char*, char*, size_t*, int* status) {
    if (status) *status = -1;
    return nullptr;
}

constexpr UINT WM_SCANNED = WM_APP + 3, WM_SAVED = WM_APP + 4;
enum Timer { T_TICK = 1, T_MESSAGE, T_FILES, T_MIC, T_SLEEP, T_NOTE };
static const int SLEEPS[] = {0, 15, 30, 45, 60, 90};  // minutes
static const wchar_t* const CLASS = L"WorkstationRecorder";
static const struct { const wchar_t* name; int db[BANDS]; } PRESETS[] = {
    {L"Flat", {}}, {L"Voice", {-10, -6, -2, 0, 1, 4, 4, 1, 0, -2}}, {L"Bass", {7, 6, 4, 1}},
    {L"Treble", {0, 0, 0, 0, 0, 1, 3, 5, 6, 6}}, {L"Loudness", {6, 4, 1, 0, -1, 0, 1, 3, 5, 5}}};
static const double SPEEDS[] = {0.75, 1, 1.25, 1.5, 1.75, 2};
static const wchar_t* const HOTKEYS[] = {L"Ctrl+Alt+R", L"Ctrl+Alt+F9", L"Ctrl+Shift+F9", L"off"};
static App* app;

// The speaker Windows plays on, where other programs are heard. Empty if Windows does not say
static Str default_speaker() {
    static const PROPERTYKEY NAME = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};
    IMMDeviceEnumerator* all = nullptr;
    IMMDevice* device = nullptr;
    IPropertyStore* store = nullptr;
    PROPVARIANT v;
    PropVariantInit(&v);
    Str name;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&all))) &&
        SUCCEEDED(all->GetDefaultAudioEndpoint(eRender, eConsole, &device)) && SUCCEEDED(device->OpenPropertyStore(STGM_READ, &store)) &&
        SUCCEEDED(store->GetValue(NAME, &v)) && v.vt == VT_LPWSTR && v.pwszVal) name = v.pwszVal;
    PropVariantClear(&v);
    if (store) store->Release();
    if (device) device->Release();
    if (all) all->Release();
    return name;
}

static Str folder_of(const Str& path) { return path.substr(0, path.find_last_of(L'\\')); }
static Str file_name(const Str& path) { return path.substr(path.find_last_of(L'\\') + 1); }
static bool same(const Str& a, const Str& b) { return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL; }
static bool is_folder(const Str& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && a & FILE_ATTRIBUTE_DIRECTORY;
}
static bool is_list(const Str& p) {
    size_t dot = p.rfind(L'.');
    return dot != Str::npos && (same(p.substr(dot), L".m3u") || same(p.substr(dot), L".m3u8") || same(p.substr(dot), L".pls"));
}
// What messages call a track: a cue track has no file name of its own
static Str called(const Track& t) { return t.piece() ? t.label() : file_name(t.path); }
static bool on_network(const Str& path) { return !path.compare(0, 2, L"\\\\") || GetDriveTypeW(path.substr(0, 3).c_str()) == DRIVE_REMOTE; }
static void add_gains(Tags& tags, const Tags& file) {  // gain from the sound file where a cue sheet says nothing
    for (float Tags::*field : {&Tags::gain, &Tags::peak, &Tags::album_gain, &Tags::album_peak})
        if (std::isnan(tags.*field)) tags.*field = file.*field;
}

// ---- playback

Source App::source(TrackId id, int number) {  // of a cue track that was resolved; if not, a file that cannot be read
    Track& t = list.at(id);
    return {number, t.audio(), gain_of(t), piece_of(t)};
}

Sound App::sound() const {
    Sound s;
    s.volume = int(set.volume * sleep_level + 0.5);
    s.leveller = set.leveller;
    s.speed = set.speed;
    s.balance = set.balance;
    s.fade = set.fade;
    if (set.eq) {
        std::copy(set.eq_bands, set.eq_bands + BANDS, s.bands);
        s.preamp = set.preamp;
    }
    return s;
}

void App::play(TrackId id, double at, bool paused, bool by_user) {
    if (recorder) return say(L"Locked while recording");
    if (id < 0) return say(L"Nothing to play");
    drop(Note::Music);  // it plays again, whatever asked for it
    if (by_user) stay_awake();
    if (by_user) {
        failures = 0;
        list.reshuffle(id);
    }
    list.resolve(id);  // a cue track whose sheet was not read yet
    if (saving_tags(id)) {  // opening it now would stop the save
        if (by_user) token++;  // asked for something: a save that ends now does not play the old one again
        else stop(), after_save = id, after_save_token = token;  // its turn comes when it is saved
        return say(L"Still saving the song details");
    }
    current = id;
    keep_last = false;
    cut_show(id);
    cut_check();
    if (by_user && !at && id == resume) at = resume_at;
    resume = -1;
    if (!at) at = set.cut && cursor ? cursor : std::max(0.0, from);
    playing = true;
    drag_seconds = NONE;
    send_sound();
    const Source s = source(id, now_token = ++token);
    now_gain = s.gain;
    player->play(s, at, paused);
    set_marks(from, to);  // also loops and plans the next track
    if (!list.at(id).scanned) scan();
    show();
}

// Tell the player what comes after this track, so that it can join them without a gap.
void App::plan_next() {
    next = !playing || stop_after || from >= 0 || to >= 0 ? -1 : list.step(current, 1, true, true);
    // A cue track whose sheet is not read yet waits for the scan: reading it here could hold up the window
    if (next >= 0 && (list.at(next).seconds == UNREADABLE || list.at(next).audio().empty() || saving_tags(next))) next = -1;
    if (next < 0) return player->queue_next(nullptr);
    Source s = source(next, next_token = ++token);
    next_gain = s.gain;
    player->queue_next(&s);
}

void App::audio_event(WPARAM event, int number) {
    if (event == AUDIO_WAVE) {
        if (open(Panel::Cut)) dirty({0, top(Panel::Cut), float(W), skin().cut_height});
        return;
    }
    if (event == AUDIO_RECORDER) {
        if (!recorder) return;
        if (!recorder->error().empty()) return stop_recording();
        Str note = recorder->take_note();
        if (!note.empty()) say(note);
        return show();
    }
    if (!playing) return;
    if (event == AUDIO_NEXT) {
        if (next < 0 || number != next_token) return;
        list.step(current, 1, true);
        bool along = selected() == current || selected() < 0;
        failures = 0;
        current = next;
        now_token = number;
        now_gain = next_gain;
        cursor = 0;
        if (along) select(current);
        cut_show(current);
        plan_next();
        return show();
    }
    if (event == AUDIO_BAD_FILE && next >= 0 && number == next_token) {  // found out ahead of time
        list.at(next).seconds = UNREADABLE;
        next = -1;
        return;
    }
    if (number != now_token) return;  // from something stopped a moment ago
    TrackId following = -1;
    if (event == AUDIO_NO_DEVICE) say(L"Cannot play: no working speaker or headphones");
    else if (event == AUDIO_END) {
        failures = 0;
        if (!stop_after) following = readable(list.step(current, 1, true));
        else say(L"Stopped after this track");
    } else {
        failures++;
        say(L"Skipped, cannot read: " + called(list.at(current)));
        if (failures < int(list.tracks.size())) following = readable(list.step(current, 1, false));
    }
    following >= 0 ? follow(following) : stop();
}

// A cue row whose sheet is not read yet is read here. One that cannot be is passed, and so is one on a network drive:
// reading those could hold up the window, row after row.
TrackId App::readable(TrackId id) {
    for (size_t passed = 0; id >= 0; passed++) {
        if (list.at(id).audio().empty() && !on_network(list.at(id).path)) list.resolve(id);
        if (!list.at(id).audio().empty()) break;
        if (passed >= list.tracks.size()) return -1;
        say(L"Skipped, cannot read: " + called(list.at(id)));
        id = list.step(id, 1, false);
    }
    return id;
}

// Move on to another track; the selection comes along if it was on the old one.
void App::follow(TrackId id) {
    if (selected() == current || selected() < 0) select(id);
    cursor = 0;
    play(id, 0, false, false);
}
void App::halt(bool wait) {
    player->stop(wait);
    playing = false;
    next = -1;
}
void App::play_key() {
    if (playing && player->paused()) return pause();
    play(playing ? current : set.cut && cut_track >= 0 ? cut_track : selected());
}
void App::pause() {
    if (recorder) recorder->pause(!recorder->paused());
    else if (playing) {
        if (player->paused()) stay_awake();
        if (player->paused() && to > 0 && player->seconds() > to - 0.005) seek(std::max(0.0, from));
        player->pause(!player->paused());
    } else {
        token++;  // Pause while a save has let go of the file: it does not play again
        return;
    }
    show();
}
void App::stop() {
    if (recorder) return stop_recording();
    halt();
    token++;  // something was asked for: a save of tags that ends now does not play again
    stop_after = false;
    show();
}
void App::toggle_stop_after() {
    if (!playing) return say(L"Play a file first");
    stop_after = !stop_after;
    plan_next();
    say(stop_after ? L"Stops when this track ends" : L"Goes on after this track");
}
void App::skip(int delta) {
    failures = 0;
    if (recorder) return say(L"Locked while recording");
    stay_awake();
    TrackId id = list.step(current, delta, false);
    if (id >= 0) follow(id);
}
void App::seek(double seconds) {
    if (!playing) return;
    stay_awake();
    double all = list.at(current).seconds;
    player->seek(std::max(0.0, all > 0 ? std::min(seconds, all - 0.2) : seconds));
    dirty_live();
}
void App::set_volume(int v) {
    stay_awake(L"Sleep timer off");
    set.volume = std::clamp(v, 0, 100);
    send_sound();
    dirty_slider(skin().volume);
    if (skin().volume_text.x >= 0) dirty({skin().volume_text.x - 30, skin().volume_text.y - 6, 32, 12});
}
void App::set_speed(int delta) {
    int i = int(std::find(SPEEDS, SPEEDS + 6, set.speed) - SPEEDS);
    set.speed = SPEEDS[std::clamp(i + delta, 0, 5)];
    send_sound();
    dirty(skin().speed, 4);
}
void App::mute() {
    int before = set.volume;
    set_volume(before ? 0 : volume_before);
    if (before) volume_before = before;
}

// ---- equalizer

Str App::preset() const {
    for (auto& p : PRESETS)
        if (std::equal(p.db, p.db + BANDS, set.eq_bands)) return p.name;
    for (auto& [name, db] : own_presets())
        if (std::equal(db.begin(), db.begin() + BANDS, set.eq_bands) && db[BANDS] == set.preamp) return name;
    return L"Custom";
}
std::vector<std::pair<Str, std::vector<int>>> App::own_presets() const {
    std::vector<std::pair<Str, std::vector<int>>> out;
    for (size_t i = 0, end; (end = set.presets.find(L';', i)) != Str::npos; i = end + 1) {
        Str one = set.presets.substr(i, end - i);
        size_t mid = one.find(L'=');
        if (mid == Str::npos || !mid) continue;
        std::vector<int> db;
        for (const wchar_t* p = one.c_str() + mid; *p && db.size() <= BANDS;) {
            wchar_t* rest;
            db.push_back(std::clamp(int(wcstol(p + 1, &rest, 10)), -EQ_MOST, EQ_MOST));
            if (rest == p + 1 || (*rest && *rest != L',')) break;
            p = rest;
        }
        if (db.size() == BANDS + 1) out.emplace_back(one.substr(0, mid), std::move(db));
    }
    return out;
}
void App::save_preset(const Str& given, bool remove) {
    Str name;
    for (wchar_t c : given) if (c >= L' ' && c != L'=' && c != L';' && (c != L' ' || !name.empty())) name += c;
    while (!name.empty() && name.back() == L' ') name.pop_back();
    if (name.empty()) return say(L"Type a name");
    for (auto& p : PRESETS)
        if (same(p.name, name) || same(name, L"Custom")) return say(L"That name is taken. Type another");
    auto all = own_presets();
    all.erase(std::remove_if(all.begin(), all.end(), [&](auto& p) { return same(p.first, name); }), all.end());
    if (!remove) {
        if (all.size() >= 50) return say(L"No room for more than 50 settings");
        std::vector<int> db(set.eq_bands, set.eq_bands + BANDS);
        db.push_back(set.preamp);
        all.emplace_back(name, std::move(db));
    }
    set.presets.clear();
    for (auto& [one, db] : all) {
        set.presets += one;
        for (size_t i = 0; i < db.size(); i++) set.presets += (i ? L"," : L"=") + std::to_wstring(db[i]);
        set.presets += L";";
    }
    cancel_edit();
    set.save(data + L"\\recorder.json");
    say((remove ? L"Removed " : L"Saved ") + name);
    dirty(B_EQ_PRESET);
}
void App::use_eq() {
    send_sound();
    if (open(Panel::Eq)) dirty({0, top(Panel::Eq), float(W), float(EQ_H)});
}
void App::set_fader(int i, int value) {
    int most = i > BANDS ? 100 : EQ_MOST;
    value = std::clamp(value, -most, most);
    if (value == fader(i)) return;
    Str was = preset();
    (i < BANDS ? set.eq_bands[i] : i == BANDS ? set.preamp : set.balance) = value;
    if (i <= BANDS && !set.eq) {  // moving a slider switches it on
        set.eq = true;
        return use_eq();
    }
    send_sound();
    dirty({eq_x(i) - 14, top(Panel::Eq) + 24, 28, EQ_H - 36.f}, 3);
    if (preset() != was) dirty(B_EQ_PRESET);
}
static int popup(HWND window, HMENU menu, int x, int y) {
    int choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, x, y, 0, window, nullptr);
    DestroyMenu(menu);
    return choice;
}
static void add(HMENU menu, int id, const Str& text, bool checked = false, bool enabled = true) {
    AppendMenuW(menu, MF_STRING | (checked ? MF_CHECKED : 0) | (enabled ? 0 : MF_GRAYED), id, text.c_str());
}
static void add_menu(HMENU menu, HMENU child, const wchar_t* text) { AppendMenuW(menu, MF_POPUP, UINT_PTR(child), text); }
static void add_line(HMENU menu) { AppendMenuW(menu, MF_SEPARATOR, 0, nullptr); }
static Str escaped(Str s) {  // & marks a shortcut letter in menus
    for (size_t i = 0; (i = s.find(L'&', i)) != Str::npos; i += 2) s.insert(i, 1, L'&');
    return s;
}
static POINT below(App& a, ButtonId id) {
    Box b{};
    a.place(id, b);
    POINT p{a.u(b.x), a.u(b.y + b.h)};
    ClientToScreen(a.window, &p);
    return p;
}
void App::eq_menu() {
    HMENU menu = CreatePopupMenu();
    for (int i = 0; i < 5; i++) add(menu, i + 1, PRESETS[i].name, preset() == PRESETS[i].name);
    auto own = own_presets();
    HMENU gone = CreatePopupMenu();
    if (!own.empty()) add_line(menu);
    for (size_t i = 0; i < own.size(); i++) {
        add(menu, 100 + int(i), escaped(own[i].first), preset() == own[i].first);
        add(gone, 200 + int(i), escaped(own[i].first));
    }
    add_line(menu);
    add(menu, 50, L"Save these levels as…");
    if (own.empty()) DestroyMenu(gone);
    else add_menu(menu, gone, L"Remove");
    POINT p = below(*this, B_EQ_PRESET);
    int choice = popup(window, menu, p.x, p.y);
    if (!choice) return;
    if (choice >= 200) return save_preset(own[choice - 200].first, true);
    if (choice >= 100) {
        std::copy(own[choice - 100].second.begin(), own[choice - 100].second.begin() + BANDS, set.eq_bands);
        set.preamp = own[choice - 100].second[BANDS];
        set.eq = true;
        return use_eq();
    }
    if (choice == 50) {
        float x = skin().head.x, y = top(Panel::Eq) + skin().head.y;
        edit_box(EDIT_PRESET, {u(x), u(y - 8), u(x + 130), u(y + 8)}, preset() == L"Custom" ? L"My sound" : preset(), 9, Face::Normal, false);
        return say(L"Type a name and press Enter");
    }
    std::copy(PRESETS[choice - 1].db, PRESETS[choice - 1].db + BANDS, set.eq_bands);
    set.eq = set.eq || choice > 1;
    use_eq();
}

// ---- recording

void App::record() {
    if (recorder) return stop_recording();
    halt(true);
    clipped = false;
    level = level_peak = 0;
    taping = {set.record_stereo, set.record_48k, set.record_playing, L""};  // other programs play on Windows' default speaker
    taping_flac = set.record_flac;
    recorder = std::make_unique<Recorder>(window, out, set.mic, taping);
    if ((note != Note::Flac && note != Note::Folder) || !problem.empty()) dismiss();  // the record hotkey does not say that it was seen
    const bool stopped = stop_measuring();
    if (stopped) say(L"Stopped measuring to record");
    ask_mic();
    if (!taping.playing) SetTimer(window, T_MIC, 1000, nullptr);  // muted in Windows? Also asked in the background and in a pause
    else {
        const Str start = L"Recording other programs, not Wasabi", speaker = default_speaker();
        const Str heard = start + L". Heard on: " + speaker;
        if (!stopped) say(!speaker.empty() && fits(heard) ? heard : start);  // else that stays readable
    }
    show();
}
void App::stop_recording() {
    auto done = std::move(recorder);
    KillTimer(window, T_MIC);
    Str path = done->stop(), error = done->error();
    level = level_peak = 0;
    ask_mic();  // back to the chosen microphone
    drop(Note::Recording);
    if (!path.empty()) {
        add_file(path, done->seconds());
        cut_follow();
    }
    show();
    if (!error.empty()) fail(path.empty() ? L"Cannot record" : L"Recording stopped", error);
    else say(path.empty() ? L"Nothing was recorded" : L"Saved " + file_name(path) + (taping_flac ? L". Making the FLAC\u2026" : L""));
    if (taping_flac && !path.empty()) make_flac(path);
}
void App::ask_mic(int level, int muted) {
    if (mic_unused()) return;
    mic->ask(watched_mic(recorder ? recorder->mic_id() : Str(), set.mic), level, muted);
}
// List and select a file this program just made, if its folder is open.
void App::add_file(const Str& path, double seconds) {
    if (!same(list.folder, folder_of(path))) return;
    TrackId id = list.add(path, seconds);
    wchar_t text[200];
    GetWindowTextW(find_box, text, 200);
    auto found = list.find(text);
    if (std::find(found.begin(), found.end(), id) == found.end()) SetWindowTextW(find_box, L"");
    after_list(id);
}

// ---- FLAC: the WAV is listed at once and becomes a FLAC on a thread in savers

struct Converted { Str wav, flac, error; };
static ULONGLONG size_of(const Str& file) {
    WIN32_FILE_ATTRIBUTE_DATA about;
    if (!GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &about)) return 0;
    return ULONGLONG(about.nFileSizeHigh) << 32 | about.nFileSizeLow;
}
void App::make_flac(const Str& wav) {
    ULONGLONG need = spare + size_of(wav);  // a FLAC is never much larger than its WAV
    for (const Str& other : converting) need += size_of(other);
    ULARGE_INTEGER room;
    if (GetDiskFreeSpaceExW((folder_of(wav) + L"\\").c_str(), &room, nullptr, nullptr) && room.QuadPart < need) return no_flac(L"the disk is nearly full");
    converting.push_back(wav);
    savers.emplace_back([wav, this] {
        auto* done = new Converted{wav, {}, {}};
        done->flac = flac_from_wav(wav, done->error, &flac_quit);
        if (!PostMessageW(window, WM_CONVERTED, 0, LPARAM(done))) delete done;
    });
    dirty_live();
}
void App::no_flac(const Str& why) {
    Str text = L"Not made into FLAC. Your recording is safe as a WAV file";
    keep(fits(text + L": " + why) ? text + L": " + why : text, Note::Flac);
}
void App::converted(void* result) {
    std::unique_ptr<Converted> done(static_cast<Converted*>(result));
    auto making = std::find(converting.begin(), converting.end(), done->wav);
    if (making != converting.end()) converting.erase(making);
    auto ends = [&] { close_if_done(); };  // the window may be waiting for this one to close
    dirty_live();
    if (done->flac.empty()) {  // and no second try
        if (!closing) no_flac(done->error);
        return ends();
    }
    std::vector<TrackId> rows;  // every row of that WAV: listed, kept for Ctrl+Z, or open
    auto look = [&](TrackId id) {
        if (id >= 0 && same(list.at(id).path, done->wav) && std::find(rows.begin(), rows.end(), id) == rows.end()) rows.push_back(id);
    };
    for (TrackId id : list.tracks) look(id);
    const size_t listed = rows.size();
    for (TrackId id : undone.tracks) look(id);
    look(current);
    look(cut_track);
    Released was;
    if (!rows.empty() && !closing) was = release(rows[0]);  // a WAV that was playing goes only once it is let go of
    bool kept = GetFileAttributesW(done->wav.c_str()) != INVALID_FILE_ATTRIBUTES, added = false;
    if (!kept) {  // as after a rename: the same row, and the bookmarks go along
        auto times = marks->of(done->wav);
        if (!times.empty()) marks->put(done->wav, {}), marks->put(done->flac, times);
        for (TrackId id : rows) list.at(id).path = done->flac;
        if (listed && list.folder.empty()) edited();
    }
    if ((kept || !listed) && same(list.folder, folder_of(done->flac))) added = list.add(done->flac) >= 0;
    if (closing) return;
    if (added) after_list();
    else {  // only a name changed: what is typed or selected stays
        if (!kept && listed && set.own_list) keep_lists();
        plan_next();
        scan();
        dirty_all();
    }
    if (was.at >= 0) play(was.track, was.at, was.paused, false);
    if (was.cut) cut_load();
    say(kept ? Str(L"FLAC saved. The WAV could not be deleted") : L"Saved " + file_name(done->flac));
    ends();
}
// Closing waits for a FLAC that is being made, and takes its result: the list and bookmarks must name the new file
void App::finish_flacs() {
    if (converting.empty()) return;
    for (auto& t : savers) t.join();
    savers.clear();
    for (MSG m; PeekMessageW(&m, window, WM_CONVERTED, WM_CONVERTED, PM_REMOVE);) converted(reinterpret_cast<void*>(m.lParam));
}
void App::stop_keeping_place() {
    if (!playing) return;
    resume = current, resume_at = player->seconds();
    halt(true);
    show();
}
// The window was asked to close. With a FLAC to make it stays, silent and saved, until that is done: the window goes
// on answering, so Windows can still say that it shuts down.
bool App::finish_first() {
    if (leaving) return true;
    if (recorder && (taping_flac || !converting.empty() || !tagging.empty())) stop_recording();  // the window takes no input while it waits
    if (converting.empty() && tagging.empty() && !boxes) return false;
    leaving = true;
    stop_keeping_place();
    save_state();
    if (shaded) shaded = false, resize();  // the strip has no room for it
    show_window();
    if (!tagging.empty()) keep(L"Saving the song details\u2026", Note::Closing);
    else if (!converting.empty()) keep(L"Finishing the FLAC\u2026", Note::Closing);
    EnableWindow(window, FALSE);
    return true;
}

// ---- sleep timer

void App::set_sleep(int minutes) {
    sleep_minutes = minutes;
    sleeper.end = minutes ? GetTickCount64() + ULONGLONG(minutes) * minute_ms : 0;
    sleep_level = 1;
    send_sound();
    sleep_tick();
}
void App::sleep_tick() {
    ULONGLONG now = GetTickCount64();
    if (sleeper.over(now)) {
        token++;  // a save of tags that ends now does not play again
        if (recorder) keep(L"Sleep time is up. Recording goes on until you stop it", Note::Recording);  // a recording is never touched
        else if (playing) {
            resume = current, resume_at = player->seconds();  // Play goes on here, also after a restart
            stop();
            keep(L"Sleep timer stopped the music", Note::Music);
        } else say(L"Sleep timer: time is up");
        return set_sleep(0);  // full loudness again, for the next Play
    }
    double level = recorder ? 1 : sleeper.level(now);
    if (level != sleep_level) sleep_level = level, send_sound();
    const int minutes = sleeper.end ? int((sleeper.end - now + minute_ms - 1) / minute_ms) : 0;
    if (minutes != sleep_shown) sleep_shown = minutes, dirty_live();
    if (!sleeper.end) KillTimer(window, T_SLEEP);
    else {  // for the fade, and when the number of minutes changes. Never long: a timer may not count the PC's sleep
        unsigned wait = std::min({sleeper.wait(now), unsigned((sleeper.end - now - 1) % minute_ms) + 1, 60000u});
        SetTimer(window, T_SLEEP, std::max(1u, wait), nullptr);
    }
}
void App::stay_awake(const wchar_t* why) {
    if (recorder || !sleeper.end || sleeper.level(GetTickCount64()) >= 1) return;
    set_sleep(0);
    say(why);
}

// ---- loudness

// The whole album as one, if every file of it in the list is known and measured. A folder that is not all read yet may
// hold more of the album.
bool App::album_loudness(const Track& t, Loudness& out) {
    if (t.tags.album.empty()) return false;
    const Str folder = folder_of(t.audio());
    std::vector<Track> members;
    for (TrackId id : list.tracks) {
        const Track& other = list.at(id);
        if (!other.scanned && same(folder_of(other.audio().empty() ? other.path : other.audio()), folder)) return false;
        if (!same_album(t, other)) continue;
        if (members.size() >= 999) return false;  // no real album, and each one is looked at on the window's thread
        members.push_back(other);
    }
    return !members.empty() && !loudness->album(members, out);
}

// The file's own value first, then what was measured. Never raised past the peak.
float App::gain_of(Track& t) {
    if (!set.replaygain) return 0;
    if (!t.scanned) {  // the list is still being read: this file's tags are wanted now
        if (!t.piece()) t.tags = read_tags(t.path);
        else add_gains(t.tags, read_tags(t.file));
    }
    float gain = set.album_gain ? t.tags.album_gain : t.tags.gain;
    float peak = set.album_gain ? t.tags.album_peak : t.tags.peak;
    if (std::isnan(gain)) gain = t.tags.gain, peak = t.tags.peak;
    // The store looks at the file's date: not on a network drive, which could hold up the window
    if (std::isnan(gain) && loudness && !t.audio().empty() && !on_network(t.audio())) {
        Loudness found;
        bool have = set.album_gain && album_loudness(t, found);
        if (!have) have = loudness->find(t, found);
        if (have && !found.none()) gain = found.gain(), peak = found.peak;
    }
    if (std::isnan(gain)) return 0;
    if (gain > 0) gain = std::isnan(peak) || peak <= 0 ? 0 : std::max(0.f, std::min(gain, -20 * std::log10(peak)));
    return gain;
}

// What is playing starts again from the same place if its gain changed; else only what comes next is given anew.
void App::regain(bool chosen) {
    if (!playing || current < 0) return;
    const bool may = chosen || unturned != now_token || player->paused();
    if (gain_of(list.at(current)) != now_gain && may) play(current, player->seconds(), player->paused(), false);
    else if (next >= 0 && gain_of(list.at(next)) != next_gain) plan_next();
}

// The songs of the list whose loudness is not known. False: the files are not all read yet
bool App::unmeasured(std::vector<Track>& todo, bool asked) {
    meter_left_out = 0;
    if (!loudness->wait(0)) return false;
    const ULONGLONG until = GetTickCount64() + 200;  // thousands of songs must not freeze the window
    for (TrackId id : list.tracks) {
        if (saving_tags(id)) continue;  // its save must not find it open
        const Track& t = list.at(id);
        const bool away = on_network(t.audio().empty() ? t.path : t.audio());
        if (!t.scanned && !away) return false;
        if (!std::isnan(t.tags.gain) || !std::isnan(t.tags.album_gain)) continue;
        if (!asked && (t.seconds == UNREADABLE ||
                       std::any_of(failed.begin(), failed.end(), [&](const Str& one) { return same(one, t.audio()); }))) continue;
        Loudness known;
        if (away) meter_left_out++;
        // Past the time, the rest is not looked up here: the scan passes over what is known
        else if (!t.audio().empty() && !(GetTickCount64() < until && loudness->find(t, known)) &&
                 std::none_of(converting.begin(), converting.end(), [&](const Str& wav) { return same(wav, t.audio()); }))
            todo.push_back(t);
    }
    return true;
}

// Asked: from the menu, which starts or stops. Else by itself, for evening out: quiet, and only what is not known.
// true: a scan was started
bool App::measure(bool asked) {
    if (!asked) {
        if (recorder || leaving || closing) return false;
        if (measuring) return again = true, false;
    }
    if (recorder) return say(L"Measuring is locked while recording"), false;
    if (stop_measuring()) return say(L"Stopped measuring"), false;
    std::vector<Track> todo;
    if (!unmeasured(todo, asked)) {
        if (asked) say(L"Still reading the files. Try again in a moment");
        return false;
    }
    if (todo.empty()) {
        if (asked) say(!tagging.empty() ? L"Still saving the song details" : meter_left_out ? L"Files on network drives are not measured" : L"All songs are already measured");
        return false;
    }
    if (!meter) meter = std::make_unique<LoudnessScan>(window, *loudness);
    meter_before = meter->progress();
    if (!meter_before.running) meter_before = {};
    meter->start(todo);
    const ScanProgress now = meter->progress();
    if (!now.running && !now.total) return say(L"Could not start measuring"), false;
    if (now.total < meter_before.done + int(todo.size())) meter_before = {};  // the last scan ended meanwhile: counts from 0
    meter_todo = std::move(todo);
    measuring = true;
    if (asked) say(L"Measuring songs\u2026");
    dirty_live();
    return true;
}
bool App::stop_measuring() {
    if (!measuring) return false;
    measuring = false;
    again = false;
    owed.clear();
    meter_todo.clear();
    meter->cancel();
    message_news();
    dirty_live();
    return true;
}
void App::measured() {
    if (leaving || !measuring || meter->progress().running) return;  // closing, stopped, or another scan is going on
    measuring = false;
    const ScanProgress p = meter->progress();
    const int bad = std::max(0, p.unreadable - meter_before.unreadable), good = std::max(0, p.done - meter_before.done - bad);
    Str text = set.replaygain ? L"Songs evened out. Turn VOL up if it is too quiet"
                              : L"Songs measured. Now choose Even out song volume in the menu";
    Str unread;  // at the end of the message, so that the news is read first
    if (bad || meter_left_out || p.not_saved) {
        text = std::to_wstring(good) + (good == 1 ? L" song measured" : L" songs measured");
        if (bad) {
            Str name;
            const ULONGLONG until = GetTickCount64() + 200;  // as in unmeasured()
            for (const Track& t : meter_todo) {  // what has no result failed
                if (GetTickCount64() >= until) break;
                Loudness known;
                Stamp stamp;
                if (loudness->find(t, known)) continue;
                failed.push_back(t.audio());
                if (name.empty() && stamp_of(t.audio(), stamp)) name = called(t);
            }
            unread = bad == 1 && !name.empty() ? L". Could not read: " + name : L". " + std::to_wstring(bad) + L" could not be read";
        }
    }
    if (meter_left_out) text += L". " + std::to_wstring(meter_left_out) + L" on network drives left out";
    if (unwritable && good) text = L"Songs measured, but only until you close Wasabi";
    else if (p.not_saved) text += L". Could not be saved";
    else if (!bad && !meter_left_out && set.replaygain && playing && !player->paused() && gain_of(list.at(current)) != now_gain)
        text = L"Songs evened out from the next one on";
    text += unread;
    // News of a failure stays until it has been seen
    if ((bad || meter_left_out || p.not_saved || unwritable) && note != Note::Flac) keep(text, Note::Measured);
    else say(text);
    message_news();
    dirty_live();
    unturned = now_token;  // the song that is heard keeps its volume until it is played again
    regain();
    meter_todo.clear();
    if (std::exchange(again, false) && set.replaygain) measure(false);
}

// ---- commands of another start of Wasabi

void App::choose_sleep(int minutes) {
    set_sleep(minutes);
    say(minutes ? L"Sleep timer: stops in " + std::to_wstring(minutes) + (minutes == 1 ? L" minute" : L" minutes") : Str(L"Sleep timer off"));
}

// Each states a result, none toggles. While recording, nothing that works the player does anything.
void App::obey(const Commands& commands) {
    for (const Command& command : commands) {
        switch (command.verb) {
            case Verb::Volume: set_volume(command.value); break;
            case Verb::Previous: if (!recorder) skip(-1); break;
            case Verb::Next: if (!recorder) skip(1); break;
            case Verb::Play:
                if (recorder) break;
                if (playing) {
                    if (player->paused()) pause();
                    break;
                }
                // Not the song whose tags are being saved: it comes back by itself, and asking would end that
                if (const TrackId id = set.cut && cut_track >= 0 ? cut_track : selected(); id < 0 || !saving_tags(id)) play_key();
                break;
            case Verb::Pause: if (!recorder && (!playing || !player->paused())) pause(); break;  // also during a save of tags
            case Verb::Stop: if (!recorder) stop(); break;  // stop() would end a recording
            case Verb::Record: if (!recorder) remote(WM_HOTKEY, HOTKEY_RECORD, 0); break;  // as the hotkey does
            case Verb::StopRecording: if (recorder) stop_recording(); break;
            case Verb::Sleep: choose_sleep(command.value); break;
            case Verb::Show:
                if (IsIconic(window)) ShowWindow(window, SW_RESTORE);
                SetForegroundWindow(window);
                break;
        }
    }
}
void App::obey_pending() {
    if (leaving) return;  // waiting to close: nothing from outside starts anything
    Commands now;
    now.swap(pending);
    obey(now);
}

// ---- screen reader

void App::announce() {
    if (closing) return;
    TrackId row = open(Panel::Playlist) ? selected() : -1;
    int at = row >= 0 ? int(controls().size()) + chosen : -1;
    if (row != told_row || at != told_at) {
        told_row = row, told_at = at;
        if (row >= 0) {
            access_news(window, EVENT_OBJECT_SELECTION, at);
            if (GetFocus() == window) access_news(window, EVENT_OBJECT_FOCUS, at);
        }
    }
    // Only what changed is told: toggles as states, the rest as values
    static const ButtonId toggles[] = {B_EQ, B_SKINS, B_SHUFFLE, B_CUT, B_PLAYLIST, B_EQ_ON, B_BOOST, B_RECORD};
    unsigned on = mic_muted();
    for (int i = 0; i < 8; i++) on |= unsigned(lit(toggles[i]) == 1) << (i + 1);
    int values[20] = {set.repeat[0] + set.repeat[1] * 256, int(set.speed * 100), set.visual[0] + set.visual[1] * 256, set.volume,
                      mic_unused() ? -1 : mic->level(), set.preamp, set.balance};
    std::copy(set.eq_bands, set.eq_bands + BANDS, values + 7);
    unsigned changed = on ^ told_on;
    if (!changed && std::equal(values, values + 20, told_values)) return;
    told_on = on;
    auto all = controls();
    for (int i = 0; i < int(all.size()); i++) {
        const Spotted s = all[i];
        bool state = s.on == On::Mute && changed & 1;
        for (int t = 0; t < 8; t++) state |= s.on == On::Button && s.i == toggles[t] && changed >> (t + 1) & 1;
        if (state) access_news(window, EVENT_OBJECT_STATECHANGE, i);
        const int which = s.on == On::Button && s.i == B_REPEAT ? 0 : s.on == On::Speed ? 1 : s.on == On::Visual ? 2 : s.on == On::Volume ? 3
                        : s.on == On::Gain ? 4 : s.on != On::Fader ? -1 : s.i == BANDS ? 5 : s.i > BANDS ? 6 : 7 + s.i;
        if (which >= 0 && values[which] != told_values[which]) access_news(window, EVENT_OBJECT_VALUECHANGE, i);
    }
    std::copy(values, values + 20, told_values);
}

// ---- clips and bookmarks

void App::set_marks(double start, double finish) {
    from = start;
    to = finish;
    if (from < 0 && to < 0) player->loop(-1, -1);
    else player->loop(std::max(0.0, from), to);
    plan_next();
    dirty(B_SAVE_CLIP);
    dirty_live();
    if (open(Panel::Cut)) dirty({0, top(Panel::Cut), float(W), skin().cut_height});
}
void App::mark(int which) {
    if (recorder || (!playing && !(set.cut && cut_track >= 0)))
        return say(recorder ? L"Locked while recording" : L"Play a file first, then mark it");
    double now = focus = position();
    if (!which) return set_marks(now, to >= now + 0.01 ? to : NONE);
    if (now < std::max(0.0, from) + 0.01) return say(L"The end must come after the start");
    set_marks(from, now);
    cursor = std::max(0.0, from);
    if (playing && !player->paused()) seek(cursor);  // let the section be heard
}

struct Saved { Str path, error; double seconds; std::vector<double> times; };
void App::save(bool remove) {
    if (recorder || cut_track < 0 || (from < 0 && to < 0))
        return say(recorder ? L"Locked while recording" : L"Mark a section first: I = start, O = end");
    if (saving) return say(L"Still saving the last one");
    list.resolve(cut_track);
    const Track& t = list.at(cut_track);
    Str path = t.path, file = t.audio();
    Piece piece = piece_of(t);
    double start = std::max(0.0, from), finish = to;
    auto times = carry_over(marks->of(path), start, finish, remove);
    if (converting.empty() && tagging.empty()) {  // else the window would wait for the FLAC, or for tags
        for (auto& t : savers) t.join();
        savers.clear();
    }
    saving = true;
    savers.emplace_back([=, this, boost = set.boost] {
        auto* done = new Saved{{}, {}, UNKNOWN, times};
        done->path = save_clip(file, start, finish, remove, boost, done->error, piece);
        if (!done->path.empty()) done->seconds = file_seconds(done->path);
        if (!PostMessageW(window, WM_SAVED, 0, LPARAM(done))) delete done;
    });
    say(remove ? L"Saving without the marked section" : L"Saving the clip");
}
void App::saved(void* result) {
    std::unique_ptr<Saved> done(static_cast<Saved*>(result));
    saving = false;
    if (done->path.empty()) return say(L"Not saved: " + done->error);
    marks->put(done->path, done->times);
    add_file(done->path, done->seconds);
    say(L"Saved " + file_name(done->path));
}

// Mark this moment; again in the same place takes it away. Works while recording.
void App::bookmark() {
    Str path;
    double now = 0;
    if (recorder) path = recorder->path(), now = recorder->seconds();
    else if (cut_track >= 0 && (playing || set.cut)) path = list.at(cut_track).path, now = position();
    if (path.empty()) return say(L"Play or record something first");
    bool added = marks->toggle(path, now, recorder ? 0 : 0.3);
    Str at = exact(now);
    say(added ? L"Bookmark " + std::to_wstring(marks->of(path).size()) + L" at " + at.substr(0, at.size() - 2) : L"Bookmark removed");
    dirty_all();
}
void App::go_bookmark(int delta) {
    if (recorder || cut_track < 0 || (!playing && !set.cut)) return say(recorder ? L"Locked while recording" : L"Play a file first");
    double slack = delta < 0 && live() ? 1 : 0.01;  // while playing, back must get past the one just reached
    double at = marks->beside(list.at(cut_track).path, position() + slack * delta, delta);
    if (at < 0) return say(delta > 0 ? L"No bookmark after this. N adds one" : L"No bookmark before this. N adds one");
    cut_go(at);
}

// ---- playlist

void App::choose(int i) {
    chosen = anchor = i;
    picked.clear();
    if (selected() >= 0) picked.push_back(selected());
    if (i >= 0) top_row = std::min(std::max(top_row, i - room() + 1), i);
    scroll(0);
}
void App::choose_to(int i) {
    if (view.empty()) return;
    int start = anchor < 0 ? std::max(0, chosen) : std::min(anchor, int(view.size()) - 1);
    choose(std::clamp(i, 0, int(view.size()) - 1));
    anchor = start;
    picked.assign(view.begin() + std::min(start, chosen), view.begin() + std::max(start, chosen) + 1);
    std::sort(picked.begin(), picked.end());
}
void App::choose_also(int i) {
    auto was = picked;
    choose(i);
    auto at = std::lower_bound(was.begin(), was.end(), view[i]);
    if (at == was.end() || *at != view[i]) was.insert(at, view[i]);
    else if (was.size() > 1) was.erase(at);
    picked = std::move(was);
    if (!is_picked(view[i])) {  // it went out: the nearest one that stays is the chosen one
        for (int step = 1; step < int(view.size()); step++)
            for (int one : {i - step, i + step})
                if (one >= 0 && one < int(view.size()) && is_picked(view[one])) { chosen = one; return; }
    }
}
void App::choose_all() {
    if (view.empty()) return;
    picked = view;
    std::sort(picked.begin(), picked.end());
    if (chosen < 0) chosen = 0;
    dirty(rows_area());
}
bool App::is_picked(TrackId id) const { return std::binary_search(picked.begin(), picked.end(), id); }
std::vector<TrackId> App::picks() const {
    std::vector<TrackId> out;
    for (TrackId id : view) if (is_picked(id)) out.push_back(id);
    return out;
}

void App::remember() { undone = {list.tracks, list.folder, list.file, set.list_file, set.own_list, true, away, set.folder, queue_waiting}; }
void App::undo() {
    if (!undone.there) return say(L"Nothing to undo");
    Kept now{list.tracks, list.folder, list.file, set.list_file, set.own_list, true, away, set.folder, queue_waiting};
    list.tracks = undone.tracks, list.folder = undone.folder, list.file = undone.file;
    set.list_file = undone.list_file, set.own_list = undone.own;
    away = undone.away, set.folder = undone.saved, queue_waiting = undone.waiting;
    undone = std::move(now);  // again: back
    if (!list.folder.empty() && !away) set.folder = same(list.folder, out) ? L"" : list.folder;
    list.arrange();
    after_list();
    say(L"Undone. Ctrl+Z again: redo");
}
// Off the list, not off the disk.
void App::take_off() {
    auto gone = picks();
    if (gone.empty() || !open(Panel::Playlist)) return;
    remember();
    int after = -1;
    for (int i = chosen; i < int(view.size()) && after < 0; i++) if (!is_picked(view[i])) after = view[i];
    for (TrackId id : gone) {
        if (current == id && playing) halt();
        if (current == id) current = -1;
        if (cut_track == id) cut_show(-1);
        list.tracks.erase(std::find(list.tracks.begin(), list.tracks.end(), id));
    }
    list.folder.clear();
    list.arrange();
    edited();
    after_list(after);
    show();
    say(L"Taken off the list: " + std::to_wstring(gone.size()) + L". Ctrl+Z brings it back");
}
void App::drop_rows() {
    int to = drop_row;
    drop_row = -1;
    dirty(rows_area());
    if (view.size() != list.tracks.size()) return say(L"Empty the find box first, then move tracks");
    auto moved = picks();
    Kept last = undone;
    remember();
    list.move_all(moved, to);
    if (list.tracks == undone.tracks) {
        list.folder = undone.folder;
        undone = std::move(last);
        return;
    }
    bool folder = !undone.folder.empty();
    list.arrange();
    edited();
    after_list(selected());
    picked = moved;
    std::sort(picked.begin(), picked.end());
    if (folder) say(L"Now a list of your own. Ctrl+Z undoes it");
}

void App::scroll(int rows) {
    top_row = std::max(0, std::min(top_row + rows, int(view.size()) - room()));
    if (open(Panel::Playlist)) dirty(rows_area());
}
void App::select(TrackId id) {
    auto at = std::find(view.begin(), view.end(), id);
    choose(at == view.end() ? -1 : int(at - view.begin()));
}
// Show the tracks that match the find box, keeping the selection if it is still listed.
void App::refilter(TrackId id) {
    cancel_edit();
    if (id < 0) id = selected();
    wchar_t text[200];
    GetWindowTextW(find_box, text, 200);
    view = list.find(text);
    select(id);
    if (chosen < 0 && !view.empty()) choose(0);
}
void App::after_list(TrackId id) {
    refilter(id);
    if (cut_check() && playing && current == cut_track) play(current, player->seconds(), player->paused(), false);
    plan_next();
    dirty_all();
    scan();
    if (set.own_list) keep_lists();
}
void App::edited() {
    if (list.folder.empty()) set.own_list = true, away = false, queue_waiting.clear();
}
void App::keep_lists() {
    Str error, queued = data + L"\\queue.m3u8";
    if (set.own_list && !away) list.write_m3u(data + L"\\list.m3u8", list.tracks, error);
    if (list.queue.empty() && queue_waiting.empty()) DeleteFileW(queued.c_str());
    else if (list.write_m3u(queued, list.queue, error) && !queue_waiting.empty()) {
        std::string more;
        for (const Str& path : queue_waiting) {
            int size = WideCharToMultiByte(CP_UTF8, 0, path.data(), int(path.size()), nullptr, 0, nullptr, nullptr);
            size_t at = more.size();
            more.resize(at + size_t(size));
            WideCharToMultiByte(CP_UTF8, 0, path.data(), int(path.size()), more.data() + at, size, nullptr, nullptr);
            more += "\r\n";
        }
        HANDLE file = CreateFileW(queued.c_str(), FILE_APPEND_DATA, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return;
        DWORD done;
        WriteFile(file, more.data(), DWORD(more.size()), &done, nullptr);
        CloseHandle(file);
    }
}
// Puts these back in the queue, in this order. A folder's cue sheet that there was no time for is read now, unless it is
// on a network drive; what still cannot be matched is kept aside, so that it is written again and not lost.
bool App::requeue(const std::vector<Str>& paths, const Str& also) {
    auto row = [&](const Str& path) {
        for (TrackId id : list.tracks) if (same(list.at(id).path, path)) return id;
        return -1;
    };
    auto unread = [&](const Str& path, Str& cue) {  // a track of a sheet in this folder that there was no time for
        int number;
        if (!list.sheets_left || list.folder.empty() || !split_cue_path(path, cue, number) || row(path) >= 0) return false;
        Str start = list.folder.back() == L'\\' ? list.folder : list.folder + L"\\";
        return same(cue.substr(0, start.size()), start);
    };
    std::vector<Str> wanted = paths, read;
    wanted.push_back(also);
    bool added = false;
    Str cue;
    for (const Str& path : wanted) {
        if (!unread(path, cue) || on_network(cue) || std::find(read.begin(), read.end(), cue) != read.end()) continue;
        read.push_back(cue);
        if (list.add(cue) < 0) continue;
        added = true;
        // As in a folder that was read in time: the sheet's tracks take the place of the file, unless sound comes before them
        std::map<Str, std::pair<int, int>> files;  // tracks in it, and where the first starts
        for (TrackId id : of_sheet(cue)) {
            const Track& t = list.at(id);
            auto [at, fresh] = files.try_emplace(t.file, 0, t.from);
            at->second.first++, at->second.second = std::min(at->second.second, t.from);
        }
        for (auto& [file, about] : files)
            if (TrackId whole = row(file); about.first > 1 && about.second <= 3 * 75 && whole >= 0 && whole != current) list.remove(whole);
    }
    list.queue.clear();
    queue_waiting.clear();
    for (const Str& path : paths) {
        TrackId id = row(path);
        if (id >= 0) list.queue.push_back(id);
        else if (unread(path, cue)) queue_waiting.push_back(path);
    }
    return added;
}

// False, with nothing changed, when it cannot be listed. The recordings folder may not be there yet.
bool App::open_folder(const Str& folder) {
    Str error;
    bool again = same(folder, list.folder);
    std::vector<Str> queued;  // read again: a changed sheet that there is no time for must not lose its queued tracks
    if (again) {
        for (TrackId id : list.queue) queued.push_back(list.at(id).path);
        queued.insert(queued.end(), queue_waiting.begin(), queue_waiting.end());
    }
    Playlist fresh = list;
    if (!fresh.load(folder, error) && (!same(folder, out) || (again && !list.tracks.empty())))
        return say(L"Cannot open the folder: " + error), false;
    if (!list.tracks.empty() && !again) remember();  // Ctrl+Z also brings back the list this one replaces
    // The folder that was away at the start, opened now: its queue comes back
    const bool back = away && !set.own_list && set.list_file.empty() && !set.folder.empty() && same(folder, set.folder);
    list = std::move(fresh);
    if (!away || !again || back) {
        if (back && !again) queued = queue_waiting;
        if (away && !back) queue_waiting.clear();
        away = false;
        set.folder = same(folder, out) ? L"" : folder;
        set.list_file.clear();
        set.own_list = false;
        if (again || back) requeue(queued, L"");
    }
    after_list();
    if (list.sheets_left) say(L"Some cue sheets were not read");
    return true;
}

std::vector<TrackId> App::of_sheet(const Str& cue) {
    std::vector<TrackId> out;
    Str start = cue + L"|";
    for (TrackId id : list.tracks) {
        const Str& path = list.at(id).path;
        if (path.size() > start.size() && same(path.substr(0, start.size()), start)) out.push_back(id);
    }
    return out;
}
Str App::sheet_problem(const std::vector<Str>& paths) {
    Str error;
    for (auto& path : paths)
        if (is_cue(path) && of_sheet(path).empty()) {
            read_cue(path, error);  // only to learn why
            if (!error.empty()) break;
        }
    return error;
}

bool App::open_list(const Str& path) {
    Str error;
    Playlist fresh = list;  // put together aside, as in open_files
    if (!fresh.load_m3u(path, error)) return say(L"Cannot open the playlist: " + error), false;
    if (fresh.tracks.empty()) return say(L"No music in there"), false;
    remember();
    const bool back = away && same(fresh.file, set.list_file);  // the playlist that was away at the start
    const std::vector<Str> queued = queue_waiting;
    list = std::move(fresh);
    if (away) queue_waiting.clear();
    away = false;
    set.list_file = list.file;
    set.own_list = false;
    if (back) requeue(queued, L"");
    return true;
}
// Files from Explorer, dropped or on the command line. One file: its folder, so that Next works.
void App::open_files(std::vector<Str> paths) {
    if (paths.empty()) return;
    Str error;
    TrackId first = -1;
    if (is_list(paths[0])) {
        if (!open_list(paths[0])) return;
    } else if (paths.size() == 1 && is_folder(paths[0])) {
        if (!open_folder(paths[0])) return;
    } else if (paths.size() == 1 && !is_cue(paths[0])) {
        if (!is_audio(paths[0])) return say(L"Cannot play this kind of file");
        if (GetFileAttributesW(paths[0].c_str()) == INVALID_FILE_ATTRIBUTES) return say(L"Cannot find that file");
        auto look_up = [&] {
            for (TrackId id : list.tracks)
                if (same(list.at(id).path, paths[0])) first = id;
            // Cue rows stand for the file only in its own folder: a list of one's own may hold just some of them
            if (first >= 0 || !same(list.folder, folder_of(paths[0]))) return;
            for (TrackId id : list.tracks) {  // listed as cue tracks: the first of them
                const Track& t = list.at(id);
                if (t.piece() && same(t.file, paths[0]) && (first < 0 || t.from < list.at(first).from)) first = id;
            }
        };
        look_up();
        if (first < 0 && !same(list.folder, folder_of(paths[0]))) {
            if (!open_folder(folder_of(paths[0]))) return;
            look_up();
        }
        if (first < 0) first = list.add(paths[0]), edited();
    } else {  // a cue sheet, or several files: a list of their own
        Playlist fresh = list;  // put together aside: if nothing in there can be used, nothing changes
        fresh.folder = fresh.file = L"";
        fresh.tracks.clear();
        fresh.queue.clear();
        fresh.add_all(paths);
        if (fresh.tracks.empty()) {
            Str error;
            for (auto& path : paths)
                if (error.empty() && is_cue(path)) read_cue(path, error);  // only to learn why
            return say(error.empty() ? Str(L"No music in there") : error);
        }
        remember();
        list = std::move(fresh);
        set.list_file.clear();
        edited();
    }
    Str problem_of_sheet = sheet_problem(paths);
    SetWindowTextW(find_box, L"");
    if (first < 0 && !list.tracks.empty()) first = list.tracks[0];
    after_list(first);
    if (first < 0) return say(L"No music in there");
    if (recorder) return say(L"Locked while recording");
    cursor = 0;
    resume = -1;
    play(first);
    if (!problem_of_sheet.empty()) say(problem_of_sheet);
}

// Read missing lengths and tags in the background, the current track first and then the one after it. Cue sheets that
// were not read with the list are read here, so that the window does not wait for them.
struct Scanned {
    bool last;
    std::shared_ptr<Scan> scan;
    struct One {
        TrackId id;
        double seconds = UNREADABLE;
        Tags tags{};  // of the sound file
        CueTrack cue{};  // cue.file: what a sheet that was read just now says
        int64_t modified = 0;
    };
    std::vector<One> all;
};
static int64_t written(const Str& file) {
    WIN32_FILE_ATTRIBUTE_DATA about;
    if (!GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &about)) return 0;
    return int64_t(uint64_t(about.ftLastWriteTime.dwHighDateTime) << 32 | about.ftLastWriteTime.dwLowDateTime);
}
void App::stop_scan(DWORD wait) {
    if (!scanner.joinable()) return;
    __atomic_store_n(&scanning->quit, true, __ATOMIC_RELAXED);
    if (WaitForSingleObject(scanning->done, wait) == WAIT_OBJECT_0) scanner.join();
    else scanner.detach();  // waiting for a drive that is away: it ends by itself, and what it sends is dropped
}
void App::scan() {
    stop_scan(0);
    struct Todo { TrackId id; Str path, file; int from, to; };
    std::vector<Todo> todo;
    for (TrackId id : list.tracks) {
        const Track& t = list.at(id);
        if ((!t.scanned || t.audio().empty()) && !saving_tags(id)) todo.push_back({id, t.path, t.audio(), t.from, t.to});
    }
    if (todo.empty()) return;
    TrackId after = current >= 0 ? list.step(current, 1, true, true) : -1;
    std::stable_partition(todo.begin(), todo.end(), [&](auto& t) { return t.id == current || t.id == after; });
    scanning = std::make_shared<Scan>();
    scanner = std::thread([todo = std::move(todo), scan = scanning, window = window, late = scan_ms] {
        SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
        std::map<Str, std::vector<CueTrack>> sheets;  // each is read once
        std::map<Str, std::pair<double, Tags>> files;  // each sound file of cue tracks is measured once
        auto stopped = [&] { return __atomic_load_n(&scan->quit, __ATOMIC_RELAXED); };
        auto* batch = new Scanned{false, scan, {}};
        for (ULONGLONG until = GetTickCount64() + late; !stopped() && GetTickCount64() < until;) Sleep(20);
        ULONGLONG sent = GetTickCount64();
        for (size_t i = 0; i < todo.size() && !stopped(); i++) {
            const Todo& t = todo[i];
            Scanned::One one{t.id};
            Str cue;
            int number, from = t.from, to = t.to;
            if (!split_cue_path(t.path, cue, number)) {
                one.seconds = file_seconds(t.file);
                one.tags = read_tags(t.file);
            } else {
                Str file = t.file;
                if (file.empty()) {
                    auto sheet = sheets.find(cue);
                    if (sheet == sheets.end()) {
                        Str error;
                        sheet = sheets.emplace(cue, read_cue(cue, error)).first;
                    }
                    for (const CueTrack& c : sheet->second)
                        if (c.number == number) one.cue = c;
                    file = one.cue.file, from = one.cue.from, to = one.cue.to;
                    if (file.empty()) scan->lost = true;
                    else one.modified = std::max(written(cue), written(file));
                }
                if (!file.empty()) {
                    auto known = files.find(file);
                    if (known == files.end()) known = files.emplace(file, std::make_pair(file_seconds(file), read_tags(file))).first;
                    double all = known->second.first, start = from / 75.0;
                    if (start < all) one.seconds = (to < 0 ? all : std::min(all, to / 75.0)) - start;  // else past its end
                    one.tags = known->second.second;
                }
            }
            batch->all.push_back(std::move(one));
            if (GetTickCount64() - sent > 250 && i + 1 < todo.size()) {
                if (!PostMessageW(window, WM_SCANNED, 0, LPARAM(batch))) delete batch;
                batch = new Scanned{false, scan, {}};
                sent = GetTickCount64();
            }
        }
        batch->last = !stopped();
        if (!PostMessageW(window, WM_SCANNED, 0, LPARAM(batch))) delete batch;
        SetEvent(scan->done);
    });
}
void App::scanned(void* result) {
    std::unique_ptr<Scanned> batch(static_cast<Scanned*>(result));
    if (__atomic_load_n(&batch->scan->quit, __ATOMIC_RELAXED)) return;  // another scan has taken over
    bool cue_tracks = false;
    for (auto& one : batch->all) {
        Track& t = list.at(one.id);
        if (!t.piece()) {
            if (t.seconds < 0) t.seconds = one.seconds;
            t.tags = std::move(one.tags);
        } else {
            cue_tracks = true;
            if (t.file.empty() && !one.cue.file.empty()) {  // as Playlist::resolve would have
                Tags before = t.tags;
                t.file = one.cue.file, t.from = one.cue.from, t.to = one.cue.to, t.modified = one.modified;
                t.tags = one.cue.tags;
                add_gains(t.tags, before);
            }
            add_gains(t.tags, one.tags);
            t.seconds = one.seconds;
        }
        t.scanned = true;
    }
    if (batch->last && batch->scan->lost && told_lost != list.tracks) told_lost = list.tracks, say(L"Some cue sheets could not be read");
    if (batch->last && sort_later >= 0 && list.folder.empty() && !edit) {
        int how = sort_later;
        sort_later = -1;
        sort_list(how);
    } else if (batch->last && (set.sort == L"title" || set.sort == L"album") && !list.folder.empty() && !edit) {  // the titles are known only now
        int row = top_row;
        list.arrange();
        refilter();
        if (chosen < row || chosen >= row + room()) scroll(row - top_row);
        plan_next();
    }
    if (cue_tracks && playing && next < 0) plan_next();  // the one after may have been waiting for its sheet
    cut_check();  // its sheet may have been read just now
    if (batch->last && set.album_gain) regain();  // the whole album is known only now
    if (batch->last && set.replaygain) measure(false);  // every list that has been read is evened out
    name_window();
    if (open(Panel::Playlist)) dirty(rows_area());
    dirty_live();
    if (open(Panel::Cut)) dirty({0, top(Panel::Cut), float(W), skin().cut_height});
}

bool App::busy(TrackId id) {
    if (saving_tags(id)) return say(L"Still saving the song details"), true;
    for (const Str& wav : converting)
        if (same(wav, list.at(id).audio())) return say(L"Still making the FLAC of that file"), true;
    if (!recorder || !same(list.at(id).audio(), recorder->path())) return false;
    say(L"That file is being recorded");
    return true;
}
bool App::refused(const std::vector<TrackId>& ids) {
    for (TrackId id : ids) {
        const Track& t = list.at(id);
        if (!t.piece()) continue;
        Str whole = t.file.empty() ? Str(L"a cue sheet") : file_name(t.file);
        if (whole.size() > 30) whole = whole.substr(0, 29) + L"\u2026";  // the end of the message must show
        say(L"Part of " + whole + L". Ctrl+Del takes it off the list");
        return true;
    }
    return false;
}
// Let go of a file so that Windows allows changing it. Cue tracks of it hold it too.
App::Released App::release(TrackId id) {
    stop_scan(1000);
    Str file = list.at(id).audio();
    if (meter) {
        meter->release(file, 1000);
        std::erase_if(meter_todo, [&](const Track& t) { return same(t.audio(), file); });  // not one that could not be read
    }
    auto holds = [&](TrackId other) { return other == id || (other >= 0 && same(list.at(other).audio(), file)); };
    Released was;
    if (wave && holds(cut_track)) cut_unload(), was.cut = true;
    if (next >= 0 && holds(next)) {
        player->queue_next(nullptr);
        next = -1;
    }
    if (playing && holds(current)) {
        was = {player->seconds(), player->paused(), was.cut, current};
        halt(true);
    }
    return was;
}

static WNDPROC edit_proc;
static LRESULT CALLBACK edit_keys(HWND box, UINT m, WPARAM w, LPARAM l) {
    bool find = box == app->find_box;
    if ((m == WM_KEYDOWN && !(l & (1 << 30))) || m == WM_LBUTTONDOWN || m == WM_RBUTTONDOWN) app->dismiss();
    if (m == WM_KEYDOWN && (w == VK_RETURN || w == VK_ESCAPE)) {
        if (!find) w == VK_RETURN ? app->finish_edit() : app->cancel_edit();
        else if (w == VK_RETURN && GetKeyState(VK_SHIFT) < 0) app->toggle_queue(app->picks());
        else if (w == VK_RETURN) app->play(app->selected());
        else {
            SetWindowTextW(box, L"");
            SetFocus(app->window);
        }
        return 0;
    }
    if (m == WM_KEYDOWN && find && (w == VK_UP || w == VK_DOWN)) {
        app->choose(std::clamp(app->chosen + (w == VK_DOWN ? 1 : -1), app->view.empty() ? -1 : 0, int(app->view.size()) - 1));
        app->announce();
        return 0;
    }
    if (m == WM_CHAR && (w == L'\r' || w == 27)) return 0;  // no beep
    if (m == WM_KILLFOCUS && !find) PostMessageW(app->window, WM_COMMAND, MAKEWPARAM(0, EN_KILLFOCUS), LPARAM(box));
    return CallWindowProcW(edit_proc, box, m, w, l);
}
static HWND make_edit(HWND parent, HINSTANCE instance, DWORD more) {
    HWND box = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL | more, 0, 0, 10, 10, parent, nullptr, instance, nullptr);
    edit_proc = WNDPROC(SetWindowLongPtrW(box, GWLP_WNDPROC, LONG_PTR(edit_keys)));
    return box;
}
void App::edit_box(int what, RECT r, const Str& text, float size, Face face, bool centered) {
    cancel_edit();
    edit_what = what;
    edit = make_edit(window, instance, centered ? ES_CENTER : 0);
    SendMessageW(edit, WM_SETFONT, WPARAM(art.font(size, face)), FALSE);
    SetWindowTextW(edit, text.c_str());
    SetWindowPos(edit, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_SHOWWINDOW);
    SendMessageW(edit, EM_SETSEL, 0, -1);
    access_name(edit, what == EDIT_TIME ? L"Time to go to" : what == EDIT_PRESET ? L"Name for these levels" : what < 0 ? L"Level" : L"New file name");
    SetFocus(edit);
}
void App::cancel_edit() {
    if (!edit) return;
    HWND box = edit;
    edit = nullptr;
    bool had = GetFocus() == box;
    DestroyWindow(box);
    if (had) SetFocus(window);
}
void App::find() {
    if (!open(Panel::Playlist)) {
        set.playlist = true, shaded = false;
        resize();
    }
    SetFocus(find_box);
    SendMessageW(find_box, EM_SETSEL, 0, -1);
}
void App::jump_box() {
    if (recorder || (!playing && !(set.cut && cut_track >= 0))) return say(recorder ? L"Locked while recording" : L"Play a file first");
    if (shaded) shaded = false, resize();
    float x = skin().title.x, y = skin().title.y;
    edit_box(EDIT_TIME, {u(x), u(y - 8), u(x + 90), u(y + 9)}, clock_text(position()), 10, Face::Normal, false);
}
void App::toggle_queue(const std::vector<TrackId>& ids) {  // in, or out if all of them were in
    auto queued = [&](TrackId id) { return std::find(list.queue.begin(), list.queue.end(), id); };
    bool all = std::all_of(ids.begin(), ids.end(), [&](TrackId id) { return queued(id) != list.queue.end(); });
    for (TrackId id : ids) {
        if (all) list.queue.erase(queued(id));
        else if (queued(id) == list.queue.end()) list.queue.push_back(id);
    }
    plan_next();
    dirty_all();
}
void App::add_files(const std::vector<Str>& paths, Str* problem) {
    size_t before = list.tracks.size();
    Kept last = undone;
    remember();
    list.add_all(paths);
    Str error = sheet_problem(paths);
    if (problem) *problem = error;
    if (list.tracks.size() == before)
        return undone = std::move(last), say(!error.empty() ? error : Str(paths.empty() ? L"" : L"Nothing new to add"));
    set.list_file = list.file;
    edited();
    after_list();
    size_t count = list.tracks.size() - before;
    say(!error.empty() ? error : list.sheets_left ? Str(L"Some cue sheets were not read")
        : L"Added " + std::to_wstring(count) + (count == 1 ? L" file" : L" files"));
}
// 0 name, 1 date, 2 title, 3 folder, 4 turn round, 5 mix, 6 album. A folder stays sorted; other lists are put in order once.
void App::sort_list(int how) {
    static const wchar_t* const names[] = {L"name", L"date", L"title", L"path", L"", L"", L"album"};
    sort_later = -1;
    if (!list.folder.empty() && how != 5) {
        if (how == 4) set.reverse = list.reverse = !set.reverse;
        else set.sort = list.sort = names[how];
    } else if (remember(); how == 5) {
        if (!list.folder.empty()) list.folder.clear(), set.list_file.clear();  // no longer that folder's order
        list.mix_once();
    } else {
        list.sort_once(names[how], how == 4);
        if (how == 2 || how == 6)
            for (TrackId id : list.tracks) if (!list.at(id).scanned) sort_later = how;
    }
    list.arrange();
    edited();
    after_list();
}
void App::drop_missing() {
    std::vector<TrackId> gone;
    Kept last = undone;
    remember();
    int count = list.drop_missing(gone);
    if (!count) undone = std::move(last);
    for (TrackId id : gone) {
        if (current == id && playing) halt();
        if (current == id) current = -1;
        if (cut_track == id) cut_show(-1);
    }
    if (count) edited();
    after_list();
    say(count ? L"Taken off the list: " + std::to_wstring(count) + (count == 1 ? L" missing file" : L" missing files") : L"No files are missing");
}
void App::rename(TrackId id) {  // the one the menu was opened on: the selection may have moved on since
    if (id < 0 || !open(Panel::Playlist) || refused({id}) || busy(id)) return;
    select(id);
    if (selected() != id) return;
    Box area = rows_area();
    int left = u(area.x + skin().rows.pad) + art.measure(L"000. ", skin().row_size, Face::Row);
    int y = u(area.y + skin().rows.pad) + (chosen - top_row) * row_height();
    edit_box(id, {left, y, u(area.x + area.w) - u(55), y + row_height()}, list.at(id).stem(), skin().row_size, Face::Row, false);
}
void App::finish_edit() {
    wchar_t text[300];
    GetWindowTextW(edit, text, 300);
    if (edit_what == EDIT_PRESET) return save_preset(text, false);
    if (edit_what == EDIT_TIME) {
        double at = parse_time(text);
        if (at < 0) return say(L"Type a time such as 1:23 or 1:02:03");
        cancel_edit();
        message.clear();
        return cut_go(at);
    }
    if (edit_what < 0) {  // a level of the equalizer: decimals are rounded, too much becomes the most there is
        int i = -1 - edit_what;
        Str s;
        for (wchar_t c : Str(text)) {
            c = c == L',' ? L'.' : c == 0x2212 ? L'-' : wchar_t(towlower(c));
            if (c != L' ' && c != L'd' && c != L'b') s += c;
        }
        double sign = 1;
        if (i > BANDS && !s.empty() && (s[0] == L'l' || s[0] == L'r')) sign = s[0] == L'l' ? -1 : 1, s.erase(0, 1);
        wchar_t* rest;
        double value = wcstod(s.c_str(), &rest) * sign;
        if (s.empty() || *rest || !std::isfinite(value) || s.find(L'x') != Str::npos)
            return say(i > BANDS ? L"Type a number from -100 (left) to 100 (right)" : L"Type a number from -12 to 12");
        cancel_edit();
        return set_fader(i, int(std::round(std::clamp(value, -100.0, 100.0))));
    }
    TrackId id = edit_what;
    Loudness known;  // goes with the file to its new name
    const bool keep_loud = !on_network(list.at(id).path) && loudness->find(list.at(id), known);
    Released was = release(id);
    Str old = list.at(id).path, error, path;
    for (int tries = 0; tries < 10; tries++) {  // a thread may still be closing the file
        path = rename_file(old, text, error);
        if (!path.empty() || error.find(L"Cannot rename") != 0) break;
        Sleep(50);
    }
    if (path.empty()) say(error);
    else {
        auto times = marks->of(old);
        list.at(id).path = path;
        Stamp stamp;
        if (keep_loud && stamp_of(path, stamp)) loudness->put(list.at(id), stamp, known);
        marks->put(old, {});
        marks->put(path, times);
        cancel_edit();
        list.arrange();
        edited();
    }
    if (!path.empty()) after_list(id);
    // A cue track of the renamed file cannot go on: its sheet still has the old name
    if (was.at >= 0 && (was.track == id || path.empty())) play(was.track, was.at, was.paused, false);
    else if (was.at >= 0) show();
    if (was.cut) cut_load();
    plan_next();
    scan();
    dirty_all();
}
void App::erase() {
    auto ids = picks();
    if (ids.empty() || !open(Panel::Playlist) || refused(ids)) return;
    for (TrackId id : ids) if (busy(id)) return;
    Str what = ids.size() == 1 ? L"Move this file to the Recycle Bin?\n\n" + file_name(list.at(ids[0]).path)
        : L"Move these " + std::to_wstring(ids.size()) + L" files to the Recycle Bin?\n\n" + file_name(list.at(ids[0]).path) + L"\n" + file_name(list.at(ids[1]).path)
          + (ids.size() > 2 ? L"\n…" : L"");
    if (MessageBoxW(window, what.c_str(), L"Wasabi", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    for (TrackId id : ids) if (busy(id)) return;  // it may have become so while the question was up
    TrackId after = -1;
    for (int i = chosen; i < int(view.size()) && after < 0; i++) if (!is_picked(view[i])) after = view[i];
    for (int i = chosen; i >= 0 && after < 0; i--) if (!is_picked(view[i])) after = view[i];
    size_t done = 0;
    Str failed;
    for (TrackId id : ids) {
        Str path = list.at(id).path;
        Released was = release(id);
        bool gone = false;
        for (int tries = 0; tries < 10 && !(gone = recycle(window, path)); tries++) Sleep(50);
        if (!gone) {
            failed = path, after = id;
            if (was.at >= 0) play(was.track, was.at, was.paused, false);
            if (was.cut) cut_load();
            break;
        }
        marks->put(path, {});
        if (current == id) current = -1;
        if (cut_track == id) cut_show(-1);
        else if (was.cut) cut_load();
        list.remove(id);
        done++;
    }
    undone = {};
    if (done) edited();
    after_list(after);
    show();
    if (!failed.empty()) say(L"Could not delete " + file_name(failed));
}

// ---- menus and dialogs

static Str pick(HWND owner, bool folder, bool save, const Str& start) {
    Str result;
    IFileDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return result;
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_FORCEFILESYSTEM | (folder ? FOS_PICKFOLDERS : 0));
    if (!folder) {
        COMDLG_FILTERSPEC kinds[] = {{L"Playlists", save ? L"*.m3u8;*.m3u" : L"*.m3u8;*.m3u;*.pls;*.cue"}};
        dialog->SetFileTypes(1, kinds);
        dialog->SetDefaultExtension(L"m3u8");
    }
    IShellItem* item = nullptr;
    if (!start.empty() && SUCCEEDED(SHCreateItemFromParsingName(start.c_str(), nullptr, IID_PPV_ARGS(&item)))) {
        dialog->SetFolder(item);
        item->Release();
    }
    if (SUCCEEDED(dialog->Show(owner)) && SUCCEEDED(dialog->GetResult(&item))) {
        wchar_t* path = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) result = path;
        CoTaskMemFree(path);
        item->Release();
    }
    dialog->Release();
    return result;
}

// "Add to Wasabi": to the list and the queue; nothing starts to play by itself.
void App::add_from_explorer(const std::vector<Str>& paths) {
    std::vector<Str> fresh;
    auto look_up = [&](const Str& path) {
        for (TrackId id : list.tracks) if (same(list.at(id).path, path)) return id;
        return -1;
    };
    for (auto& path : paths) if (is_folder(path) || is_cue(path) || (is_audio(path) && look_up(path) < 0)) fresh.push_back(path);
    Str error;
    if (!fresh.empty()) add_files(fresh, &error);
    std::vector<TrackId> ids;
    for (auto& path : paths) {
        for (TrackId id : is_cue(path) ? of_sheet(path) : std::vector<TrackId>{look_up(path)})
            if (id >= 0 && std::find(list.queue.begin(), list.queue.end(), id) == list.queue.end()) ids.push_back(id);
    }
    if (ids.empty()) return;
    if (!playing && list.queue.empty()) select(ids[0]), ids.erase(ids.begin());  // Play starts with this one
    list.queue.insert(list.queue.end(), ids.begin(), ids.end());
    plan_next();
    dirty_all();
    say(!error.empty() ? error : paths.size() == 1 ? L"Added " + file_name(paths[0]) : L"Added " + std::to_wstring(paths.size()) + L" files");
}

static std::vector<Str> pick_files(HWND owner, const Str& start) {
    std::vector<Str> out;
    IFileOpenDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return out;
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_ALLOWMULTISELECT | FOS_FILEMUSTEXIST);
    COMDLG_FILTERSPEC kinds[] = {{L"Audio files and cue sheets", L"*.wav;*.mp3;*.flac;*.ogg;*.opus;*.m4a;*.aac;*.wma;*.aif;*.aiff;*.cue"}};
    dialog->SetFileTypes(1, kinds);
    IShellItem* item = nullptr;
    if (!start.empty() && SUCCEEDED(SHCreateItemFromParsingName(start.c_str(), nullptr, IID_PPV_ARGS(&item)))) {
        dialog->SetFolder(item);
        item->Release();
    }
    IShellItemArray* items = nullptr;
    if (SUCCEEDED(dialog->Show(owner)) && SUCCEEDED(dialog->GetResults(&items))) {
        DWORD count = 0;
        items->GetCount(&count);
        for (DWORD i = 0; i < count; i++) {
            wchar_t* path = nullptr;
            if (FAILED(items->GetItemAt(i, &item))) continue;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) out.push_back(path);
            CoTaskMemFree(path);
            item->Release();
        }
        items->Release();
    }
    dialog->Release();
    return out;
}

void App::list_menu() {
    TrackId id = selected();
    HMENU menu = CreatePopupMenu();
    add(menu, 1, L"Open playlist…");
    add(menu, 2, L"Save as playlist…", false, !list.tracks.empty());
    add(menu, 8, L"Add files…\tL");
    add(menu, 9, L"Add a folder…");
    add(menu, 3, L"Recordings folder", same(list.folder, out));
    add_line(menu);
    add(menu, 4, L"Play selected next\tQ", false, id >= 0);
    add(menu, 5, L"Clear the queue", false, !list.queue.empty() || !queue_waiting.empty());
    add_line(menu);
    bool kept = !list.folder.empty();  // a folder stays sorted like this; another list is sorted once
    HMENU order = CreatePopupMenu();
    add(order, 10, L"By name", kept && set.sort == L"name");
    add(order, 11, L"By date, newest first", kept && set.sort == L"date");
    add(order, 12, L"By artist and title", kept && set.sort == L"title");
    add(order, 16, L"By album and track", kept && set.sort == L"album");
    add(order, 13, L"By folder", kept && set.sort == L"path");
    add_line(order);
    add(order, 14, L"The other way round", kept && set.reverse);
    if (!kept) add(order, 15, L"Mix");
    add_menu(menu, order, L"Sort");
    add(menu, 6, L"Take missing files off the list", false, !list.tracks.empty());
    add(menu, 7, L"Include subfolders", set.subfolders);
    POINT p = below(*this, B_LIST);
    Str start = list.folder.empty() ? out : list.folder, path, error;
    int choice = popup(window, menu, p.x, p.y);
    if (choice >= 10) return sort_list(choice - 10);
    switch (choice) {
        case 6: return drop_missing();
        case 8: return add_files(pick_files(window, start));
        case 9:
            path = pick(window, true, false, start);
            return path.empty() ? void() : add_files({path});
        case 7:
            set.subfolders = list.deep = !set.subfolders;
            if (kept) run(B_REFRESH);
            return say(set.subfolders ? L"Folders are opened with their subfolders" : L"Folders are opened without their subfolders");
        case 1:
            path = pick(window, false, false, start);
            if (path.empty()) return;
            if (is_cue(path)) return open_files({path});
            if (!open_list(path)) return;
            SetWindowTextW(find_box, L"");
            return after_list();
        case 2:
            path = pick(window, false, true, start);
            if (path.empty()) return;
            if (!list.save_m3u(path, error)) return say(L"Not saved: " + error);
            set.list_file = list.file;
            set.own_list = false;
            away = false;
            after_list();
            return say(L"Saved " + file_name(path));
        case 3: return void(open_folder(out));
        case 4: return key('Q', false);
        case 5: list.queue.clear(); queue_waiting.clear(); plan_next(); return dirty_all();
    }
}
// At the mouse, or for the keyboard at the window: under the chosen row, or by the title bar
POINT App::menu_at(bool keyboard, bool row) {
    POINT p{};
    if (!keyboard) return GetCursorPos(&p), p;
    Box area = row ? rows_area() : Box{};
    p = row ? POINT{u(area.x + 30), u(area.y) + std::clamp(chosen - top_row + 1, 1, room()) * row_height()} : POINT{u(8), u(BAR_H)};
    ClientToScreen(window, &p);
    return p;
}
void App::row_menu(bool keyboard) {
    TrackId id = selected();
    if (id < 0) return;
    auto ids = picks();
    bool one = ids.size() == 1, whole = view.size() == list.tracks.size();
    HMENU menu = CreatePopupMenu();
    add(menu, 1, L"Play\tEnter");
    add(menu, 2, one ? L"Play next\tQ" : L"Play these next\tQ");
    add_line(menu);
    add(menu, 5, L"Take off this list\tCtrl+Del");
    if (one) {
        add(menu, 6, L"Move up", false, chosen > 0 && whole);
        add(menu, 7, L"Move down", false, chosen + 1 < int(view.size()) && whole);
    }
    add(menu, 9, L"Select all\tCtrl+A");
    add(menu, 10, L"Undo the last change to the list\tCtrl+Z", false, undone.there);
    add_line(menu);
    const Str no = one ? no_tags(id) : Str(L" (one file at a time)");
    add(menu, 12, L"Edit title, artist, album\u2026" + no, false, no.empty());
    if (one) add(menu, 3, L"Rename the file\tF2");
    add(menu, 4, one ? L"Delete the file\tDel" : L"Delete these files\tDel");
    if (one) add(menu, 8, L"Show in Explorer");
    if (keyboard) add_line(menu), add(menu, 11, L"Wasabi menu\u2026");  // the mouse reaches it above the list
    POINT p = menu_at(keyboard, true);
    int choice = popup(window, menu, p.x, p.y);
    if (choice == 1) play(id);
    else if (choice == 2) toggle_queue(ids);
    else if (choice == 3) rename(id);
    else if (choice == 4) erase();
    else if (choice == 5) take_off();
    else if (choice == 6 || choice == 7) {
        drop_row = choice == 6 ? chosen - 1 : chosen + 2;
        drop_rows();
    } else if (choice == 8) {
        const Track& t = list.at(id);  // a sheet that is not read yet: the sheet itself, without waiting for it
        Str file = t.audio().empty() ? t.path.substr(0, t.path.find(L'|')) : t.audio();
        Str args = L"/select,\"" + file + L"\"";
        ShellExecuteW(window, nullptr, L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
    } else if (choice == 9) choose_all();
    else if (choice == 10) undo();
    else if (choice == 11) main_menu(true);
    else if (choice == 12) edit_tags(id);
}
void App::main_menu(bool keyboard) {
    auto mics = microphones(), outs = speakers();
    HMENU menu = CreatePopupMenu(), m = CreatePopupMenu(), o = CreatePopupMenu(), k = CreatePopupMenu();
    HMENU r = CreatePopupMenu(), z = CreatePopupMenu();
    add(m, 100, L"Default microphone", set.mic.empty());
    for (size_t i = 0; i < mics.size(); i++) add(m, 101 + int(i), escaped(mics[i]), set.mic == mics[i]);
    add(o, 200, L"Windows default", set.output.empty());
    for (size_t i = 0; i < outs.size(); i++) add(o, 201 + int(i), escaped(outs[i]), set.output == outs[i]);
    for (int i = 0; i < 4; i++) add(k, 300 + i, i == 3 ? L"Off" : HOTKEYS[i], set.hotkey == HOTKEYS[i]);
    if (recorder) add(r, 0, L"Locked while recording", false, false);
    add_menu(r, m, recorder ? L"Microphone for the next recording" : L"Microphone");
    add_line(r);
    add(r, 11, L"Record other programs instead of the microphone", set.record_playing, !recorder);
    add(r, 12, L"Save smaller files, same quality (FLAC)", set.record_flac, !recorder);
    add(r, 13, set.record_playing ? L"Stereo (always on for other programs)" : L"Stereo (two channels)",
        set.record_stereo || set.record_playing, !recorder && !set.record_playing);
    add(r, 14, L"Higher sample rate (48 kHz, larger files)", set.record_48k, !recorder);
    add_line(r);
    add_menu(r, k, L"Shortcut key for recording");
    add_menu(menu, r, L"Recording");
    add_menu(menu, o, L"Play on");
    HMENU l = CreatePopupMenu();
    if (recorder) add(l, 0, L"Measuring is locked while recording", false, false);
    add(l, 2, L"Off: play songs as they are", !set.replaygain);
    add(l, 16, L"Same volume for every song (best for mixed songs)", set.replaygain && !set.album_gain);
    add(l, 17, L"Same volume for every album (keeps its quiet songs quiet)", set.replaygain && set.album_gain);
    add_line(l);
    add(l, 18, measuring ? L"Stop measuring songs" : L"Measure new songs", false, !recorder);
    add_line(l);
    add(l, 15, L"Within a song: quiet parts louder, loud parts softer", set.leveller);
    add_menu(menu, l, L"Even out song volume");
    add(menu, 1, L"Media keys and Windows media controls", set.media_keys);
    add_line(menu);
    add(menu, 7, L"Stop after this track\tCtrl+V", stop_after, playing);
    add(menu, 8, L"Go to a time…\tCtrl+J", false, playing);
    add(menu, 9, L"Show the time left", set.remaining);
    add(menu, 10, L"Fade out when pausing or stopping", set.fade);
    for (int i = 0; i < 6; i++) add(z, 20 + i, i ? std::to_wstring(SLEEPS[i]) + L" minutes" : Str(L"Off"), sleep_minutes == SLEEPS[i]);
    ULONGLONG time = GetTickCount64();
    Str left = sleeper.end > time ? L" (" + clock_text(double((sleeper.end - time + 999) / 1000)) + L" left)" : Str();
    add_menu(menu, z, (L"Sleep timer" + (left.empty() ? Str(L" (stops the music)") : left)).c_str());
    add_line(menu);
    add(menu, 3, L"Bookmark\tN");
    add(menu, 4, L"Equalizer\tE", set.eq_open);
    add(menu, 5, L"Skins\tK", set.skins);
    add(menu, 6, L"Always on top\tCtrl+T", set.on_top);
    POINT p = menu_at(keyboard, false);
    int choice = popup(window, menu, p.x, p.y);
    if (choice >= 300) {
        set.hotkey = HOTKEYS[choice - 300];
        if (!set_record_hotkey(window, set.hotkey)) say(L"Another program uses " + set.hotkey + L". Right-click to pick other keys");
    } else if (choice >= 200) {
        set.output = choice == 200 ? L"" : outs[choice - 201];
        player->output(set.output);
        say(L"Playing on " + (set.output.empty() ? Str(L"the Windows default") : set.output));
    } else if (choice >= 100) {
        set.mic = choice == 100 ? L"" : mics[choice - 101];
        ask_mic();
    } else if (choice >= 20) {
        choose_sleep(SLEEPS[choice - 20]);
    } else if (choice == 11) {
        set.record_playing = !set.record_playing;
        ask_mic();  // the microphone's level was not followed while it was not to be used
        dirty_all();
        say(set.record_playing ? L"Next recordings: other programs, not the mic" : L"Next recordings: the microphone");
    } else if (choice == 12) {
        set.record_flac = !set.record_flac;
        say(set.record_flac ? L"Next recordings: FLAC" : L"Next recordings: WAV");
    } else if (choice == 13) {
        set.record_stereo = !set.record_stereo;
        say(set.record_stereo ? L"Next recordings: stereo" : L"Next recordings: mono");
    } else if (choice == 14) {
        set.record_48k = !set.record_48k;
        say(set.record_48k ? L"Next recordings: 48 kHz" : L"Next recordings: 44.1 kHz");
    } else if (choice == 15) {
        set.leveller = !set.leveller;
        send_sound();
        say(set.leveller ? L"Quiet and loud parts evened out" : L"Quiet and loud parts as in the file");
    } else if (choice == 1) {
        set.media_keys = !set.media_keys;
        name_window();
        if (set_media_keys(window, set.media_keys) < 4 && set.media_keys) say(L"Another program uses some of the media keys");
    } else if (choice == 2 || choice == 16 || choice == 17) {
        set.replaygain = choice != 2;
        if (set.replaygain) set.album_gain = choice == 17;
        regain(true);
        say(choice == 2 ? L"Songs play at their own volume" : choice == 16 ? L"Songs now play at about the same volume"
                                                                         : L"Albums now play at about the same volume");
        std::vector<Track> todo;
        if (set.replaygain && !recorder && !measuring && !unmeasured(todo, false)) say(L"Reading the files first, then measuring");
        else if (set.replaygain && measure(false)) say(L"Measuring songs first, then evening them out");
    } else if (choice == 18) measure();
    else if (choice == 3) bookmark();
    else if (choice == 4) run(B_EQ);
    else if (choice == 5) run(B_SKINS);
    else if (choice == 6) key(1000, false);
    else if (choice == 7) toggle_stop_after();
    else if (choice == 8) jump_box();
    else if (choice == 9) set.remaining = !set.remaining, dirty_live();
    else if (choice == 10) set.fade = !set.fade, send_sound();
}

// ---- window

void App::say(const Str& text) {
    if (!problem.empty()) return;  // a failed recording stays up until it has been seen
    message = text;
    SetTimer(window, T_MESSAGE, 4000, nullptr);
    message_news();
    dirty_live();
}
void App::message_news() {
    auto all = controls();
    for (int i = 0; i < int(all.size()); i++)
        if (all[i].on == On::Text) access_news(window, EVENT_OBJECT_NAMECHANGE, i);
}
void App::keep(const Str& text, Note kind) {
    // A failed FLAC that was not seen yet is not given up for news of the sleep timer
    if (note == Note::Flac && (kind == Note::Music || kind == Note::Recording)) return;
    notice = text, note = kind;
    // It would hide what is being recorded for as long as the recording goes on
    if (kind == Note::Recording) SetTimer(window, T_NOTE, 30000, nullptr);
    if (shaded) dirty_all();
    if (problem.empty()) message.clear(), KillTimer(window, T_MESSAGE);  // a failed recording keeps its place
    message_news();
    dirty_live();
}
// A recording failed: keep saying so until a click or a key here. The window comes up without taking the keyboard.
void App::fail(const Str& what, const Str& why) {
    problem = what;
    message = what + L": " + why;
    KillTimer(window, T_MESSAGE);
    if (shaded) shaded = false, resize();  // the strip has no room for it
    name_window();
    show_window();
    message_news();
    dirty_live();
}
void App::dismiss() {
    if (problem.empty()) {
        if (!shaded) drop(note);  // the strip does not show it: it waits for the window
        return;
    }
    problem.clear();
    message.clear();
    name_window();
    dirty_live();
}
void App::drop(Note kind) {
    if (note != kind || notice.empty()) return;
    notice.clear(), note = Note::None;
    message_news();
    dirty_live();
}
void App::name_window() {  // seen in the taskbar
    Str name = recorder ? Str(mic_muted() ? L"MUTED - " : L"") + (recorder->paused() ? L"PAUSED" : L"Recording")
        : !problem.empty() ? problem : playing ? list.at(current).label() + L" - Wasabi" : L"Wasabi";
    if (name != caption) SetWindowTextW(window, (caption = name).c_str());
    if (set.media_keys) {
        const Track& t = list.at(playing || current >= 0 ? current : -1);
        MediaState state = recorder || current < 0 || (!playing && resume >= 0) ? MediaState::Off : !playing ? MediaState::Stopped : live() ? MediaState::Playing : MediaState::Paused;
        media_state(window, state, t.tags.title.empty() ? t.stem() : t.tags.title, t.tags.artist, t.tags.album);
    } else media_state(window, MediaState::Off, L"", L"", L"");
    if (taskbar >= 0 && taskbar != live()) taskbar_buttons(window, taskbar = live(), false);
}
void App::show() {
    name_window();
    if (live() && !IsIconic(window)) SetTimer(window, T_TICK, set.visual == L"off" && !recorder && !set.cut ? 200 : 50, nullptr);
    else {
        KillTimer(window, T_TICK);
        std::fill(peaks, peaks + 64, 0.f);
    }
    dirty_all();
}
void App::resize() {
    RECT r;
    GetWindowRect(window, &r);
    resize(r.left, r.top);
}
void App::resize(int x, int y) {
    height = 0;
    const float tall[] = {skin().height, STRIP_H, EQ_H, skin().cut_height, float(set.list_height)};
    const bool wanted[] = {true, set.skins, set.eq_open, set.cut, set.playlist};
    for (int i = 0; i < 5; i++) {
        tops[i] = -1;
        if (wanted[i] && !(shaded && i)) tops[i] = height, height += tall[i];
    }
    if (shaded) height = BAR_H;
    cancel_edit();
    SetWindowPos(window, nullptr, x, y, u(W), u(height), SWP_NOZORDER | SWP_NOACTIVATE);
    if (open(Panel::Playlist)) {
        const Box& b = skin().find;
        SendMessageW(find_box, WM_SETFONT, WPARAM(art.font(11)), FALSE);
        SetWindowPos(find_box, nullptr, u(b.x + 4), u(height + b.y + 2), u(b.w - 8), u(b.h - 4), SWP_NOZORDER | SWP_SHOWWINDOW | SWP_NOACTIVATE);
        choose(chosen);
    } else {
        if (GetFocus() == find_box) SetFocus(window);
        ShowWindow(find_box, SW_HIDE);
    }
    dirty_all();
}
void App::set_skin(const Str& name) {
    const Skin* found = &skins()[0];
    for (auto& s : skins())
        if (s.name == name) found = &s;
    set.skin = found->name;
    drop_base();
    art.use(*found, scale);
    if (edit_brush) DeleteObject(edit_brush);
    edit_brush = CreateSolidBrush(found->entry);
    DWORD corners = found->flat ? 1 : 2;  // Windows 11 rounds them if asked; Windows 10 ignores this
    DwmSetWindowAttribute(window, 33, &corners, sizeof corners);
    resize();
}
void App::toggle(bool& panel) {
    panel = shaded || !panel;
    shaded = false;
    resize();
}
// Come to the front to show what happened, without taking the keyboard from the other program.
void App::show_window() {
    ShowWindow(window, IsIconic(window) ? SW_SHOWNOACTIVATE : SW_SHOWNA);
    SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    if (!set.on_top) SetWindowPos(window, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

// A short explanation of what is under the mouse. The tip window is made the first time it is needed.
void App::hover(float x, float y) {
    Spotted now = pressed ? Spotted{} : spot(x, y);
    if (now.on == tip_for.on && now.i == tip_for.i) return;
    tip_for = now;
    bool told = now.on == On::Button || (now.on >= On::Speed && now.on <= On::Volume) || now.on == On::Level;  // the others explain themselves
    tip_text = told ? name_of(now) : Str();
    const wchar_t* text = tip_text.empty() ? nullptr : tip_text.c_str();
    if (!tip) {
        if (!text) return;
        INITCOMMONCONTROLSEX c{sizeof c, ICC_BAR_CLASSES};
        InitCommonControlsEx(&c);
        tip = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TRANSPARENT, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, 0, 0, 0, 0, window, nullptr, instance, nullptr);
        if (!tip) return;
        SendMessageW(tip, TTM_SETDELAYTIME, TTDT_INITIAL, 700);
    }
    TTTOOLINFOW t{};
    t.cbSize = sizeof t;
    t.hwnd = window;
    t.uFlags = TTF_SUBCLASS;
    SendMessageW(tip, TTM_DELTOOLW, 0, LPARAM(&t));
    if (!text) return;
    GetClientRect(window, &t.rect);
    t.lpszText = const_cast<wchar_t*>(text);
    SendMessageW(tip, TTM_ADDTOOLW, 0, LPARAM(&t));
}

void App::run(ButtonId id) {
    switch (id) {
        case B_EQ: return toggle(set.eq_open);
        case B_SKINS: return toggle(set.skins);
        case B_MINIMIZE: ShowWindow(window, SW_MINIMIZE); return;
        case B_SHADE: shaded = !shaded; return resize();
        case B_CLOSE: PostMessageW(window, WM_CLOSE, 0, 0); return;
        case B_PREV: return skip(-1);
        case B_PLAY: return play_key();
        case B_PAUSE: return pause();
        case B_STOP: return stop();
        case B_NEXT: return skip(1);
        case B_RECORD: return record();
        case B_SHUFFLE:
            set.shuffle = list.shuffle = !set.shuffle;
            list.reshuffle(current);
            break;
        case B_REPEAT: set.repeat = list.repeat = set.repeat == L"off" ? L"all" : set.repeat == L"all" ? L"one" : L"off"; break;
        case B_CUT:
            set.cut = !set.cut;
            cursor = 0;
            resize();
            if (set.cut && !playing) cut_show(selected());
            cut_load();
            return dirty_all();
        case B_PLAYLIST: set.playlist = !set.playlist; return resize();
        case B_EQ_ON: set.eq = !set.eq; return use_eq();
        case B_EQ_FLAT:
            std::fill(set.eq_bands, set.eq_bands + BANDS, 0);
            set.preamp = 0;
            return use_eq();
        case B_EQ_PRESET: return eq_menu();
        case B_ZOOM_OUT: return zoom(2);
        case B_ZOOM_IN: return zoom(0.5);
        case B_ZOOM_CLIP: return zoom_clip();
        case B_ZOOM_ALL: return look(0, total());
        case B_CLEAR: return set_marks(NONE, NONE);
        case B_BOOST:
            set.boost = !set.boost;
            say(set.boost ? L"Saved clips are made as loud as possible" : L"Saved clips are as loud as the original");
            return dirty(B_BOOST);
        case B_CUT_OUT: return save(true);
        case B_SAVE_CLIP: return save(false);
        case B_BROWSE: {
            Str folder = pick(window, true, false, list.folder.empty() ? out : list.folder);
            if (folder.empty()) return;
            SetWindowTextW(find_box, L"");
            return void(open_folder(folder));
        }
        case B_REFRESH: {
            if (!list.folder.empty()) return void(open_folder(list.folder));
            Str error;
            if (!list.file.empty() && !set.own_list && !list.load_m3u(Str(list.file), error)) return say(L"Cannot open the playlist: " + error);
            return after_list();
        }
        case B_SORT:
            if (list.folder.empty()) return say(L"A playlist keeps its own order. LIST can sort it once");
            return sort_list(set.sort == L"name" ? 1 : set.sort == L"date" ? 2 : set.sort == L"title" ? 6 : set.sort == L"album" ? 3 : 0);
        case B_LIST: return list_menu();
        default: return;
    }
    plan_next();
    dirty_all();
}

void App::key(WPARAM code, bool repeated) {
    bool ctrl = GetKeyState(VK_CONTROL) < 0, fine = GetKeyState(VK_SHIFT) < 0;
    if (code == 1000) {
        set.on_top = !set.on_top;
        SetWindowPos(window, set.on_top ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        return say(set.on_top ? L"Always on top: on" : L"Always on top: off");
    }
    if (ctrl) {
        if (code == VK_UP || code == VK_DOWN) return set_volume(set.volume + (code == VK_UP ? 5 : -5));
        if (repeated) return;
        switch (code) {
            case 'T': return key(1000, false);
            case 'F': return find();
            case 'A': return choose_all();
            case 'Z': return undo();
            case VK_DELETE: return take_off();
            case 'J': return jump_box();
            case 'V': return toggle_stop_after();
            case 'O': return run(B_BROWSE);
            case 'S': return save(false);
            case 'X': return save(true);
            case 'B': return bookmark();
            case VK_LEFT: return skip(-1);
            case VK_RIGHT: return skip(1);
        }
        return;
    }
    switch (code) {  // these also repeat while held down
        case VK_OEM_PLUS: case VK_ADD: return zoom(0.5);
        case VK_OEM_MINUS: case VK_SUBTRACT: return zoom(2);
        case VK_LEFT: case VK_RIGHT:
            if (playing || set.cut) {
                double step = !fine ? 5 : set.cut && shown() > 0 ? std::min(0.1, shown() / 200) : 0.1;
                cut_go(position() + (code == VK_RIGHT ? step : -step));
            }
            return;
        case VK_UP: case VK_DOWN: case VK_PRIOR: case VK_NEXT: {
            int delta = code == VK_UP ? -1 : code == VK_DOWN ? 1 : code == VK_PRIOR ? -10 : 10;
            if (view.empty()) return;
            if (fine) return choose_to(chosen + delta);
            choose(chosen < 0 ? 0 : std::clamp(chosen + delta, 0, int(view.size()) - 1));
            return cut_follow();
        }
    }
    if (repeated) return;
    switch (code) {
        case VK_SPACE: case VK_MEDIA_PLAY_PAUSE: return recorder || playing ? pause() : play_key();
        case VK_MEDIA_STOP: case 'V': return stop();
        case VK_MEDIA_PREV_TRACK: case 'Z': return skip(-1);
        case VK_MEDIA_NEXT_TRACK: case 'B': return skip(1);
        case 'X': return play_key();
        case 'C': return pause();
        case 'R': return record();
        case 'M': return mute();
        case 'I': return mark(0);
        case 'O': return mark(1);
        case 'S': return save(false);
        case 'K': return run(B_SKINS);
        case 'J': case VK_F3: return find();
        case 'L': return add_files(pick_files(window, list.folder.empty() ? out : list.folder));
        case 'E': return run(B_EQ);
        case 'N': return bookmark();
        case VK_OEM_COMMA: return go_bookmark(-1);
        case VK_OEM_PERIOD: return go_bookmark(1);
        case VK_OEM_4: return set_speed(-1);
        case VK_OEM_6: return set_speed(1);
        case VK_HOME: return cut_go(set.cut ? std::max(0.0, from) : 0);
        case VK_ESCAPE: return set_marks(NONE, NONE);
        case VK_RETURN: return play(selected());
        case VK_F2: return rename(selected());
        case VK_DELETE: return erase();
        case 'Q': return toggle_queue(picks());
    }
}

// ---- mouse

static void press(App& a, float x, float y, bool twice) {
    if (GetFocus() != a.window) SetFocus(a.window);
    a.cancel_edit();
    Spotted s = a.spot(x, y);
    if (twice) {
        if (s.on == On::Move) return a.run(B_SHADE);
        if (s.on == On::Fader) return a.set_fader(s.i, 0);
        if (s.on == On::Rows) return a.play(a.selected());
        if (s.on == On::Level) {
            float at = eq_x(s.i), top = a.top(Panel::Eq) + 32;
            return a.edit_box(-1 - s.i, {a.u(at - 14), a.u(top - 7), a.u(at + 14), a.u(top + 7)}, std::to_wstring(a.fader(s.i)), 9, Face::Normal, true);
        }
    }
    a.held = s;
    a.pressed = true;
    SetCapture(a.window);
    switch (s.on) {
        case On::Button: a.dirty(ButtonId(s.i)); break;
        case On::Speed: {
            int i = int(std::find(SPEEDS, SPEEDS + 6, a.set.speed) - SPEEDS);
            a.set_speed(i >= 5 ? -5 : 1);
            break;
        }
        case On::Visual: {
            Str& v = a.set.visual;
            v = v == L"spectrum" ? L"scope" : v == L"scope" ? L"off" : L"spectrum";
            std::fill(a.peaks, a.peaks + 64, 0.f);
            std::fill(a.heights, a.heights + 64, 0.f);
            a.show();
            break;
        }
        case On::Clock: a.set.remaining = !a.set.remaining; a.dirty_live(); break;
        case On::Clip: a.clipped = false; a.dirty_live(); break;
        case On::Mute:
        case On::Gain:
            if (a.mic_unused()) a.say(L"The microphone is not used now");
            else if (s.on == On::Mute) a.ask_mic(-1, !a.mic->muted());
            break;
        case On::Seek: if (!a.playing || a.list.at(a.current).seconds <= 0) a.pressed = false; break;
        case On::Rows: {
            int i = a.top_row + int((y - a.rows_area().y - a.skin().rows.pad) * a.scale) / a.row_height();
            bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
            a.grab = {a.u(x), a.u(y)};
            a.pick_one = false;
            if (a.view.empty()) break;
            i = std::clamp(i, 0, int(a.view.size()) - 1);
            if (shift) a.choose_to(i);
            else if (ctrl) a.choose_also(i);
            else if (a.is_picked(a.view[i])) a.pick_one = true, a.chosen = i, a.dirty(a.rows_area());
            else a.choose(i);
            a.cut_follow();
            break;
        }
        case On::Wave: a.wave_press(x, y); break;
        case On::Move: case On::Grip: GetCursorPos(&a.grab); GetWindowRect(a.window, &a.grab_window); a.grab_height = a.set.list_height; break;
        default: break;
    }
}
static void motion(App& a, float x, float y) {
    if (!a.pressed) return;
    const Skin& s = a.skin();
    auto along = [&](const Slider& k) { return std::clamp((x - k.x) / k.w, 0.f, 1.f); };
    POINT p;
    switch (a.held.on) {
        case On::Move: {
            GetCursorPos(&p);
            RECT r;
            GetWindowRect(a.window, &r);
            MONITORINFO m{sizeof m, {}, {}, 0};
            GetMonitorInfoW(MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST), &m);
            int left = a.grab_window.left + p.x - a.grab.x, top = a.grab_window.top + p.y - a.grab.y, wide = r.right - r.left, tall = r.bottom - r.top, near_ = a.u(10);
            auto snap = [&](int& at, int size, int low, int high) {  // hold on to an edge of the screen
                if (std::abs(at - low) < near_) at = low;
                else if (std::abs(at + size - high) < near_) at = high - size;
            };
            snap(left, wide, m.rcWork.left, m.rcWork.right);
            snap(top, tall, m.rcWork.top, m.rcWork.bottom);
            SetWindowPos(a.window, nullptr, left, top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            break;
        }
        case On::Grip: {
            GetCursorPos(&p);
            RECT r;
            GetWindowRect(a.window, &r);
            MONITORINFO m{sizeof m, {}, {}, 0};
            GetMonitorInfoW(MonitorFromWindow(a.window, MONITOR_DEFAULTTONEAREST), &m);
            int most = std::max(100, int((m.rcMonitor.bottom - r.top) / a.scale - a.top(Panel::Playlist)));
            int tall = std::clamp(a.grab_height + int((p.y - a.grab.y) / a.scale), 100, std::min(most, 2999));
            if (tall != a.set.list_height) a.set.list_height = tall, a.resize();
            break;
        }
        case On::Volume: a.set_volume(int(std::round(along(s.volume) * 100))); break;
        case On::Gain: a.ask_mic(int(std::round(along(s.gain) * 100))); break;
        case On::Seek: a.drag_seconds = along(s.seek) * a.list.at(a.current).seconds; a.dirty_slider(s.seek); a.dirty(a.clock_area()); break;
        case On::Fader: {
            float up = 1 - 2 * std::clamp((y - a.top(Panel::Eq) - EQ_TOP) / EQ_TALL, 0.f, 1.f);
            int value = int(std::round(up * (a.held.i > BANDS ? 100 : EQ_MOST)));
            if (a.held.i > BANDS && std::abs(value) < 6) value = 0;  // the middle is easy to hit
            a.set_fader(a.held.i, value);
            break;
        }
        case On::Wave: a.wave_motion(x); break;
        case On::Rows: {
            if (a.view.empty() || (a.drop_row < 0 && std::abs(a.u(y) - a.grab.y) < a.u(6))) break;
            Box area = a.rows_area();
            if (y < area.y) a.scroll(-1);
            else if (y > area.y + area.h) a.scroll(1);
            int tall = a.row_height(), row = a.top_row + int(std::floor(((y - area.y - s.rows.pad) * a.scale + tall / 2.f) / tall));
            row = std::clamp(row, a.top_row, std::min(int(a.view.size()), a.top_row + a.room()));
            if (row != a.drop_row) a.drop_row = row, a.dirty(area);
            break;
        }
        default: break;
    }
}
static void let_go(App& a, float x, float y) {
    if (!a.pressed) return;
    Spotted was = a.held;
    a.pressed = false;
    a.held = {};
    ReleaseCapture();
    if (was.on == On::Seek && a.drag_seconds >= 0) {
        double at = a.drag_seconds;
        a.drag_seconds = NONE;
        return a.seek(at);
    }
    if (was.on == On::Wave) return a.wave_release(x);
    if (was.on == On::Rows) return a.drop_row >= 0 ? a.drop_rows() : a.pick_one ? a.choose(a.chosen) : void();
    if (was.on != On::Button && was.on != On::SkinChip) return;
    Spotted now = a.spot(x, y);
    if (was.on == On::Button) a.dirty(ButtonId(was.i));
    if (now.on != was.on || now.i != was.i) return;
    if (was.on == On::Button) a.run(ButtonId(was.i));
    else {
        a.set_skin(skins()[was.i].name);
        a.show();
    }
}

// ---- messages

// A media key or a button outside the window: a HotkeyId. One press of a key can come both ways.
void App::remote(UINT m, WPARAM w, LPARAM l) {
    int number = int(w) + (m == WM_MEDIA ? 100 : 0);
    bool twice = w != HOTKEY_RECORD && media_key && std::abs(media_key - number) == 100 && GetTickCount64() - media_time < 300;
    media_key = twice ? 0 : number, media_time = GetTickCount64();
    if (m == WM_MEDIA && l == 2 && !live()) token++;  // Pause while a save has let go of the file: it does not play again
    if (twice || (m == WM_MEDIA && ((l == 1 && live()) || (l == 2 && !live())))) return;
    if (w == HOTKEY_RECORD) {
        show_window();
        if (hotkey_may_record(problem)) record();
    } else key(w == HOTKEY_PLAY ? VK_MEDIA_PLAY_PAUSE : w == HOTKEY_STOP ? VK_MEDIA_STOP : w == HOTKEY_PREV ? VK_MEDIA_PREV_TRACK : VK_MEDIA_NEXT_TRACK, false);
}

LRESULT App::handle(UINT m, WPARAM w, LPARAM l) {
    if (m == taskbar_message()) return taskbar_buttons(window, taskbar = live(), true), 0;
    float x = GET_X_LPARAM(l) / scale, y = GET_Y_LPARAM(l) / scale;
    // Waiting to close: nothing from outside starts anything
    if (leaving && (m == WM_HOTKEY || m == WM_MEDIA || m == WM_COMMAND || m == WM_COPYDATA || m == WM_DROPFILES)) {
        if ((m == WM_HOTKEY && w == HOTKEY_RECORD) || m == WM_COPYDATA) show_window();  // whoever asked sees why nothing happens
        return 0;
    }
    switch (m) {
        case WM_CLOSE: if (finish_first()) return 0; break;
        case WM_POWERBROADCAST: if (w == PBT_APMRESUMEAUTOMATIC && sleeper.end) sleep_tick(); break;  // woken past the time
        case WM_CONTEXTMENU:  // the Menu key or Shift+F10
            if (DWORD(l) != DWORD(-1)) break;  // Windows gives -1 in 32 bits, not always widened
            dismiss();
            open(Panel::Playlist) && selected() >= 0 ? row_menu(true) : main_menu(true);
            return 0;
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT p;
            HDC dc = BeginPaint(window, &p);
            RECT r;
            GetClientRect(window, &r);
            if (!back || back_size.cx != r.right || back_size.cy != r.bottom) {
                if (!back) back = CreateCompatibleDC(dc);
                HBITMAP fresh = CreateCompatibleBitmap(dc, std::max(1L, r.right), std::max(1L, r.bottom));
                SelectObject(back, fresh);
                if (bitmap) DeleteObject(bitmap);
                bitmap = fresh;
                back_size = {r.right, r.bottom};
            }
            HRGN region = CreateRectRgn(0, 0, 0, 0);  // the exact parts, not one rectangle around them
            if (GetRandomRgn(dc, region, SYSRGN) == 1) {
                POINT o{};
                ClientToScreen(window, &o);
                OffsetRgn(region, -o.x, -o.y);
                SelectClipRgn(back, region);
            }
            DeleteObject(region);
            paint(back, p.rcPaint);
            SelectClipRgn(back, nullptr);
            BitBlt(dc, p.rcPaint.left, p.rcPaint.top, p.rcPaint.right - p.rcPaint.left, p.rcPaint.bottom - p.rcPaint.top, back, p.rcPaint.left, p.rcPaint.top, SRCCOPY);
            EndPaint(window, &p);
            return 0;
        }
        case WM_TIMER:
            if (w == T_TICK) {
                bool stuck = recorder ? recorder->stuck() : playing && player->stuck();
                if (stuck && message.empty()) say(L"Windows audio is not responding. If this stays, restart the PC");
                tick();
            } else if (w == T_MESSAGE) {
                KillTimer(window, w);
                message.clear();
                dirty_live();
            } else if (w == T_NOTE) {
                KillTimer(window, w);
                drop(Note::Recording);
            } else if (w == T_SLEEP) {
                sleep_tick();
            } else if (w == T_MIC) {
                ask_mic();
            } else if (w == T_FILES) {
                KillTimer(window, w);
                if (!waiting_add.empty()) add_from_explorer(std::move(waiting_add));
                waiting_add.clear();
                open_files(std::move(waiting));
                waiting.clear();
                obey_pending();  // they came with the files
            }
            return 0;
        case WM_LBUTTONDOWN: dismiss(); press(*this, x, y, false); motion(*this, x, y); return 0;
        case WM_RBUTTONDOWN: case WM_MBUTTONDOWN: dismiss(); break;
        case WM_LBUTTONDBLCLK: {
            dismiss();
            press(*this, x, y, true);
            if (pressed) motion(*this, x, y);
            return 0;
        }
        case WM_MOUSEMOVE: motion(*this, x, y); hover(x, y); return 0;
        case WM_LBUTTONUP: let_go(*this, x, y); return 0;
        case WM_CAPTURECHANGED: if (HWND(l) != window && pressed) { pressed = false; drag_seconds = NONE; wave_grab = 0; drop_row = -1; dirty_all(); } return 0;
        case WM_RBUTTONUP:
            if (spot(x, y).on == On::Rows) {
                press(*this, x, y, false);
                pressed = false;
                ReleaseCapture();
                row_menu();
            } else main_menu();
            return 0;
        case WM_MOUSEWHEEL: {
            POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            ScreenToClient(window, &p);
            x = p.x / scale, y = p.y / scale;
            int turned = GET_WHEEL_DELTA_WPARAM(w);  // touchpads send many small turns
            wheel = (wheel > 0) == (turned > 0) ? wheel + turned : turned;
            int up = wheel / WHEEL_DELTA;
            wheel %= WHEEL_DELTA;
            if (!up) return 0;
            Spotted s = spot(x, y);
            if (s.on == On::Wave && total() > 0) {
                if (GET_KEYSTATE_WPARAM(w) & MK_SHIFT) look(left - up * shown() / 8, shown());
                else zoom(std::pow(0.7, up), wave_at(x));
            } else if (s.on == On::Rows) {
                cancel_edit();
                scroll(-3 * up);
            } else if (s.on == On::Fader || s.on == On::Level) set_fader(s.i, fader(s.i) + up * (s.i > BANDS ? 5 : 1));
            else if (s.on == On::Gain && mic->level() >= 0) ask_mic(std::clamp(mic->level() + 5 * up, 0, 100));
            else if (s.on == On::Seek && playing) cut_go(position() + 5 * up);
            else if (y < (shaded ? float(BAR_H) : skin().height)) set_volume(set.volume + 5 * up);
            return 0;
        }
        case WM_KEYDOWN:
            if (!(l & (1 << 30))) dismiss();
            // While recording, media keys do nothing: a headset button or a press meant for music must not pause it
            if (!(recorder && w >= VK_MEDIA_NEXT_TRACK && w <= VK_MEDIA_PLAY_PAUSE)) key(w, l & (1 << 30));
            return 0;
        case WM_MEDIA: case WM_HOTKEY:
            if (!recorder || w == HOTKEY_RECORD) remote(m, w, l);
            return 0;
        case WM_COMMAND:
            if (HIWORD(w) == TASKBAR_CLICK) return dismiss(), remote(WM_HOTKEY, LOWORD(w), 0), 0;  // a deliberate click: also while recording
            if (HIWORD(w) == EN_CHANGE && HWND(l) == find_box) refilter(), dirty_all();
            if (HIWORD(w) == EN_KILLFOCUS && edit && HWND(l) == edit) cancel_edit();
            return 0;
        case WM_CTLCOLOREDIT:
            SetTextColor(HDC(w), GREEN);
            SetBkColor(HDC(w), skin().entry);
            return LRESULT(edit_brush);
        case WM_ACTIVATE:
            if (LOWORD(w)) ask_mic();  // it may have changed in Windows
            break;
        case WM_SETFOCUS: access_news(window, EVENT_OBJECT_FOCUS, reader.focus()); return 0;
        case WM_GETOBJECT:
            if (LRESULT answer = access_answer(window, w, l, closing ? nullptr : &reader)) return answer;
            break;
        case WM_PRESS: pressed_by_reader(int(w), int(l)); return 0;
        case WM_CONVERTED: converted(reinterpret_cast<void*>(l)); return 0;
        case WM_TAGGED: tags_saved(reinterpret_cast<void*>(l)); return 0;
        case WM_TAGS_READ: tags_read(reinterpret_cast<void*>(l)); return 0;
        case WM_COMMANDS:
            if (waiting.empty() && waiting_add.empty()) obey_pending();  // else after the files have opened
            return 0;
        case WM_LOUDNESS:
            if (w == LOUDNESS_READ) {
                regain();
                if (set.replaygain) measure(false);
            }
            else if (w == LOUDNESS_ENDED) measured();
            else if (measuring) dirty_live();
            return 0;
        case WM_SIZE:
            if (w == SIZE_MINIMIZED) KillTimer(window, T_TICK);
            else if (w == SIZE_RESTORED && player) show();
            return 0;
        case WM_DROPFILES: {
            POINT p;
            DragQueryPoint(HDROP(w), &p);
            auto paths = dropped_files(reinterpret_cast<void*>(w));
            bool onto_list = open(Panel::Playlist) && p.y / scale > top(Panel::Playlist);
            if (!onto_list || (paths.size() == 1 && is_list(paths[0]))) open_files(std::move(paths));
            else add_files(paths);
            return 0;
        }
        case WM_COPYDATA: {
            if (Commands got; received_commands(l, got)) {  // answered at once, carried out after
                if (pending.size() >= 60) return FALSE;  // full: say that it was not taken
                pending.insert(pending.end(), got.begin(), got.end());
                PostMessageW(window, WM_COMMANDS, 0, 0);
                return TRUE;
            }
            std::vector<Str> paths;
            bool only_add = false;
            if (!received_files(l, paths, &only_add)) return FALSE;
            if (only_add) {
                waiting_add.insert(waiting_add.end(), paths.begin(), paths.end());
                SetTimer(window, T_FILES, 300, nullptr);
                return TRUE;
            }
            if (IsIconic(window)) ShowWindow(window, SW_RESTORE);
            SetForegroundWindow(window);
            // Explorer starts the program once for each selected file, so wait a moment for the rest
            waiting.insert(waiting.end(), paths.begin(), paths.end());
            if (!waiting.empty()) SetTimer(window, T_FILES, 300, nullptr);
            return TRUE;
        }
        case WM_AUDIO: audio_event(w, int(l)); return 0;
        case WM_MIC_LEVEL: {
            int now = mic->level() * 2 + mic->muted();
            if (now != mic_seen) {  // asked every second while recording: draw only news
                mic_seen = now;
                name_window();
                dirty_live();
            }
            return 0;
        }
        case WM_SCANNED: scanned(reinterpret_cast<void*>(l)); return 0;
        case WM_SAVED: saved(reinterpret_cast<void*>(l)); return 0;
        case WM_DPICHANGED: {
            scale = LOWORD(w) / 96.f;
            auto* r = reinterpret_cast<RECT*>(l);
            drop_base();
            art.use(skin(), scale);
            resize(r->left, r->top);
            return 0;
        }
        case WM_ENDSESSION: if (w) close(true); return 0;
        case WM_DESTROY:
            close();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(window, m, w, l);
}

void App::pressed_by_reader(int on, int which) {
    if (!IsWindowEnabled(window)) return;  // a dialog may have opened since it was asked for
    dismiss();
    if (On(on) == On::Rows) {
        if (std::find(view.begin(), view.end(), which) == view.end()) return;
        select(which);
        return play(which);
    }
    RECT r = area_of({On(on), which});
    if (IsRectEmpty(&r)) return;
    float x = (r.left + r.right) / 2 / scale, y = (r.top + r.bottom) / 2 / scale;  // as a click in its middle
    ::press(*this, x, y, false);
    let_go(*this, x, y);
}

void App::save_state() {
    TrackId last = resume >= 0 ? resume : current;
    if (!keep_last) {
        set.last_file = last >= 0 ? list.at(last).path : L"";
        set.last_at = int(std::clamp(resume >= 0 ? resume_at : playing ? player->seconds() : 0.0, 0.0, 2e6) * 1000);
    }
    keep_lists();
    RECT r;
    if (!IsIconic(window) && GetWindowRect(window, &r)) set.x = r.left, set.y = r.top;
    set.save(data + L"\\recorder.json");
}

void App::close(bool session_ends) {
    if (!player) return;
    closing = true;
    access_close();
    flac_quit = session_ends;
    if (recorder) {
        Str path = recorder->stop();
        if (taping_flac && !session_ends && !path.empty()) make_flac(path);
        recorder.reset();
    }
    if (!converting.empty()) {  // only when Windows ends the session: saved before the wait, and again after it
        stop_keeping_place();
        save_state();
        finish_flacs();
    }
    save_state();
    media_state(window, MediaState::Off, L"", L"", L"");
    halt(true);
    stop_scan(2000);
    ShowWindow(window, SW_HIDE);  // what follows may take seconds
    cut_unload();
    for (auto& t : savers) t.join();  // closing lets a clip finish
    savers.clear();
    measuring = false;
    meter.reset();  // closes its file and saves. After the savers, which use it
    if (loudness) loudness->save();
    set_media_keys(window, false);
    set_record_hotkey(window, L"off");
    mic.reset();
    player.reset();
}

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (!app || (app->window && h != app->window) || !app->player) return DefWindowProcW(h, m, w, l);
    LRESULT answer = app->handle(m, w, l);
    if (app->player) app->announce();
    return answer;
}

bool App::start(HINSTANCE module) {
    instance = module;
    set.load(data + L"\\recorder.json");
    marks = std::make_unique<Bookmarks>(data + L"\\bookmarks.json");
    WNDCLASSEXW c{};
    c.cbSize = sizeof c;
    c.style = CS_DBLCLKS;
    c.lpfnWndProc = proc;
    c.hInstance = module;
    c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    c.hIcon = c.hIconSm = LoadIconW(module, MAKEINTRESOURCEW(1));
    c.lpszClassName = CLASS;
    if (!RegisterClassExW(&c)) return false;
    // WS_SYSMENU and WS_MINIMIZEBOX: the taskbar button can minimize and close
    window = CreateWindowExW(WS_EX_APPWINDOW, CLASS, L"Wasabi", WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN, 0, 0, 10, 10, nullptr, nullptr, module, nullptr);
    if (!window) return false;
    loudness = std::make_unique<LoudnessStore>(data + L"\\loudness.txt", window);  // before any list loads
    list.sort = set.sort;
    list.repeat = set.repeat;
    list.shuffle = set.shuffle;
    list.deep = set.subfolders;
    list.reverse = set.reverse;
    find_box = make_edit(window, module, 0);
    access_name(find_box, L"Find in the list");
    POINT at{set.x + 100, set.y + 10};
    HMONITOR monitor = MonitorFromPoint(at, MONITOR_DEFAULTTONULL);
    MONITORINFO area{sizeof area, {}, {}, 0};
    GetMonitorInfoW(monitor ? monitor : MonitorFromPoint({}, MONITOR_DEFAULTTOPRIMARY), &area);
    SetWindowPos(window, nullptr, monitor ? set.x : area.rcWork.left, monitor ? set.y : area.rcWork.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    scale = GetDpiForWindow(window) / 96.f;
    if (!monitor) {
        set.x = area.rcWork.left + (area.rcWork.right - area.rcWork.left - int(W * scale)) / 2;
        set.y = area.rcWork.top + (area.rcWork.bottom - area.rcWork.top) / 4;
    }
    mic = std::make_unique<MicLevel>(window);
    set_skin(set.skin);
    player = std::make_unique<Player>(window);
    player->output(set.output);
    send_sound();
    resize(set.x, set.y);
    const Str probe = data + L"\\write " + std::to_wstring(GetCurrentProcessId()) + L".test";
    HANDLE tried = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (tried != INVALID_HANDLE_VALUE) CloseHandle(tried);
    else unwritable = true, keep(L"Wasabi cannot save its settings. Changes are lost when you close it", Note::Folder);
    Str error;
    std::vector<Str> queued;  // read first: loading a list of one's own writes the queue file anew, with an empty queue
    if (Playlist saved; GetFileAttributesW((data + L"\\queue.m3u8").c_str()) != INVALID_FILE_ATTRIBUTES && saved.load_m3u(data + L"\\queue.m3u8", error))
        for (TrackId one : saved.tracks) queued.push_back(saved.at(one).path);
    const bool own = set.own_list;
    const Str list_file = set.list_file, folder = set.folder;
    bool gone = false;  // what was open last
    if (own && list.load_m3u(data + L"\\list.m3u8", error)) {
        list.file = list_file;
        requeue(queued, set.last_file);  // before after_list, which writes the queue
        after_list();
    } else if (set.own_list = false; !list_file.empty() && list.load_m3u(list_file, error)) {
        gone = own;
        if (!gone) requeue(queued, set.last_file);
        after_list();
    } else {
        const bool here = !folder.empty() && is_folder(folder);
        gone = own || !list_file.empty() || (!folder.empty() && !here);
        if (!open_folder(here ? folder : out) && here) gone = true, open_folder(out);  // there, but not to be listed
        if (!gone && requeue(queued, set.last_file)) after_list();
    }
    if (gone) {  // show something else, but leave what is saved as it is
        away = true;
        set.own_list = own, set.list_file = list_file, set.folder = folder;
        queue_waiting = queued;
        say(L"Cannot open what was open last. It is kept");
    }
    for (TrackId id : list.tracks)
        if (!set.last_file.empty() && same(list.at(id).path, set.last_file)) current = resume = id, resume_at = set.last_at / 1000.0;
    Str cue;
    int number;
    keep_last = resume < 0 && (away || (list.sheets_left && !list.folder.empty() && split_cue_path(set.last_file, cue, number)));
    if (resume >= 0) select(resume);
    if (set.on_top) SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    if (!set_record_hotkey(window, set.hotkey)) say(L"Another program uses " + set.hotkey + L". Right-click to pick other keys");
    if (set.media_keys) set_media_keys(window, true);
    accept_drops(window);
    if (set.cut) cut_show(selected());
    ShowWindow(window, quiet ? SW_SHOWNOACTIVATE : SW_SHOW);
    if (!quiet) {
        SetForegroundWindow(window);
        SetFocus(window);
    }
    ask_mic();
    return true;
}

int WINAPI wWinMain(HINSTANCE module, HINSTANCE, PWSTR line, int) {
    wchar_t text[MAX_PATH * 4];
    GetModuleFileNameW(nullptr, text, MAX_PATH * 4);
    Str exe = text;
    if (!wcscmp(line, L"--register")) return !register_files(exe);
    if (!wcscmp(line, L"--unregister")) return !unregister_files();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    SetCurrentProcessExplicitAppUserModelID(L"Workstation.Wasabi");

    App it;
    DWORD got = GetEnvironmentVariableW(L"RECORDER_DATA", text, MAX_PATH * 4);  // another settings folder, for tests
    bool testing = got && got < MAX_PATH * 4;
    if (!testing) got = GetEnvironmentVariableW(L"APPDATA", text, MAX_PATH * 4);
    const Str place(text, got);  // portable: a folder "Wasabi data" beside the program
    it.data = data_folder(exe, testing ? place : L"", testing ? L"" : place, testing);
    wchar_t short_minute[8];  // tests of the sleep timer cannot wait a quarter of an hour
    if (testing && GetEnvironmentVariableW(L"WASABI_TEST_MINUTE_MS", short_minute, 8) - 1 < 6) it.minute_ms = unsigned(wcstoul(short_minute, nullptr, 10));
    if (testing && GetEnvironmentVariableW(L"WASABI_TEST_SPARE_MB", short_minute, 8) - 1 < 7) it.spare = ULONGLONG(wcstoul(short_minute, nullptr, 10)) << 20;  // a full disk
    if (testing && GetEnvironmentVariableW(L"WASABI_TEST_SCAN_MS", short_minute, 8) - 1 < 6) it.scan_ms = unsigned(wcstoul(short_minute, nullptr, 10));
    if (testing && GetEnvironmentVariableW(L"WASABI_TEST_SAVE_MS", short_minute, 8) - 1 < 6) it.tag_ms = unsigned(wcstoul(short_minute, nullptr, 10));
    if (testing && GetEnvironmentVariableW(L"WASABI_TEST_ASK_MS", short_minute, 8) - 1 < 6) it.ask_ms = unsigned(wcstoul(short_minute, nullptr, 10));
    Commands commands;
    Str why;
    if (!parse_commands(command_line_words(), commands, why)) {  // nothing of such a line is done
        const bool help = !why.compare(0, 8, L"Options:");
        MessageBoxW(nullptr, why.c_str(), L"Wasabi", MB_OK | (help ? MB_ICONINFORMATION : MB_ICONWARNING));
        return help ? 0 : 1;
    }
    auto files = command_line_files();
    bool only_add = !_wcsnicmp(line, L"--add ", 6);
    bool single = !testing;
    Str instance_name = L"Workstation.Wasabi";
    wchar_t test_name[40];  // tests of the handoff: a name of their own, never that of the user's copy
    if (testing && GetEnvironmentVariableW(L"WASABI_TEST_INSTANCE", test_name, 40) - 1 < 39)
        single = true, instance_name += Str(L".test.") + test_name;
    if (single && !first_instance(instance_name.c_str())) {
        // Commands alone do not send an empty list of files, which would bring the window forward
        bool sent = (files.empty() && !commands.empty()) || send_to_first(CLASS, files, only_add);
        if (sent && !commands.empty()) sent = send_commands(CLASS, commands);
        if (sent) return 0;
        if (!first_instance(instance_name.c_str()))  // it hangs; otherwise it has just ended, so go on
            return MessageBoxW(nullptr, L"Wasabi is busy, so this was not done. Try again in a moment", L"Wasabi", MB_OK | MB_ICONINFORMATION), 1;
    }
    bool opens = commands.empty() || !files.empty(), show = false;
    for (const Command& command : commands) {
        show |= command.verb == Verb::Show;
        opens |= command.verb == Verb::Play || command.verb == Verb::Record || command.verb == Verb::Show;
    }
    if (!opens) return 2;  // no copy is open for this to act on
    it.quiet = !commands.empty() && files.empty() && !show;
    CreateDirectoryW(it.data.c_str(), nullptr);
    it.out = recordings_dir(folder_of(folder_of(folder_of(exe))) + L"\\.env");
    app = &it;
    if (!it.start(module)) return 1;
    if (!files.empty()) only_add ? it.add_from_explorer(files) : it.open_files(files);
    it.obey(commands);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    app = nullptr;
    return 0;
}
