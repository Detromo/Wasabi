// Drawing and where things are. paint() draws whatever touches the dirty region; tick() marks only what moves.
#include <algorithm>
#include <cstdio>
#include "app.h"

static const wchar_t* const HERTZ[SLIDERS] = {L"60", L"125", L"250", L"500", L"1K", L"2K", L"4K", L"8K", L"12K", L"16K", L"PRE", L"BAL"};

static bool inside(const Box& b, float x, float y, float more = 0) {
    return x >= b.x && x < b.x + b.w && y >= b.y - more && y < b.y + b.h + more;
}

bool App::place(ButtonId id, Box& box) const {
    const Button& b = skin().buttons[id];
    if (!b.label || !open(b.panel) || (shaded && b.box.y >= 10)) return false;
    box = b.box;
    box.y += box.y < 0 ? height : top(b.panel);
    return true;
}
Box App::chip(int i) const {
    float w = (W - 20 + 5.f) / skins().size();
    return {10 + i * w, top(Panel::Skins) + 18, w - 5, 28};
}
Box App::rows_area() const {
    auto& r = skin().rows;
    return {r.x, top(Panel::Playlist) + r.y, r.w, set.list_height + r.h};
}
Box App::clock_area() const {
    auto& d = skin().digits;
    return {d.x - 8 * d.k, d.y - 4, 19 * d.k * (d.places + 3) + 6 * d.k, 22 * d.k + 8};
}
int App::row_height() { return std::max({1, u(skin().row), u(skin().row_size * 1.2f)}); }
int App::room() { return std::max(1, (u(rows_area().h) - 2 * u(skin().rows.pad)) / row_height()); }

Spotted App::spot(float x, float y) const {
    const Skin& s = skin();
    Box b;
    for (int i = 0; i < BUTTONS; i++)
        if (place(ButtonId(i), b) && inside(b, x, y)) return {On::Button, i};
    if (shaded) return {y < BAR_H ? On::Move : On::Nothing, 0};
    if (inside(s.speed, x, y, 1)) return {On::Speed, 0};
    if (inside(s.visual, x, y, 1)) return {On::Visual, 0};
    if (inside(clock_area(), x, y)) return {On::Clock, 0};
    if (inside(s.clip, x, y, 1)) return {On::Clip, 0};
    if (inside(s.mute, x, y, 1)) return {On::Mute, 0};
    int n = 0;
    for (const Slider* k : {&s.gain, &s.volume, &s.seek}) {
        if (x >= k->x - k->half && x < k->x + k->w + k->half && std::abs(y - k->y) < 6.5f) return {On(int(On::Gain) + n), 0};
        n++;
    }
    if (open(Panel::Skins))
        for (int i = 0; i < int(skins().size()); i++)
            if (inside(chip(i), x, y)) return {On::SkinChip, i};
    if (open(Panel::Eq)) {
        float down = y - top(Panel::Eq) - EQ_TOP, reach = (eq_x(1) - eq_x(0)) / 2;
        for (int i = 0; i < SLIDERS; i++)
            if (std::abs(x - eq_x(i)) < reach && down > -18 && down < EQ_TALL + 7) return {down > -7 ? On::Fader : On::Level, i};
    }
    if (open(Panel::Cut) && inside({s.wave.x, top(Panel::Cut) + s.wave.y, s.wave.w, s.wave.h}, x, y)) return {On::Wave, 0};
    if (open(Panel::Playlist)) {
        if (inside(rows_area(), x, y)) return {On::Rows, 0};
        if (y > height - 9) return {On::Grip, 0};
    }
    return {y < BAR_H ? On::Move : On::Nothing, 0};
}

static bool seen(const App& a, HDC dc, const Box& b, float more = 1) {  // is any of it being drawn now?
    RECT r{a.u(b.x - more), a.u(b.y - more), a.u(b.x + b.w + more) + 1, a.u(b.y + b.h + more) + 1};
    return RectVisible(dc, &r);
}
static bool seen_slider(const App& a, HDC dc, const Slider& s) { return seen(a, dc, {s.x - s.half, s.y - 7, s.w + 2 * s.half, 14}, 6); }

// ---- marking what has to be drawn again

