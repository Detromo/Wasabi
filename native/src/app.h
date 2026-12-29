// The window: what is open, what plays, mouse, keys and drawing. Everything here runs on the one UI thread.
#pragma once
#include <memory>
#include <thread>
#include "access.h"
#include "audio.h"
#include "core.h"
#include "loudness.h"
#include "shell.h"
#include "skin.h"
#include "sleep.h"

constexpr Color GREEN = RGB(0x35, 0xe8, 0x67), RED = RGB(0xff, 0x3b, 0x3b), BLUE = RGB(0x7f, 0xd0, 0xff), WHITE = 0xffffff;
constexpr double NONE = -1;  // an unmarked side of the clip
// Posted to the window: a screen reader's press, and a FLAC that is done (WM_APP + 8 is the stations')
constexpr UINT WM_PRESS = WM_APP + 9, WM_CONVERTED = WM_APP + 10;
constexpr UINT WM_TAGGED = WM_APP + 12;  // tags were saved, or could not be
constexpr UINT WM_TAGS_READ = WM_APP + 13;
constexpr UINT WM_COMMANDS = WM_APP + 11;  // commands of another start wait to be carried out

enum class On { Nothing, Move, Grip, Button, SkinChip, Speed, Visual, Clock, Clip, Mute, Gain, Volume, Seek, Fader, Level, Rows, Wave, Text };  // Text: title and messages
struct Spotted { On on = On::Nothing; int i = 0; };
constexpr int EDIT_TIME = -100, EDIT_PRESET = -101;  // App::edit_what, besides levels and tracks

// The record hotkey from any program starts and stops, but does not wipe away a failure nobody has seen yet
inline bool hotkey_may_record(const Str& problem) { return problem.empty(); }
// Whose level and mute to show and change: the microphone being recorded, if there is one, else the chosen one
inline MicTarget watched_mic(const Str& recording_id, const Str& chosen) {
    return recording_id.empty() ? MicTarget{chosen} : MicTarget{recording_id, true};
}
// The part of its sound file that a track is, for playing, the waveform and clips. The name is for clips
inline Piece piece_of(const Track& t) {
    if (!t.piece()) return {};
    Str name = t.file.substr(t.file.find_last_of(L'\\') + 1);
    name = name.substr(0, name.rfind(L'.')) + L" - " + t.path.substr(t.path.find(L'|') + 1);
    if (!t.tags.title.empty()) name += L" " + t.tags.title;
    return {t.from * 588LL, t.to < 0 ? -1 : t.to * 588LL, name};  // 1/75 s is 588 frames
}
struct Scan {  // shared with the background thread, which may outlive its turn on a drive that is away
    bool quit = false, lost = false;  // lost: a cue sheet could not be read
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ~Scan() { CloseHandle(done); }
};

struct App;
struct Reader : AccessHost {  // the controls, for a screen reader (draw.cpp)
    App& app;
    explicit Reader(App& a) : app(a) {}
    int count() override;
    bool item(int, AccessItem&) override;
    int at(POINT) override;
    int focus() override;
    void press(int) override;
};

struct App {
    HWND window{};
    HINSTANCE instance{};
    float scale = 1;
    Str data, out;  // folders: settings, recordings
    Settings set;
    std::unique_ptr<Bookmarks> marks;
    Playlist list;
    Art art;
    std::unique_ptr<Player> player;
    std::unique_ptr<Recorder> recorder;
    std::unique_ptr<MicLevel> mic;

    // playback
    bool playing = false;
    TrackId current = -1, next = -1;
    int token = 0, now_token = 0, next_token = 0, failures = 0;  // token: the last one given out
    bool stop_after = false;                  // stop when this track ends
    TrackId resume = -1;                      // was open when the program closed last time: goes on from resume_at
    double resume_at = 0;

    // window
    bool shaded = false;
    float tops[5]{-1, -1, -1, -1, -1}, height = 0;  // by Panel; -1: closed
    HDC back{};
    HBITMAP bitmap{};
    SIZE back_size{};
    Spotted held;      // under the mouse button
    bool pressed = false;
    POINT grab{};
    RECT grab_window{};
    int wheel = 0;     // turned, but not a whole step yet
    HWND tip{};
    Spotted tip_for;
    int taskbar = -1;  // what its buttons show; -1: not made yet
    Str caption;
    int grab_height = 0;
    double drag_seconds = NONE;
    Str message;
    Str problem;        // "Recording stopped" or "Cannot record" while message says why; stays until a click or key
    int mic_seen = -1;  // the microphone's level and mute as last drawn
    int timer_ms = 0, drawn_second = -1, shift = 0;
    bool scrolling = false, clipped = false, saving = false;
    float peaks[64]{}, heights[64]{}, level = 0, level_peak = 0;
    ULONGLONG peak_time = 0;

