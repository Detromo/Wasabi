// Start, Windows messages and everything the buttons and keys do.
#define _WIN32_WINNT 0x0A00
#include "app.h"
#include <windowsx.h>
#include <commdlg.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <algorithm>
#include <cwctype>

// The C++ library's name decoder is only for crash messages; without it the program is 134 KB smaller.
extern "C" char* __cxa_demangle(const char*, char*, size_t*, int* status) {
    if (status) *status = -1;
    return nullptr;
}

constexpr UINT WM_SCANNED = WM_APP + 3, WM_SAVED = WM_APP + 4;
enum Timer { T_TICK = 1, T_MESSAGE, T_FILES };
static const wchar_t* const CLASS = L"WorkstationRecorder";
static const struct { const wchar_t* name; int db[BANDS]; } PRESETS[] = {
    {L"Flat", {}}, {L"Voice", {-10, -6, -2, 0, 1, 4, 4, 1, 0, -2}}, {L"Bass", {7, 6, 4, 1}},
    {L"Treble", {0, 0, 0, 0, 0, 1, 3, 5, 6, 6}}, {L"Loudness", {6, 4, 1, 0, -1, 0, 1, 3, 5, 5}}};
static const double SPEEDS[] = {0.75, 1, 1.25, 1.5, 1.75, 2};
static const wchar_t* const HOTKEYS[] = {L"Ctrl+Alt+R", L"Ctrl+Alt+F9", L"Ctrl+Shift+F9", L"off"};
static App* app;

static Str folder_of(const Str& path) { return path.substr(0, path.find_last_of(L'\\')); }
static Str file_name(const Str& path) { return path.substr(path.find_last_of(L'\\') + 1); }
static bool same(const Str& a, const Str& b) { return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL; }
static bool is_folder(const Str& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && a & FILE_ATTRIBUTE_DIRECTORY;
}
static bool is_list(const Str& p) {
    size_t dot = p.rfind(L'.');
    return dot != Str::npos && (same(p.substr(dot), L".m3u") || same(p.substr(dot), L".m3u8"));
}

// ---- playback

Source App::source(TrackId id, int number) {
    Track& t = list.at(id);
    if (!t.scanned && set.replaygain) t.tags = read_tags(t.path);
    float gain = set.replaygain && !std::isnan(t.tags.gain) ? t.tags.gain : 0;
    if (gain > 0) gain = std::isnan(t.tags.peak) || t.tags.peak <= 0 ? 0 : std::max(0.f, std::min(gain, -20 * std::log10(t.tags.peak)));
    return {number, t.path, gain};
}

Sound App::sound() const {
    Sound s;
    s.volume = set.volume;
    s.speed = set.speed;
    s.balance = set.balance;
    if (set.eq) {
        std::copy(set.eq_bands, set.eq_bands + BANDS, s.bands);
        s.preamp = set.preamp;
    }
    return s;
}

void App::play(TrackId id, double at, bool paused, bool by_user) {
    if (recorder) return say(L"Locked while recording");
    if (id < 0) return say(L"Nothing to play");
    if (by_user) {
        failures = 0;
        list.reshuffle(id);
    }
    current = id;
    cut_show(id);
    if (by_user && !at && id == resume) at = resume_at;
    resume = -1;
    if (!at) at = set.cut && cursor ? cursor : std::max(0.0, from);
    playing = true;
    drag_seconds = NONE;
    send_sound();
    player->play(source(id, now_token = ++token), at, paused);
    set_marks(from, to);  // also loops and plans the next track
    if (!list.at(id).scanned) scan();
    show();
}