void App::dirty(Box b, float more) {
    RECT r{u(b.x - more), u(b.y - more), u(b.x + b.w + more) + 1, u(b.y + b.h + more) + 1};
    InvalidateRect(window, &r, FALSE);
}
void App::dirty(ButtonId id) {
    Box b;
    if (place(id, b)) dirty(b, 8);
}
void App::dirty_slider(const Slider& s) { dirty({s.x - s.half, s.y - 7, s.w + 2 * s.half, 14}, 6); }
void App::dirty_live() { dirty({0, 0, float(W), shaded ? float(BAR_H) : skin().height}); }

Box App::title_area() const {
    const Skin& s = skin();
    float x0 = std::min({s.title.x, s.info.x, s.message[0].x}), y0 = std::min({s.title.y, s.info.y, s.message[0].y}) - 11;
    float x1 = std::max({s.title.x + s.title.w, s.info.x + s.info.w, s.message[1].x + s.message[1].w});
    float y1 = std::max({s.title.y, s.info.y, s.message[1].y}) + 11;
    return {x0, y0, x1 - x0, y1 - y0};
}

void App::tick() {
    if (IsIconic(window)) return;
    const Skin& s = skin();
    int second = int(clock_seconds());
    if (recorder && live()) {
        int peak = recorder->take_peak();
        if (peak >= 32767) clipped = true;
        level = std::max({1 + std::log10(peak / 32768.f + 1e-9f) / 3, level - 0.04f, 0.f});
        ULONGLONG now = GetTickCount64();
        if (level >= level_peak) level_peak = level, peak_time = now;
        else if (now - peak_time > 1200) level_peak = std::max(level, level_peak - 0.03f);
        if (!shaded) dirty(s.meter), dirty(s.clip, 3);
    }
    if (second != drawn_second) {
        drawn_second = second;
        if (shaded) return dirty({70, 0, 110, float(BAR_H)});
        dirty(clock_area());
        if (playing) dirty_slider(s.seek);
        if (playing && player->paused()) dirty(title_area());
    }
    if (shaded) return;
    if (set.visual != L"off") {
        float samples[FFT_SIZE];
        int got = live() ? recorder ? recorder->samples(samples, FFT_SIZE) : player->samples(samples, FFT_SIZE) : 0;
        if (got < FFT_SIZE) std::fill(samples, samples + FFT_SIZE, 0.f);
        if (set.visual == L"spectrum") {
            spectrum(samples, s.bars.count, heights);
            for (int i = 0; i < s.bars.count; i++) peaks[i] = std::max({heights[i], peaks[i] - 0.035f, 0.f});
        } else {
            for (int i = 0; i < 64; i++) heights[i] = std::clamp(samples[i * FFT_SIZE / 64], -1.f, 1.f);
        }
        show_visual();
    }
    if (scrolling) {
        int now = int(GetTickCount64() / 200);
        if (now != shift) shift = now, dirty({s.title.x, s.title.y - 10, s.title.w, 20});
    }
    if (open(Panel::Cut) && wave) {
        float x = playhead_x();
        if (playing && live() && from < 0 && to < 0 && !wave_grab && position() > left + shown()) return look(position(), shown());
        if (u(x) != u(drawn_playhead))
            for (float at : {x, drawn_playhead})
                if (at > 0) dirty({at - 1, top(Panel::Cut) + s.wave.y, 2, 81});
    }
}

// ---- drawing

// The main panel changes every second while playing, so its finished background is kept (about 1 MB).
void App::main_back(HDC dc, const RECT& r) {
    if (!base) {
        base = CreateCompatibleDC(dc);
        HBITMAP picture = CreateCompatibleBitmap(dc, u(W), u(skin().height) + 1);
        base_old = SelectObject(base, picture);
        art.panel(base, Panel::Main, 0, skin().height);
    }
    int bottom = std::min(int(r.bottom), u(skin().height));
    BitBlt(dc, r.left, r.top, r.right - r.left, bottom - r.top, base, r.left, r.top, SRCCOPY);
}
void App::drop_base() {
    if (!base) return;
    DeleteObject(SelectObject(base, base_old));
    DeleteDC(base);
    base = nullptr;
}