    // playlist panel
    std::vector<TrackId> view;
    int chosen = -1, top_row = 0;
    std::vector<TrackId> picked;         // several rows; sorted. The chosen row is always one of them
    std::vector<Str> queue_waiting;      // queued tracks of cue sheets there was no time to read: kept for the next start
    bool keep_last = false;              // the same for the track to go on with, until something is played
    bool away = false;                   // what was open last could not be: it stays saved until something else is opened
    std::vector<TrackId> told_lost;      // the list already reported to have unreadable cue sheets
    int anchor = -1;                     // where a range with Shift starts
    int drop_row = -1;                   // rows are being dragged to before this one
    bool pick_one = false;               // the click was on one of several: pick only it, unless it becomes a drag
    struct Kept { std::vector<TrackId> tracks; Str folder, file, list_file; bool own = false, there = false;
                  bool away = false; Str saved; std::vector<Str> waiting; } undone;  // saved: set.folder
    HWND find_box{}, edit{};
    HBRUSH edit_brush{};
    int edit_what = 0;  // a TrackId when renaming, -1 - fader, or EDIT_...

    // CUT panel
    TrackId cut_track = -1;
    std::unique_ptr<Wave> wave;
    double from = NONE, to = NONE, cursor = 0, left = 0, span = 0, focus = 0;
    Str cut_file;     // what the marks and the waveform were made of: a cue track can change under them
    Piece cut_piece;
    int wave_grab = 0;  // 1 new, 2 scroll, 3 start bar, 4 end bar
    float wave_origin = 0;
    bool wave_moved = false;
    std::vector<short> low, high;

    // background work
    std::thread scanner;
    std::shared_ptr<Scan> scanning;
    std::vector<std::thread> savers;
    std::vector<Str> waiting;  // files from Explorer, collected for a moment
    std::vector<Str> waiting_add;  // the same, only for the list
    ULONGLONG media_time = 0;
    int media_key = 0;

    const Skin& skin() const { return art.skin(); }
    int u(float v) const { return art.px(v); }
    bool open(Panel p) const { return tops[int(p)] >= 0; }
    float top(Panel p) const { return tops[int(p)]; }

    // app.cpp: start, windows messages, actions
    bool start(HINSTANCE);
    LRESULT handle(UINT, WPARAM, LPARAM);
    void close(bool session_ends = false);
    void resize(int x, int y);
    void resize();
    void run(ButtonId);
    void key(WPARAM code, bool repeated);
    void say(const Str&);
    void fail(const Str& what, const Str& why);
    void dismiss();
    void remote(UINT, WPARAM, LPARAM);
    void show();  // something changed: redraw and animate if needed
    void set_skin(const Str&);
    void toggle(bool& panel);
    void show_window();
    void name_window();
    void hover(float x, float y);
    void find();
    void jump_box();
    void toggle_queue(const std::vector<TrackId>&);
    void toggle_stop_after();

    void play(TrackId, double at = 0, bool paused = false, bool chosen_by_user = true);
    void follow(TrackId);
    void halt(bool wait = false);
    void play_key();
    void pause();
    void stop();
    void skip(int delta);
    void seek(double);
    void plan_next();
    void audio_event(WPARAM, int);
    Source source(TrackId, int token);
    float now_gain = 0, next_gain = 0;  // what the player was given for current and next
    Sound sound() const;
    void send_sound() { player->set(sound()); }
    void set_volume(int);
    void set_speed(int delta);
    void mute();
    int volume_before = 70;
    void ask_mic(int level = -1, int muted = -1);
    bool mic_unused() const { return recorder ? taping.playing : set.record_playing; }  // other programs are recorded, or next
    bool mic_muted() const { return !mic_unused() && mic->level() >= 0 && mic->muted(); }
    bool live() const { return recorder ? !recorder->paused() : playing && !player->paused(); }
    double position() const { return playing ? player->seconds() : cursor; }
    double clock_seconds() const { return recorder ? recorder->seconds() : !playing ? 0 : drag_seconds >= 0 ? drag_seconds : player->seconds(); }