// Tell the player what comes after this track, so that it can join them without a gap.
void App::plan_next() {
    next = !playing || stop_after || from >= 0 || to >= 0 ? -1 : list.step(current, 1, true, true);
    if (next >= 0 && list.at(next).seconds == UNREADABLE) next = -1;
    if (next < 0) return player->queue_next(nullptr);
    Source s = source(next, next_token = ++token);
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
        if (!stop_after) following = list.step(current, 1, true);
        else say(L"Stopped after this track");
    } else {
        failures++;
        say(L"Skipped, cannot read: " + file_name(list.at(current).path));
        if (failures < int(list.tracks.size())) following = list.step(current, 1, false);
    }
    following >= 0 ? follow(following) : stop();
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
        if (player->paused() && to > 0 && player->seconds() > to - 0.005) seek(std::max(0.0, from));
        player->pause(!player->paused());
    } else return;
    show();
}
void App::stop() {
    if (recorder) return stop_recording();
    halt();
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
    TrackId id = list.step(current, delta, false);
    if (id >= 0) follow(id);
}
void App::seek(double seconds) {
    if (!playing) return;
    double all = list.at(current).seconds;
    player->seek(std::max(0.0, all > 0 ? std::min(seconds, all - 0.2) : seconds));
    dirty_live();
}
void App::set_volume(int v) {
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
    recorder = std::make_unique<Recorder>(window, out, set.mic);
    show();
}
void App::stop_recording() {
    auto done = std::move(recorder);
    Str path = done->stop(), error = done->error();
    level = level_peak = 0;
    if (!path.empty()) {
        add_file(path, done->seconds());
        cut_follow();
    }
    show();
    if (!error.empty()) say((path.empty() ? L"Cannot record: " : L"Recording stopped: ") + error);
    else say(path.empty() ? L"Nothing was recorded" : L"Saved " + file_name(path));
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
    Str path = list.at(cut_track).path;
    double start = std::max(0.0, from), finish = to;
    auto times = carry_over(marks->of(path), start, finish, remove);
    for (auto& t : savers) t.join();
    savers.clear();
    saving = true;
    savers.emplace_back([=, this, boost = set.boost] {
        auto* done = new Saved{{}, {}, UNKNOWN, times};
        done->path = save_clip(path, start, finish, remove, boost, done->error);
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
    chosen = i;
    if (i >= 0) top_row = std::min(std::max(top_row, i - room() + 1), i);
    scroll(0);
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
    plan_next();
    dirty_all();
    scan();
}

void App::open_folder(const Str& folder) {
    Str error;
    if (!list.load(folder, error) && !same(folder, out)) say(L"Cannot open the folder: " + error);
    set.folder = same(folder, out) ? L"" : folder;
    set.list_file.clear();
    after_list();
}

// Files from Explorer, dropped or on the command line. One file: its folder, so that Next works.
void App::open_files(std::vector<Str> paths) {
    if (paths.empty()) return;
    Str error;
    TrackId first = -1;
    if (is_list(paths[0])) {
        if (!list.load_m3u(paths[0], error)) return say(L"Cannot open the playlist: " + error);
        set.list_file = list.file;
    } else if (paths.size() == 1 && is_folder(paths[0])) open_folder(paths[0]);
    else if (paths.size() == 1) {
        if (!is_audio(paths[0])) return say(L"Cannot play this kind of file");
        auto look_up = [&] {
            for (TrackId id : list.tracks)
                if (same(list.at(id).path, paths[0])) first = id;
        };
        look_up();
        if (first < 0 && !same(list.folder, folder_of(paths[0]))) open_folder(folder_of(paths[0])), look_up();
        if (first < 0) first = list.add(paths[0]);
    } else {
        list.folder = list.file = L"";
        list.tracks.clear();
        list.queue.clear();
        list.add_all(paths);
        set.list_file.clear();
    }
    SetWindowTextW(find_box, L"");
    if (first < 0 && !list.tracks.empty()) first = list.tracks[0];
    after_list(first);
    if (first < 0) return say(L"No music in there");
    if (recorder) return say(L"Locked while recording");
    cursor = 0;
    resume = -1;
    play(first);
}

// Read missing lengths and tags in the background, the current track first.
struct Scanned { bool last; std::shared_ptr<bool> quit; struct One { TrackId id; double seconds; Tags tags; }; std::vector<One> all; };
void App::stop_scan() {
    if (scan_quit) *scan_quit = true;
    if (scanner.joinable()) scanner.join();
}
void App::scan() {
    stop_scan();
    std::vector<std::pair<TrackId, Str>> todo;
    for (TrackId id : list.tracks)
        if (!list.at(id).scanned) todo.emplace_back(id, list.at(id).path);
    if (todo.empty()) return;
    std::stable_partition(todo.begin(), todo.end(), [&](auto& t) { return t.first == current; });
    scan_quit = std::make_shared<bool>(false);
    scanner = std::thread([todo = std::move(todo), quit = scan_quit, window = window] {
        SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
        auto* batch = new Scanned{false, quit, {}};
        ULONGLONG sent = GetTickCount64();
        for (size_t i = 0; i < todo.size() && !__atomic_load_n(quit.get(), __ATOMIC_RELAXED); i++) {
            batch->all.push_back({todo[i].first, file_seconds(todo[i].second), read_tags(todo[i].second)});
            if (GetTickCount64() - sent > 250 && i + 1 < todo.size()) {
                if (!PostMessageW(window, WM_SCANNED, 0, LPARAM(batch))) delete batch;
                batch = new Scanned{false, quit, {}};
                sent = GetTickCount64();
            }
        }
        batch->last = !__atomic_load_n(quit.get(), __ATOMIC_RELAXED);
        if (!PostMessageW(window, WM_SCANNED, 0, LPARAM(batch))) delete batch;
    });
}
void App::scanned(void* result) {
    std::unique_ptr<Scanned> batch(static_cast<Scanned*>(result));
    for (auto& one : batch->all) {
        Track& t = list.at(one.id);
        if (t.seconds < 0) t.seconds = one.seconds;
        t.tags = std::move(one.tags);
        t.scanned = true;
    }
    if (batch->last && set.sort == L"title" && !list.folder.empty() && !edit) {  // the titles are known only now
        int row = top_row;
        list.arrange();
        refilter();
        if (chosen < row || chosen >= row + room()) scroll(row - top_row);
        plan_next();
    }
    name_window();
    if (open(Panel::Playlist)) dirty(rows_area());
    dirty_live();
    if (open(Panel::Cut)) dirty({0, top(Panel::Cut), float(W), skin().cut_height});
}

bool App::busy(TrackId id) {
    if (!recorder || !same(list.at(id).path, recorder->path())) return false;
    say(L"That file is being recorded");
    return true;
}
// Let go of a file so that Windows allows changing it.
App::Released App::release(TrackId id) {
    stop_scan();
    if (cut_track == id) cut_unload();
    if (next == id) {
        player->queue_next(nullptr);
        next = -1;
    }
    Released was;
    if (playing && current == id) {
        was = {player->seconds(), player->paused()};
        halt(true);
    }
    return was;
}

static WNDPROC edit_proc;
static LRESULT CALLBACK edit_keys(HWND box, UINT m, WPARAM w, LPARAM l) {
    bool find = box == app->find_box;
    if (m == WM_KEYDOWN && (w == VK_RETURN || w == VK_ESCAPE)) {
        if (!find) w == VK_RETURN ? app->finish_edit() : app->cancel_edit();
        else if (w == VK_RETURN && GetKeyState(VK_SHIFT) < 0) app->toggle_queue(app->selected());
        else if (w == VK_RETURN) app->play(app->selected());
        else {
            SetWindowTextW(box, L"");
            SetFocus(app->window);
        }
        return 0;
    }
    if (m == WM_KEYDOWN && find && (w == VK_UP || w == VK_DOWN)) {
        app->choose(std::clamp(app->chosen + (w == VK_DOWN ? 1 : -1), app->view.empty() ? -1 : 0, int(app->view.size()) - 1));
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
void App::toggle_queue(TrackId id) {
    if (id < 0) return;
    auto at = std::find(list.queue.begin(), list.queue.end(), id);
    if (at == list.queue.end()) list.queue.push_back(id);
    else list.queue.erase(at);
    plan_next();
    dirty_all();
}
// 0 name, 1 date, 2 title, 3 folder, 4 turn round, 5 mix. A folder stays sorted; other lists are put in order once.
void App::sort_list(int how) {
    static const wchar_t* const names[] = {L"name", L"date", L"title", L"path"};
    if (!list.folder.empty() && how < 5) {
        if (how == 4) set.reverse = list.reverse = !set.reverse;
        else set.sort = list.sort = names[how];
    } else if (how == 5) {
        if (!list.folder.empty()) list.folder.clear(), set.list_file.clear();  // no longer that folder's order
        list.mix_once();
    } else list.sort_once(how == 4 ? L"" : names[how], how == 4);
    list.arrange();
    after_list();
}
void App::drop_missing() {
    std::vector<TrackId> gone;
    int count = list.drop_missing(gone);
    for (TrackId id : gone) {
        if (current == id && playing) halt();
        if (current == id) current = -1;
        if (cut_track == id) cut_show(-1);
    }
    after_list();
    say(count ? L"Taken off the list: " + std::to_wstring(count) + (count == 1 ? L" missing file" : L" missing files") : L"No files are missing");
}
void App::rename() {
    TrackId id = selected();
    if (id < 0 || !open(Panel::Playlist) || busy(id)) return;
    choose(chosen);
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
        marks->put(old, {});
        marks->put(path, times);
        cancel_edit();
        list.arrange();
    }
    if (!path.empty()) after_list(id);
    if (was.at >= 0) play(id, was.at, was.paused, false);
    if (cut_track == id) cut_load();
    plan_next();
    scan();
    dirty_all();
}
void App::erase() {
    TrackId id = selected();
    if (id < 0 || !open(Panel::Playlist) || busy(id)) return;
    Str path = list.at(id).path;
    if (MessageBoxW(window, (L"Move this file to the Recycle Bin?\n\n" + file_name(path)).c_str(), L"Recorder", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    Released was = release(id);
    bool gone = false;
    for (int tries = 0; tries < 10 && !(gone = recycle(window, path)); tries++) Sleep(50);
    if (gone) {
        int at = chosen;
        TrackId after = at + 1 < int(view.size()) ? view[at + 1] : at > 0 ? view[at - 1] : -1;
        marks->put(path, {});
        if (current == id) current = -1;
        if (cut_track == id) cut_show(-1);
        list.remove(id);
        return after_list(after);
    }
    say(L"Could not delete " + file_name(path));
    if (was.at >= 0) play(id, was.at, was.paused, false);
    cut_load();
    scan();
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
        COMDLG_FILTERSPEC kinds[] = {{L"Playlists", L"*.m3u8;*.m3u"}};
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

void App::list_menu() {
    TrackId id = selected();
    HMENU menu = CreatePopupMenu();
    add(menu, 1, L"Open playlist…");
    add(menu, 2, L"Save as playlist…", false, !list.tracks.empty());
    add(menu, 3, L"Recordings folder", same(list.folder, out));
    add_line(menu);
    add(menu, 4, L"Play selected next\tQ", false, id >= 0);
    add(menu, 5, L"Clear the queue", false, !list.queue.empty());
    add_line(menu);
    bool kept = !list.folder.empty();  // a folder stays sorted like this; another list is sorted once
    HMENU order = CreatePopupMenu();
    add(order, 10, L"By name", kept && set.sort == L"name");
    add(order, 11, L"By date, newest first", kept && set.sort == L"date");
    add(order, 12, L"By artist and title", kept && set.sort == L"title");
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
        case 7:
            set.subfolders = list.deep = !set.subfolders;
            if (kept) run(B_REFRESH);
            return say(set.subfolders ? L"Folders are opened with their subfolders" : L"Folders are opened without their subfolders");
        case 1:
            path = pick(window, false, false, start);
            if (path.empty()) return;
            if (!list.load_m3u(path, error)) return say(L"Cannot open the playlist: " + error);
            set.list_file = list.file;
            SetWindowTextW(find_box, L"");
            return after_list();
        case 2:
            path = pick(window, false, true, start);
            if (path.empty()) return;
            if (!list.save_m3u(path, error)) return say(L"Not saved: " + error);
            set.list_file = list.file;
            after_list();
            return say(L"Saved " + file_name(path));
        case 3: return open_folder(out);
        case 4: return key('Q', false);
        case 5: list.queue.clear(); plan_next(); return dirty_all();
    }
}
void App::row_menu() {
    TrackId id = selected();
    if (id < 0) return;
    HMENU menu = CreatePopupMenu();
    add(menu, 1, L"Play\tEnter");
    add(menu, 2, L"Play next\tQ");
    add_line(menu);
    add(menu, 3, L"Rename\tF2");
    add(menu, 4, L"Delete\tDel");
    if (list.folder.empty()) {
        add(menu, 5, L"Take off this list");
        add(menu, 6, L"Move up", false, chosen > 0 && view.size() == list.tracks.size());
        add(menu, 7, L"Move down", false, chosen + 1 < int(view.size()) && view.size() == list.tracks.size());
    }
    add(menu, 8, L"Show in Explorer");
    POINT p;
    GetCursorPos(&p);
    int choice = popup(window, menu, p.x, p.y);
    if (choice == 1) play(id);
    else if (choice == 2) key('Q', false);
    else if (choice == 3) rename();
    else if (choice == 4) erase();
    else if (choice == 5) {
        if (current == id && playing) halt();
        if (current == id) current = -1;
        if (cut_track == id) cut_show(-1);
        list.remove(id);
        after_list();
    } else if (choice == 6 || choice == 7) {
        list.move(id, chosen + (choice == 6 ? -1 : 1));
        after_list(id);
    } else if (choice == 8) {
        Str args = L"/select,\"" + list.at(id).path + L"\"";
        ShellExecuteW(window, nullptr, L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
    }
}
void App::main_menu() {
    auto mics = microphones(), outs = speakers();
    HMENU menu = CreatePopupMenu(), m = CreatePopupMenu(), o = CreatePopupMenu(), k = CreatePopupMenu();
    add(m, 100, L"Default microphone", set.mic.empty());
    for (size_t i = 0; i < mics.size(); i++) add(m, 101 + int(i), escaped(mics[i]), set.mic == mics[i]);
    add(o, 200, L"Windows default", set.output.empty());
    for (size_t i = 0; i < outs.size(); i++) add(o, 201 + int(i), escaped(outs[i]), set.output == outs[i]);
    for (int i = 0; i < 4; i++) add(k, 300 + i, i == 3 ? L"Off" : HOTKEYS[i], set.hotkey == HOTKEYS[i]);
    add_menu(menu, m, L"Microphone");
    add_menu(menu, o, L"Play on");
    add_menu(menu, k, L"Record from any program");
    add(menu, 1, L"Media keys work in any program", set.media_keys);
    add(menu, 2, L"Even out loudness (ReplayGain)", set.replaygain);
    add_line(menu);
    add(menu, 7, L"Stop after this track\tCtrl+V", stop_after, playing);
    add(menu, 8, L"Go to a time…\tCtrl+J", false, playing);
    add(menu, 9, L"Show the time left", set.remaining);
    add_line(menu);
    add(menu, 3, L"Bookmark\tN");
    add(menu, 4, L"Equalizer\tE", set.eq_open);
    add(menu, 5, L"Skins\tK", set.skins);
    add(menu, 6, L"Always on top\tCtrl+T", set.on_top);
    POINT p;
    GetCursorPos(&p);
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
        mic->ask(set.mic);
    } else if (choice == 1) {
        set.media_keys = !set.media_keys;
        if (set_media_keys(window, set.media_keys) < 4 && set.media_keys) say(L"Another program uses some of the media keys");
    } else if (choice == 2) {
        set.replaygain = !set.replaygain;
        if (playing) play(current, player->seconds(), player->paused(), false);
        say(set.replaygain ? L"Loudness evened out where files say how" : L"Loudness as in the files");
    } else if (choice == 3) bookmark();
    else if (choice == 4) run(B_EQ);
    else if (choice == 5) run(B_SKINS);
    else if (choice == 6) key(1000, false);
    else if (choice == 7) toggle_stop_after();
    else if (choice == 8) jump_box();
    else if (choice == 9) set.remaining = !set.remaining, dirty_live();
}

// ---- window

void App::say(const Str& text) {
    message = text;
    SetTimer(window, T_MESSAGE, 4000, nullptr);
    dirty_live();
}
void App::name_window() {  // seen in the taskbar
    Str name = recorder ? L"Recording" : playing ? list.at(current).label() + L" - Recorder" : L"Recorder";
    if (name != caption) SetWindowTextW(window, (caption = name).c_str());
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
    static const wchar_t* const names[BUTTONS] = {
        L"Equalizer (E)", L"Skins (K)", L"Minimize", L"Shrink to a strip, or back", L"Close", L"Previous (Z)", L"Play (X)", L"Pause (C)", L"Stop (V)",
        L"Next (B)", L"Record, or stop and save (R)", L"Play in random order", L"Repeat: off, all, one", L"Cut out a clip", L"Playlist (Ctrl+F finds)",
        L"Equalizer on or off", L"All levels to 0", L"Choose or save a sound", L"Zoom out (-)", L"Zoom in (+)", L"Show the marked section",
        L"Show the whole file", L"Remove the marks (Esc)", L"Make saved clips as loud as possible", L"Save without the marked section (Ctrl+X)",
        L"Save the marked section (S)", L"Open a folder (Ctrl+O)", L"Read the list again", L"Sort by name, date, title or folder", L"Playlists, queue and sorting"};
    Spotted now = pressed ? Spotted{} : spot(x, y);
    if (now.on == tip_for.on && now.i == tip_for.i) return;
    tip_for = now;
    const wchar_t* text = now.on == On::Button ? names[now.i] : now.on == On::Speed ? L"Playback speed ([ and ])" : now.on == On::Visual ? L"Spectrum, waveform or off"
        : now.on == On::Clock ? L"Time played or time left" : now.on == On::Clip ? L"Lights when the microphone was too loud. Click to reset"
        : now.on == On::Mute ? L"Microphone on or off" : now.on == On::Gain ? L"Microphone level" : now.on == On::Volume ? L"Volume (the wheel works anywhere up here)"
        : now.on == On::Level ? L"Double-click to type a level" : nullptr;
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
        case B_CLOSE: DestroyWindow(window); return;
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
            return open_folder(folder);
        }
        case B_REFRESH: {
            if (!list.folder.empty()) return open_folder(list.folder);
            Str error;
            if (!list.file.empty() && !list.load_m3u(Str(list.file), error)) return say(L"Cannot open the playlist: " + error);
            return after_list();
        }
        case B_SORT:
            if (list.folder.empty()) return say(L"A playlist keeps its own order. LIST can sort it once");
            return sort_list(set.sort == L"name" ? 1 : set.sort == L"date" ? 2 : set.sort == L"title" ? 3 : 0);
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
        case 'E': return run(B_EQ);
        case 'N': return bookmark();
        case VK_OEM_COMMA: return go_bookmark(-1);
        case VK_OEM_PERIOD: return go_bookmark(1);
        case VK_OEM_4: return set_speed(-1);
        case VK_OEM_6: return set_speed(1);
        case VK_HOME: return cut_go(set.cut ? std::max(0.0, from) : 0);
        case VK_ESCAPE: return set_marks(NONE, NONE);
        case VK_RETURN: return play(selected());
        case VK_F2: return rename();
        case VK_DELETE: return erase();
        case 'Q': return toggle_queue(selected());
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
        case On::Mute: a.mic->ask(a.set.mic, -1, !a.mic->muted()); break;
        case On::Seek: if (!a.playing || a.list.at(a.current).seconds <= 0) a.pressed = false; break;
        case On::Rows: {
            int i = a.top_row + int((y - a.rows_area().y - a.skin().rows.pad) * a.scale) / a.row_height();
            if (!a.view.empty()) a.choose(std::clamp(i, 0, int(a.view.size()) - 1));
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
        case On::Gain: a.mic->ask(a.set.mic, int(std::round(along(s.gain) * 100))); break;
        case On::Seek: a.drag_seconds = along(s.seek) * a.list.at(a.current).seconds; a.dirty_slider(s.seek); break;
        case On::Fader: {
            float up = 1 - 2 * std::clamp((y - a.top(Panel::Eq) - EQ_TOP) / EQ_TALL, 0.f, 1.f);
            int value = int(std::round(up * (a.held.i > BANDS ? 100 : EQ_MOST)));
            if (a.held.i > BANDS && std::abs(value) < 6) value = 0;  // the middle is easy to hit
            a.set_fader(a.held.i, value);
            break;
        }
        case On::Wave: a.wave_motion(x); break;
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

LRESULT App::handle(UINT m, WPARAM w, LPARAM l) {
    if (m == taskbar_message()) return taskbar_buttons(window, taskbar = live(), true), 0;
    float x = GET_X_LPARAM(l) / scale, y = GET_Y_LPARAM(l) / scale;
    switch (m) {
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
            } else if (w == T_FILES) {
                KillTimer(window, w);
                open_files(std::move(waiting));
                waiting.clear();
            }
            return 0;
        case WM_LBUTTONDOWN: press(*this, x, y, false); motion(*this, x, y); return 0;
        case WM_LBUTTONDBLCLK: {
            press(*this, x, y, true);
            if (pressed) motion(*this, x, y);
            return 0;
        }
        case WM_MOUSEMOVE: motion(*this, x, y); hover(x, y); return 0;
        case WM_LBUTTONUP: let_go(*this, x, y); return 0;
        case WM_CAPTURECHANGED: if (HWND(l) != window && pressed) { pressed = false; drag_seconds = NONE; wave_grab = 0; dirty_all(); } return 0;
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
            else if (s.on == On::Gain && mic->level() >= 0) mic->ask(set.mic, std::clamp(mic->level() + 5 * up, 0, 100));
            else if (s.on == On::Seek && playing) cut_go(position() + 5 * up);
            else if (y < (shaded ? float(BAR_H) : skin().height)) set_volume(set.volume + 5 * up);
            return 0;
        }
        case WM_KEYDOWN: key(w, l & (1 << 30)); return 0;
        case WM_HOTKEY:
            if (w == HOTKEY_RECORD) {
                show_window();
                record();
            } else key(w == HOTKEY_PLAY ? VK_MEDIA_PLAY_PAUSE : w == HOTKEY_STOP ? VK_MEDIA_STOP : w == HOTKEY_PREV ? VK_MEDIA_PREV_TRACK : VK_MEDIA_NEXT_TRACK, false);
            return 0;
        case WM_COMMAND:
            if (HIWORD(w) == TASKBAR_CLICK) return handle(WM_HOTKEY, LOWORD(w), 0);
            if (HIWORD(w) == EN_CHANGE && HWND(l) == find_box) refilter(), dirty_all();
            if (HIWORD(w) == EN_KILLFOCUS && edit && HWND(l) == edit) cancel_edit();
            return 0;
        case WM_CTLCOLOREDIT:
            SetTextColor(HDC(w), GREEN);
            SetBkColor(HDC(w), skin().entry);
            return LRESULT(edit_brush);
        case WM_ACTIVATE:
            if (LOWORD(w)) mic->ask(set.mic);  // it may have changed in Windows
            break;
        case WM_SETFOCUS: return 0;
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
            else {
                list.add_all(paths);
                set.list_file.clear();
                after_list();
            }
            return 0;
        }
        case WM_COPYDATA: {
            std::vector<Str> paths;
            if (!received_files(l, paths)) return FALSE;
            if (IsIconic(window)) ShowWindow(window, SW_RESTORE);
            SetForegroundWindow(window);
            // Explorer starts the program once for each selected file, so wait a moment for the rest
            waiting.insert(waiting.end(), paths.begin(), paths.end());
            if (!waiting.empty()) SetTimer(window, T_FILES, 300, nullptr);
            return TRUE;
        }
        case WM_AUDIO: audio_event(w, int(l)); return 0;
        case WM_MIC_LEVEL: dirty_live(); return 0;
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
        case WM_ENDSESSION: if (w) close(); return 0;
        case WM_DESTROY:
            close();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(window, m, w, l);
}

void App::close() {
    if (!player) return;
    TrackId last = resume >= 0 ? resume : current;
    set.last_file = last >= 0 ? list.at(last).path : L"";
    set.last_at = int(std::clamp(resume >= 0 ? resume_at : playing ? player->seconds() : 0.0, 0.0, 2e6) * 1000);
    if (recorder) recorder->stop();
    recorder.reset();
    halt(true);
    stop_scan();
    cut_unload();
    for (auto& t : savers) t.join();  // closing lets a clip finish
    savers.clear();
    RECT r;
    if (!IsIconic(window) && GetWindowRect(window, &r)) set.x = r.left, set.y = r.top;
    set.save(data + L"\\recorder.json");
    set_media_keys(window, false);
    set_record_hotkey(window, L"off");
    mic.reset();
    player.reset();
}

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (!app || (app->window && h != app->window) || !app->player) return DefWindowProcW(h, m, w, l);
    return app->handle(m, w, l);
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
    window = CreateWindowExW(WS_EX_APPWINDOW, CLASS, L"Recorder", WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN, 0, 0, 10, 10, nullptr, nullptr, module, nullptr);
    if (!window) return false;
    list.sort = set.sort;
    list.repeat = set.repeat;
    list.shuffle = set.shuffle;
    list.deep = set.subfolders;
    list.reverse = set.reverse;
    find_box = make_edit(window, module, 0);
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
    Str error;
    if (!set.list_file.empty() && list.load_m3u(set.list_file, error)) after_list();
    else open_folder(!set.folder.empty() && is_folder(set.folder) ? set.folder : out);
    for (TrackId id : list.tracks)
        if (!set.last_file.empty() && same(list.at(id).path, set.last_file)) current = resume = id, resume_at = set.last_at / 1000.0;
    if (resume >= 0) select(resume);
    if (set.on_top) SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    if (!set_record_hotkey(window, set.hotkey)) say(L"Another program uses " + set.hotkey + L". Right-click to pick other keys");
    if (set.media_keys) set_media_keys(window, true);
    accept_drops(window);
    if (set.cut) cut_show(selected());
    ShowWindow(window, SW_SHOW);
    SetForegroundWindow(window);
    SetFocus(window);
    mic->ask(set.mic);
    return true;
}

int WINAPI wWinMain(HINSTANCE module, HINSTANCE, PWSTR line, int) {
    wchar_t text[MAX_PATH * 4];
    GetModuleFileNameW(nullptr, text, MAX_PATH * 4);
    Str exe = text;
    if (!wcscmp(line, L"--register")) return !register_files(exe);
    if (!wcscmp(line, L"--unregister")) return !unregister_files();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    SetCurrentProcessExplicitAppUserModelID(L"Workstation.Recorder");

    App it;
    DWORD got = GetEnvironmentVariableW(L"RECORDER_DATA", text, MAX_PATH * 4);  // another settings folder, for tests
    bool testing = got && got < MAX_PATH * 4;
    if (!testing) got = GetEnvironmentVariableW(L"APPDATA", text, MAX_PATH * 4);
    it.data = Str(text, got) + (testing ? L"" : L"\\Workstation");
    CreateDirectoryW(it.data.c_str(), nullptr);
    auto files = command_line_files();
    if (!testing && !first_instance(L"Workstation.Recorder")) {
        if (send_to_first(CLASS, files)) return 0;
        if (!first_instance(L"Workstation.Recorder")) return 1;  // it hangs; otherwise it has just ended, so go on
    }
    it.out = recordings_dir(folder_of(folder_of(folder_of(exe))) + L"\\.env");
    app = &it;
    if (!it.start(module)) return 1;
    if (!files.empty()) it.open_files(files);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    app = nullptr;
    return 0;
}