// The spectrum moves all the time, so it goes straight to the window without a WM_PAINT for the whole panel.
void App::show_visual() {
    const Skin& s = skin();
    unsigned look = 2166136261u;  // what it would look like, to skip frames that show nothing new
    bool bars = set.visual == L"spectrum";
    float steps = bars ? 40.f : s.bars.h * scale / 2;
    for (int i = 0; i < (bars ? s.bars.count : 64); i++) {
        look = (look ^ unsigned(int(heights[i] * steps) + 1000)) * 16777619u;
        if (bars) look = (look ^ unsigned(peaks[i] * s.bars.h * scale)) * 16777619u;
    }
    if (look == drawn_look || !back) return;
    drawn_look = look;
    RECT r{u(s.bars.x), u(s.bars.y), u(s.bars.x + s.bars.w) + 1, u(s.bars.y + s.bars.h) + 1};
    HRGN region = CreateRectRgnIndirect(&r);
    SelectClipRgn(back, region);
    DeleteObject(region);
    main_back(back, r);
    draw_visual(back);
    SelectClipRgn(back, nullptr);
    HDC dc = GetDC(window);
    BitBlt(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, back, r.left, r.top, SRCCOPY);
    ReleaseDC(window, dc);
}

int App::lit(ButtonId id) const {
    switch (id) {
        case B_RECORD: return recorder != nullptr;
        case B_SHUFFLE: return set.shuffle;
        case B_REPEAT: return set.repeat != L"off";
        case B_PLAYLIST: return set.playlist;
        case B_CUT: return set.cut;
        case B_BOOST: return set.boost;
        case B_SKINS: return set.skins;
        case B_EQ: return set.eq_open;
        case B_EQ_ON: return set.eq;
        case B_PLAY: return !skin().flat && playing && live() ? 1 : -1;
        case B_PAUSE: return !skin().flat && (recorder || playing) && !live() ? 1 : -1;
        case B_SAVE_CLIP: return !skin().flat && (from >= 0 || to >= 0) ? 1 : -1;
        default: return -1;
    }
}

void App::draw_button(HDC dc, ButtonId id) {
    Box b;
    if (!place(id, b)) return;
    RECT r{u(b.x - 9), u(b.y - 9), u(b.x + b.w + 9), u(b.y + b.h + 9)};
    if (!RectVisible(dc, &r)) return;
    const Skin& s = skin();
    bool down = pressed && held.on == On::Button && held.i == id;
    int light = lit(id);
    Glyph glyph = id >= B_PREV && id <= B_NEXT ? Glyph(int(Glyph::Prev) + id - B_PREV) : Glyph::None;
    if (id == B_RECORD && s.orbs) glyph = Glyph::Record;
    art.button(dc, b, id == B_RECORD, glyph, light, down);
    Str label = s.buttons[id].label;
    if (id == B_SORT) label = list.folder.empty() ? L"IN ORDER" : set.sort == L"date" ? L"BY DATE" : set.sort == L"title" ? L"BY TITLE" : set.sort == L"album" ? L"BY ALBUM" : set.sort == L"path" ? L"BY PATH" : L"BY NAME";
    else if (id == B_EQ_PRESET) {
        CharUpperW((label = preset()).data());
        label = art.fit(label, b.h < 19 && !s.flat ? 8 : s.label, b.w - 6);
    }
    else if (id == B_REPEAT && set.repeat == L"one") label += L" 1";
    if (label.empty()) return;
    float lamp = s.flat && light >= 0 && b.h > 16 ? 3 : 0;
    art.text(dc, b.x + b.w / 2 + down, b.y + b.h / 2 + down + lamp, label, light == 0 && id != B_RECORD ? s.unlit : WHITE,
             b.h < 19 && !s.flat ? 8 : s.label, Align::Center);
}