    void record();
    void stop_recording();
    void add_file(const Str& path, double seconds);
    RecordOptions taping;              // of the recording going on: read when it started
    bool taping_flac = false;
    std::vector<Str> converting;       // WAVs being made into FLAC, by threads in savers
    volatile bool flac_quit = false;   // Windows is shutting down: keep the WAV
    ULONGLONG spare = 256ull << 20;   // free space a conversion leaves, so that it cannot make a recording fail
    bool leaving = false;             // the window was asked to close and waits for a FLAC
    void make_flac(const Str& wav);
    void no_flac(const Str& why);
    void converted(void*);
    void finish_flacs();
    bool finish_first();              // true: not to be closed yet
    void save_state();                // the lists and settings, as at closing
    void stop_keeping_place();        // Play goes on there, also after a restart

    // tag_box.cpp: "Edit title, artist, album\u2026". Tags are read on a thread of their own, saves run in savers
    std::vector<Str> tagging;          // files being saved
    bool reading = false;              // the tags of the song asked for are being read
    unsigned tag_ms = 0, ask_ms = 0;   // longer only for tests: saving and reading start this late
    int asked = 0;                     // the last request to read tags; an earlier one is dropped
    bool asking = false;               // the editor is open
    int boxes = 0;                     // boxes with a result, open
    TrackId after_save = -1;           // its turn came while it was being saved
    int after_save_token = 0;
    Str no_tags(TrackId);              // why its details cannot be edited now, for the menu; empty: they can
    void edit_tags(TrackId);
    void tags_read(void*);
    void tags_saved(void*);
    bool saving_tags(TrackId);
    void tell_box(const Str&);
    void close_if_done();              // the window was asked to close and waited

    // sleep timer: fades through sound() and never changes set.volume
    SleepTimer sleeper;
    int sleep_minutes = 0;
    double sleep_level = 1;
    unsigned minute_ms = 60000;        // shorter only for tests
    unsigned scan_ms = 0;              // longer only for tests: the scan of lengths and tags starts this late
    void set_sleep(int minutes);
    void sleep_tick();
    void stay_awake(const wchar_t* why = L"Sleep timer off, playing on");  // while it fades: the timer is off
    int sleep_shown = 0;               // minutes left, as last drawn
    Str notice;                        // stays until a click or key, under any other message
    enum class Note { None, Flac, Music, Recording, Closing, Measured, Folder };  // what notice is about
    Note note = Note::None;
    void keep(const Str&, Note);
    void drop(Note);                   // takes notice away if it is about this
    void message_news();               // tells a screen reader

    // loudness: what files do not say themselves is measured here and kept in loudness.txt
    std::unique_ptr<LoudnessStore> loudness;
    std::unique_ptr<LoudnessScan> meter;  // made at the first measuring
    bool measuring = false;               // asked for, and not yet ended or stopped
    ScanProgress meter_before;            // counts of a stopped scan that is still ending
    int unturned = 0;  // the playback a finished scan left at its volume: no sudden change
    std::vector<Str> owed;  // files whose tags are being saved, taken out of a scan for it
    std::vector<Str> failed;  // files that could not be measured: not tried again unless asked
    bool again = false;       // a list was read while a scan ran: look once more when it ends
    std::vector<Track> meter_todo;  // what the scan was given
    bool unwritable = false;  // the data folder
    int meter_left_out = 0;               // files on network drives
    float gain_of(Track&);                // dB: the file's own first, never past the peak
    bool album_loudness(const Track&, Loudness&);
    void regain(bool chosen = false);                        // the gains may have changed
    bool measure(bool asked = true);  // not asked: only what is unknown, and nothing is stopped
    bool unmeasured(std::vector<Track>&, bool asked);                       // starts, or stops what is going on
    bool stop_measuring();                // true: it was measuring
    void measured();

    // commands of another start of Wasabi (commands.h)
    Commands pending;
    bool quiet = false;  // started by a command that is not to take the keyboard
    void obey(const Commands&);
    void obey_pending();
    void choose_sleep(int minutes);

    // screen reader
    Reader reader{*this};
    bool closing = false;
    TrackId told_row = -1;
    int told_at = -1;
    unsigned told_on = 0;
    int told_values[20]{};
    Str tip_text;
    Str name_of(Spotted) const;        // for tooltips and the screen reader
    std::vector<Spotted> controls() const;  // without the rows, which come after them
    RECT area_of(Spotted) const;       // window pixels; empty: not drawn
    void announce();
    void pressed_by_reader(int on, int which);

    void set_fader(int i, int value);
    int fader(int i) const { return i < BANDS ? set.eq_bands[i] : i == BANDS ? set.preamp : set.balance; }
    void use_eq();
    void eq_menu();
    Str preset() const;
    std::vector<std::pair<Str, std::vector<int>>> own_presets() const;
    void save_preset(const Str& name, bool remove);

    bool open_list(const Str&);
    bool open_folder(const Str&);
    void open_files(std::vector<Str>);
    void list_menu();
    void sort_list(int how);
    void drop_missing();
    void add_files(const std::vector<Str>&, Str* problem = nullptr);  // problem: why a cue sheet gave nothing
    void add_from_explorer(const std::vector<Str>&);
    void edited();      // the list is no longer what a file or folder says
    void keep_lists();  // for the next start
    bool requeue(const std::vector<Str>& paths, const Str& also);  // true: the list got more rows
    int sort_later = -1;  // sort once more when all titles are known
    void main_menu(bool keyboard = false);
    void row_menu(bool keyboard = false);
    POINT menu_at(bool keyboard, bool row);
    void after_list(TrackId select = -1);
    void refilter(TrackId select = -1);
    void scan();
    void stop_scan(DWORD wait);  // how long to wait for it to let go of its file
    void scanned(void*);
    TrackId selected() const { return chosen >= 0 && chosen < int(view.size()) ? view[chosen] : -1; }
    void select(TrackId);
    void choose(int);
    void choose_to(int);                 // with Shift: from the anchor to here
    void choose_also(int);               // with Ctrl: in or out
    void choose_all();
    bool is_picked(TrackId) const;
    std::vector<TrackId> picks() const;  // in the order shown
    void remember();                     // the list as it is, before a change
    void undo();
    void take_off();
    void drop_rows();
    void scroll(int);
    int row_height();
    int room();
    struct Released { double at = NONE; bool paused = false, cut = false; TrackId track = -1; };  // track: the one that played
    Released release(TrackId);
    bool busy(TrackId);
    bool refused(const std::vector<TrackId>&);  // a cue track cannot be renamed or deleted: says so
    std::vector<TrackId> of_sheet(const Str& cue);
    Str sheet_problem(const std::vector<Str>& paths);  // why a cue sheet among them gave nothing
    TrackId readable(TrackId);  // passes rows whose sheet is not read, for playback that goes on by itself
    void rename(TrackId);
    void erase();
    void edit_box(int what, RECT, const Str& text, float size, Face, bool centered);
    void finish_edit();
    void cancel_edit();

    void bookmark();
    void go_bookmark(int delta);
    void mark(int which);
    void set_marks(double start, double end);
    void save(bool remove);
    void saved(void*);

    // cut.cpp: the CUT panel
    void cut_show(TrackId);
    void cut_follow();
    void cut_load();
    bool cut_check();  // loads anew if the track has other sound now; true: what was shown is void
    void cut_unload();
    void cut_go(double);
    void look(double left, double span);
    void zoom(double factor, double around = NONE);
    void zoom_clip();
    void draw_cut(HDC);
    void wave_press(float x, float y);
    void wave_motion(float x);
    void wave_release(float x);
    double total() const;
    double shown() const;
    double end() const { return to < 0 ? total() : to; }
    float wave_x(double) const;
    double wave_at(float x) const;
    float playhead_x() const;
    float drawn_playhead = -99;

    // draw.cpp: drawing and where things are
    bool place(ButtonId, Box&) const;
    Box chip(int) const;
    Spotted spot(float x, float y) const;
    void paint(HDC, const RECT&);
    void draw_button(HDC, ButtonId);
    void draw_main(HDC);
    void draw_title(HDC);
    Str note_shown() const;
    void title_lines(Str& title, Str& info);
    float wrap(const Str& note, size_t& cut, bool& all);  // up to two lines; the size of the letters
    bool fits(const Str& note);
    std::vector<Str> row_names(int first, int last);  // of view rows; with the ending where two look alike
    void draw_visual(HDC);
    void show_visual();
    void main_back(HDC, const RECT&);
    void drop_base();
    HDC base{};
    HGDIOBJ base_old{};
    unsigned drawn_look = 0;
    void draw_meter(HDC);
    void draw_seek(HDC);
    void draw_eq(HDC);
    void draw_rows(HDC);
    void tick();  // only what moves
    void dirty(Box, float margin = 1);
    void dirty(ButtonId);
    void dirty_slider(const Slider&);
    void dirty_all() { InvalidateRect(window, nullptr, FALSE); }
    void dirty_live();  // clock, title, sliders of the main panel
    Box title_area() const;
    Box rows_area() const;
    Box clock_area() const;
    int lit(ButtonId) const;
};