void App::draw_title(HDC dc) {
    const Skin& s = skin();
    scrolling = false;
    Str note = message;
    if (note.empty() && recorder && mic_muted())
        note = recorder->paused() ? L"PAUSED. Mic is muted: click MUTE" : L"Microphone is muted: click MUTE";
    if (!note.empty()) {  // up to two short lines, in smaller letters if that is what it takes to show all of it
        float size = 10;
        size_t cut;
        for (;; size--) {
            cut = note.size();
            while (cut != Str::npos && cut && art.measure(note.substr(0, cut), size) > u(s.message[0].w)) cut = note.rfind(L' ', cut - 1);
            if (cut == Str::npos || !cut) cut = note.size();
            bool all = art.measure(note.substr(0, cut), size) <= u(s.message[0].w)
                && (cut >= note.size() || art.measure(note.substr(cut + 1), size) <= u(s.message[1].w));
            if (all || size <= 8) break;
        }
        art.text(dc, s.message[0].x, s.message[0].y, art.fit(note.substr(0, cut), size, s.message[0].w), s.amber, size);
        if (cut < note.size())
            art.text(dc, s.message[1].x, s.message[1].y, art.fit(note.substr(cut + 1), size, s.message[1].w), s.amber, size);
        return;
    }
    Str title = L"Press R to record", info = std::to_wstring(list.tracks.size()) + L" files";
    if (recorder) {
        Str path = recorder->path();
        title = path.empty() ? L"Starting the microphone" : path.substr(path.find_last_of(L'\\') + 1);
        info = recorder->paused() ? L"PAUSED" : path.empty() ? L"WAIT" : L"RECORDING";
        if (s.info.w > 150) info = L"44.1 kHz mono   " + info;  // elsewhere there is no room
    } else if (current >= 0) {
        const Track& t = list.at(current);
        title = t.label();
        Str kind = t.audio().empty() ? Str(L"cue") : t.audio().substr(t.audio().rfind(L'.') + 1);
        CharUpperW(kind.data());
        info = kind + L"   " + clock_text(t.seconds);
        if ((from >= 0 || to >= 0) && !set.cut) info = exact(std::max(0.0, from)) + L" to " + exact(to);
        if (stop_after) info += L"   then stop";
        if (!playing && resume == current && resume_at > 0) info += L"   from " + clock_text(resume_at);
        if (playing && player->paused()) info += L"   at " + exact(player->seconds());
    }
    if (art.measure(title, s.title.size, Face::Title) > u(s.title.w)) {
        scrolling = live();
        Str twice = title + L"  ***  ";
        size_t skip = scrolling ? shift % twice.size() : 0;
        twice += twice;
        title = art.fit(twice.substr(skip), s.title.size, s.title.w, Face::Title, L"");
    }
    art.text(dc, s.title.x, s.title.y, title, s.title_color, s.title.size, Align::Left, Face::Title);
    art.text(dc, s.info.x, s.info.y, art.fit(info, s.label, s.info.w), s.info_color, s.label);
}

void App::draw_visual(HDC dc) {
    auto& b = skin().bars;
    RECT r{u(b.x), u(b.y), u(b.x + b.w) + 1, u(b.y + b.h) + 1};
    if (!live() || set.visual == L"off" || !RectVisible(dc, &r)) return;
    if (set.visual == L"scope") {
        POINT points[64];
        for (int i = 0; i < 64; i++) points[i] = {u(b.x + i * b.w / 64), u(b.y + b.h / 2 - heights[i] * b.h / 2)};
        HPEN pen = CreatePen(PS_SOLID, std::max(1, u(1)), GREEN);
        HGDIOBJ was = SelectObject(dc, pen);
        Polyline(dc, points, 64);
        SelectObject(dc, was);
        DeleteObject(pen);
        return;
    }
    float step = b.w / b.count, wide = step * (1 - b.gap);
    for (int i = 0; i < b.count; i++) {
        float x = b.x + i * step, h = std::round(heights[i] * 40) / 40 * b.h;
        if (h > 0) art.bar(dc, x, b.y + b.h - h, wide, h, b.h);
        art.rect(dc, {x, b.y + b.h - 1 - peaks[i] * (b.h - 1), wide, 1}, RGB(0xc9, 0xd6, 0xcc));
    }
}

void App::draw_meter(HDC dc) {
    const Skin& s = skin();
    if (recorder && level_peak > 0) {
        art.level(dc, level);
        art.rect(dc, {s.meter.x + level_peak * (s.meter.w - 1) - 1, s.meter.y, 2, s.meter.h}, WHITE);
    }
    auto light = [&](const Box& b, bool on, const Str& label, Color off, Color color, float flat_size) {
        if (s.plain) return art.text(dc, b.x + b.w, b.y + b.h / 2, label, on ? RED : color, 7.5f, Align::Right);
        art.light(dc, b, on, off);
        art.text(dc, b.x + b.w / 2, b.y + b.h / 2, label, on ? WHITE : color, s.flat ? flat_size : 7.5f, Align::Center);
    };
    light(s.clip, clipped, L"CLIP", RGB(0x3a, 0x12, 0x14), s.unlit_clip, 8);
    int gain = mic->level();
    light(s.mute, mic_muted(), mic_muted() ? L"MUTE" : gain < 0 ? L"--" : std::to_wstring(gain) + L"%", RGB(0x2c, 0x2f, 0x38), WHITE, 9);
}

void App::draw_seek(HDC dc) {
    const Skin& s = skin();
    double all = playing ? list.at(current).seconds : 0;
    if (all <= 0) return;
    auto x = [&](double t) { return float(s.seek.x + std::clamp(t / all, 0.0, 1.0) * s.seek.w); };
    if (from >= 0 || to >= 0) {
        float a = x(std::max(0.0, from)), b = x(end());
        art.rect(dc, {a, s.seek.y - s.marks.x, b - a + 2, s.marks.x - s.marks.y}, GREEN);
    }
    for (double t : marks->of(list.at(current).path)) art.rect(dc, {x(t) - 0.8f, s.seek.y - 5, 1.6f, 10}, BLUE);
    float value = float(std::clamp((drag_seconds >= 0 ? drag_seconds : player->seconds()) / all, 0.0, 1.0));
    art.fill(dc, s.seek, value, s.amber);
    art.knob(dc, s.seek, value, s.amber, true);
}

void App::draw_main(HDC dc) {
    const Skin& s = skin();
    double seconds = clock_seconds();
    drawn_second = int(seconds);
    int left_over = set.remaining && playing ? int(list.at(current).seconds) - drawn_second : -1, value = left_over >= 0 ? left_over : drawn_second;
    wchar_t clock[24];
    swprintf(clock, 24, L"%02d:%02d", value / 60, value % 60);
    if (seen(*this, dc, {0, 0, float(W), float(BAR_H)})) art.text(dc, s.name_at.x, s.name_at.y, L"WASABI", s.brand, 10, s.name_align);
    if (shaded) return art.text(dc, 80, 11 - s.flat, (recorder ? recorder->paused() ? L"PAUSED  " : mic_muted() ? L"MUTED  " : L"REC  " : left_over >= 0 ? L"-" : L"") + Str(clock), s.strip, 11);
    for (auto& l : s.labels) if (seen(*this, dc, {l.x, l.y - 6, 32, 12})) art.text(dc, l.x, l.y, l.text, s.text, s.label);
    Str digits = clock;
    while (int(digits.size()) < s.digits.places + 3) digits = L" " + digits;
    float x = s.digits.x, k = s.digits.k * (int(digits.size()) > s.digits.places + 3 ? 0.8f : 1);
    if (digits.size() > 6) digits = digits.substr(digits.size() - 6);
    if (left_over >= 0 && seen(*this, dc, clock_area())) {
        float first = x + 18 * k * float(digits.find_first_not_of(L' '));
        art.rect(dc, {first - 7 * k, s.digits.y + 10 * k, 5 * k, std::max(1.2f, 1.6f * k)}, GREEN);
    }
    for (wchar_t c : digits) {
        if (seen(*this, dc, {x - 4, s.digits.y - 4, 20 * k + 4, 22 * k + 8})) art.digit(dc, c == L':' ? x - 2 * k : x, s.digits.y, k, c);
        x += (c == L':' ? 6 : 18) * k;
    }
    Glyph state = recorder && !recorder->path().empty() && !recorder->paused() ? Glyph::Record
                  : !recorder && !playing ? Glyph::Stop : live() ? Glyph::Play : Glyph::Pause;
    if (seen(*this, dc, {s.glyph.x - 8, s.glyph.y - 8, 12 * s.glyph.k + 16, 10 * s.glyph.k + 16})) art.glyph(dc, s.glyph.x, s.glyph.y, s.glyph.k, state);
    if (seen(*this, dc, title_area())) draw_title(dc);
    draw_visual(dc);
    if (seen(*this, dc, s.meter) || seen(*this, dc, s.clip, 3) || seen(*this, dc, s.mute, 3)) draw_meter(dc);
    if (seen_slider(*this, dc, s.volume)) {
        art.fill(dc, s.volume, set.volume / 100.f, GREEN);
        art.knob(dc, s.volume, set.volume / 100.f, GREEN, false);
    }
    if (mic->level() >= 0 && seen_slider(*this, dc, s.gain)) {
        art.fill(dc, s.gain, mic->level() / 100.f, s.amber);
        art.knob(dc, s.gain, mic->level() / 100.f, s.amber, false);
    }
    if (s.volume_text.x >= 0 && seen(*this, dc, {s.volume_text.x - 32, s.volume_text.y - 6, 34, 12})) art.text(dc, s.volume_text.x, s.volume_text.y, std::to_wstring(set.volume) + L"%", WHITE, 7.5f, Align::Right);
    bool changed = set.speed != 1;
    wchar_t speed[16];
    swprintf(speed, 16, L"%gx", set.speed);
    Color color = changed ? s.amber : s.flat ? WHITE : s.unlit;
    const Box& b = s.speed;
    if (!seen(*this, dc, b, 4)) {
    } else if (s.plain) art.text(dc, b.x + b.w, b.y + b.h / 2, speed, color, 9, Align::Right);
    else {
        if (s.flat) art.light(dc, b, false, RGB(0x2c, 0x2f, 0x38));
        else art.button(dc, b, false, Glyph::None, changed, false);
        art.text(dc, b.x + b.w / 2, b.y + b.h / 2, speed, changed && !s.flat ? WHITE : color, s.flat ? 8 : 7.5f, Align::Center);
    }
    if (seen_slider(*this, dc, s.seek)) draw_seek(dc);
}

void App::draw_eq(HDC dc) {
    const Skin& s = skin();
    float y = top(Panel::Eq);
    art.text(dc, s.head.x, y + s.head.y, L"EQUALIZER", s.amber, s.label);
    for (int i = 0; i < SLIDERS; i++) {
        float x = eq_x(i);
        RECT r{u(x - 16), u(y + 24), u(x + 16), u(y + EQ_H)};
        if (!RectVisible(dc, &r)) continue;
        int value = fader(i), most = i > BANDS ? 100 : EQ_MOST;
        wchar_t text[16];
        if (i > BANDS && value) swprintf(text, 16, L"%c%d", value < 0 ? L'L' : L'R', std::abs(value));
        else swprintf(text, 16, value ? L"%+d" : L"%d", value);
        art.text(dc, x, y + 32, text, s.text, 8, Align::Center);
        art.text(dc, x, y + EQ_H - 11, HERTZ[i], s.text, s.label, Align::Center);
        art.fader(dc, x, y + EQ_TOP, float(value) / most, set.eq || i > BANDS ? GREEN : RGB(0x7c, 0x82, 0x94));
    }
}

void App::draw_rows(HDC dc) {
    const Skin& s = skin();
    float y = top(Panel::Playlist);
    art.text(dc, s.head.x, y + s.head.y - 1, L"PLAYLIST", s.amber, s.label);
    double all = 0;
    bool part = false;  // some lengths are not known yet
    for (TrackId id : list.tracks) list.at(id).seconds >= 0 ? all += list.at(id).seconds : part |= list.at(id).seconds == UNKNOWN;
    Str total_text = std::to_wstring(list.tracks.size()) + L" / " + long_time(all) + (part ? L"+" : L"");
    int room_for = art.measure(total_text, s.label);
    art.text(dc, W - s.head.x, y + s.head.y - 1, total_text, s.flat ? s.amber : s.text, s.label, Align::Right);
    Str where = !list.file.empty() ? list.file + (set.own_list ? L" (changed)" : L"") : !list.folder.empty() ? list.folder : L"Your own list";
    while (where.size() > 4 && art.measure(where, s.label) > u(W - 2 * s.head.x - 66) - room_for) where = L"…" + where.substr(where[0] == L'…' ? 4 : 3);
    art.text(dc, s.head.x + 56, y + s.head.y - 1, where, s.flat ? s.amber : s.text, s.label);
    art.text(dc, s.find_label.x, height + s.find_label.y, L"FIND", s.text, s.label);

    Box area = rows_area();
    RECT r{u(area.x), u(area.y), u(area.x + area.w), u(area.y + area.h)};
    if (!RectVisible(dc, &r)) return;
    int saved = SaveDC(dc);
    IntersectClipRect(dc, r.left, r.top, r.right, r.bottom);
    float pad = s.rows.pad, size = s.row_size;
    int tall = row_height(), first = r.top + u(pad);  // whole pixels, so that all rows are spaced alike
    float numbers = area.x + pad + art.measure(L"000. ", size, Face::Row) / scale, right = area.x + area.w - pad - 2;
    float gap = art.measure(L" ", size, Face::Row) / scale;
    for (int i = top_row; i < std::min(int(view.size()), top_row + room() + s.flat); i++) {
        TrackId id = view[i];
        const Track& t = list.at(id);
        float line = (first + (i - top_row) * tall) / scale, middle = (first + (i - top_row) * tall + tall / 2) / scale;
        bool lit = i == chosen || is_picked(id);
        if (lit) art.chosen(dc, {area.x + pad / 2, line, area.w - pad, tall / scale});
        Color color = id == current ? WHITE : lit ? RGB(0xb6, 0xff, 0xca) : s.flat ? GREEN : RGB(0x7d, 0xf2, 0xa0);
        int number = view.size() == list.tracks.size() ? i + 1 : int(std::find(list.tracks.begin(), list.tracks.end(), id) - list.tracks.begin()) + 1;
        Str length = clock_text(t.seconds);
        auto queued = std::find(list.queue.begin(), list.queue.end(), id);
        if (queued != list.queue.end()) length = L"[" + std::to_wstring(queued - list.queue.begin() + 1) + L"]  " + length;
        float room_for_name = right - numbers - art.measure(length + L"  ", size, Face::Row) / scale;
        art.text(dc, numbers - gap, middle, std::to_wstring(number) + L".", color, size, Align::Right, Face::Row);
        art.text(dc, numbers, middle, art.fit(t.label(), size, room_for_name, Face::Row), color, size, Align::Left, Face::Row);
        art.text(dc, right, middle, length, color, size, Align::Right, Face::Row);
    }
    if (drop_row >= 0) art.rect(dc, {area.x + pad / 2, (first + (drop_row - top_row) * tall) / scale - 1, area.w - pad, 2}, s.amber);
    RestoreDC(dc, saved);
}

void App::paint(HDC dc, const RECT& r) {
    const Skin& s = skin();
    auto touches = [&](Panel p, float tall) { return open(p) && r.bottom > u(top(p)) && r.top < u(top(p) + tall); };
    auto back_of = [&](Panel p, float tall) {
        bool any = touches(p, tall);
        if (any && p == Panel::Main && !shaded) main_back(dc, r);
        else if (any) art.panel(dc, shaded ? Panel::Shade : p, top(p), tall);
        return any;
    };
    if (back_of(Panel::Main, shaded ? BAR_H : s.height)) draw_main(dc);
    if (back_of(Panel::Skins, STRIP_H)) {
        art.text(dc, s.head.x, top(Panel::Skins) + s.head.y, L"SKINS", s.amber, s.label);
        for (int i = 0; i < int(skins().size()); i++) {
            Box b = chip(i);
            bool on = skins()[i].name == set.skin;
            art.chip(dc, b, skins()[i]);
            if (on) {
                RECT r{u(b.x - 1.5f), u(b.y - 1.5f), u(b.x + b.w + 1.5f), u(b.y + b.h + 1.5f)};
                HBRUSH green = CreateSolidBrush(GREEN);
                for (int n = 0; n < std::max(1, u(1)); n++, InflateRect(&r, -1, -1)) FrameRect(dc, &r, green);
                DeleteObject(green);
            }
            art.text(dc, b.x + b.w / 2, b.y + b.h + 8, skins()[i].name, on ? WHITE : s.text, 8, Align::Center);
        }
    }
    if (back_of(Panel::Eq, EQ_H)) draw_eq(dc);
    if (back_of(Panel::Cut, s.cut_height)) draw_cut(dc);
    if (back_of(Panel::Playlist, float(set.list_height))) draw_rows(dc);
    for (int i = 0; i < BUTTONS; i++) draw_button(dc, ButtonId(i));
}
