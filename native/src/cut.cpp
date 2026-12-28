// The CUT panel: wheel to zoom, a draggable bar at each end of the clip, click to move the playhead.
#include <algorithm>
#include <cstdio>
#include "app.h"

static constexpr float TALL = 80, RULER = 92;  // wave and ruler bottom
static constexpr double SMALLEST = 0.02, DETAIL = 8;  // shortest view; exact samples below this many seconds

double App::total() const {
    if (cut_track < 0) return 0;
    double known = const_cast<App*>(this)->list.at(cut_track).seconds;
    return known > 0 ? known : wave ? wave->seconds() : 0;
}
double App::shown() const { return std::min(span > 0 ? span : total(), total()); }

static float wave_width(const Skin& s) { return s.wave.w - 2 * s.wave.pad; }
float App::wave_x(double seconds) const {  // window coordinates
    auto& w = skin().wave;
    return float(w.x + w.pad + (seconds - left) / std::max(shown(), 1e-9) * wave_width(skin()));
}
double App::wave_at(float x) const {
    auto& w = skin().wave;
    return std::clamp(left + (x - w.x - w.pad) / wave_width(skin()) * shown(), 0.0, total());
}

void App::cut_show(TrackId id) {  // marks belong to one track
    if (id == cut_track) return;
    cut_track = id;
    from = to = NONE;
    left = span = focus = cursor = 0;
    cut_load();
}

// The panel follows the selection, except while something is playing or recording.
void App::cut_follow() {
    if (set.cut && !playing && !recorder) {
        cut_show(selected());
        dirty_all();
    }
}

void App::cut_load() {
    cut_unload();
    cut_file.clear();
    cut_piece = {};
    if (cut_track >= 0) {
        const Track& t = list.at(cut_track);
        cut_file = t.audio();
        cut_piece = piece_of(t);
        if (set.cut && !cut_file.empty()) wave = std::make_unique<Wave>(window, cut_file, cut_piece);  // else the scan calls again
    }
    if (open(Panel::Cut)) dirty({0, top(Panel::Cut), float(W), skin().cut_height});
}
void App::cut_unload() { wave.reset(); }
// A cue track can get other times, from a changed sheet: marks set on the old sound must not cut the new
bool App::cut_check() {
    if (cut_track < 0 || !list.at(cut_track).piece()) return false;
    const Track& t = list.at(cut_track);
    Piece now = piece_of(t);
    if (cut_file == t.audio() && cut_piece.first == now.first && cut_piece.last == now.last) return false;
    bool was_read = !cut_file.empty();
    if (was_read) {
        left = span = focus = cursor = 0;
        set_marks(NONE, NONE);
    }
    cut_load();
    return was_read;
}

void App::cut_go(double seconds) {
    // No limit while the length is not known: the scan has not read it, and the waveform has none yet, or only what it
    // has read so far. seek() and the player cope with a place beyond the end
    const double all = total();
    const bool unknown = all <= 0 || (list.at(cut_track).seconds <= 0 && wave->busy());
    cursor = unknown ? std::max(0.0, seconds) : std::clamp(seconds, 0.0, all);
    if (!playing) resume = -1;
    seek(cursor);
    dirty_all();
}

void App::look(double at, double wide) {
    span = std::max(SMALLEST, std::min(wide, total()));
    left = std::max(0.0, std::min(at, total() - span));
    if (open(Panel::Cut)) dirty({0, top(Panel::Cut), float(W), skin().cut_height});
}
void App::zoom(double factor, double around) {
    if (total() <= 0) return;
    double was = shown();
    if (around < 0) around = focus;
    if (around < left || around > left + was) left = around - was / 2;
    double now = std::max(SMALLEST, std::min(total(), was * factor));
    look(around - (around - left) * now / was, now);
}
void App::zoom_clip() {
    double start = std::max(0.0, from), length = end() - start;
    look(start - length * 0.05, length * 1.1);
}

float App::playhead_x() const {
    if (!wave || total() <= 0) return -99;
    float x = wave_x(position());
    auto& w = skin().wave;
    return x < w.x + w.pad || x > w.x + w.w - w.pad ? -99 : x;
}

static void line(HDC dc, int x, int y0, int y1, int thick, Color color) {
    RECT r{x, y0, x + thick, y1};
    SetDCBrushColor(dc, color);
    FillRect(dc, &r, HBRUSH(GetStockObject(DC_BRUSH)));
}

void App::draw_cut(HDC dc) {
    const Skin& s = skin();
    float base = top(Panel::Cut), y0 = base + s.wave.y;
    double start = std::max(0.0, from), finish = end();
    Color color = s.flat ? s.amber : s.text;
    art.text(dc, s.head.x, base + s.head.y - 1, L"CUT", s.amber, s.label);
    art.text(dc, s.head.x + 24, base + s.head.y - 1, exact(start) + L" to " + exact(finish), color, s.label);
    art.text(dc, W - s.head.x, base + s.head.y - 1, L"LENGTH " + exact(std::max(0.0, finish - start)), color, s.label, Align::Right);
    Box area{s.wave.x, y0, s.wave.w, s.wave.h};
    RECT clip{u(area.x), u(area.y), u(area.x + area.w), u(area.y + area.h)};
    if (!RectVisible(dc, &clip)) return;
    if (total() <= 0 || !wave || wave->failed()) {
        bool reading = wave && !wave->failed();
        return art.text(dc, W / 2.f, y0 + TALL / 2, reading ? L"Reading the file" : L"Select or play a file to cut it",
                        RGB(0x5f, 0x8a, 0x6b), 11, Align::Center);
    }
    int saved = SaveDC(dc);
    IntersectClipRect(dc, clip.left, clip.top, clip.right, clip.bottom);
    float pad = s.wave.pad, inner = s.wave.x + pad, width = wave_width(s), rim = pad / 3;
    float a = std::clamp(wave_x(start), inner - 9, inner + width + 9), b = std::clamp(wave_x(finish), inner - 9, inner + width + 9);
    float a_in = std::clamp(a, inner, inner + width), b_in = std::clamp(b, inner, inner + width);
    if (b_in > a_in) art.marked(dc, {a_in, y0 + rim, b_in - a_in, TALL - rim});

    if (shown() < DETAIL && !wave->has_detail(left, left + shown())) wave->ask(left - shown() / 2, left + shown() * 1.5);
    int x0 = u(inner), count = std::max(1, u(inner + width) - x0), middle = u(y0 + TALL / 2);
    low.resize(count);
    high.resize(count);
    wave->columns(left, shown(), count, low.data(), high.data());
    RECT box;
    GetClipBox(dc, &box);
    int first = std::max(0, int(box.left) - x0), last = std::min(count, int(box.right) - x0);
    float reach = (TALL / 2 - 4) * scale / std::max(1, wave->loudest());  // drawn to fit, so quiet files show too
    int in_from = u(a_in) - x0, in_to = u(b_in) - x0;
    for (int layer = 0; layer < (s.flat ? 1 : 2); layer++) {  // light edges around a dark middle
        float size = layer ? 0.6f : 1.f;
        for (int i = first; i < last; i++) {
            bool in = i >= in_from && i < in_to;
            Color c = s.flat ? GREEN : layer ? (in ? RGB(0x25, 0xb4, 0x57) : RGB(0x1c, 0x4a, 0x2c))
                                             : (in ? RGB(0x8d, 0xff, 0xb0) : RGB(0x3c, 0x6b, 0x4a));
            line(dc, x0 + i, middle - int(high[i] * reach * size), middle - int(low[i] * reach * size) + 1, 1, c);
        }
    }
    static const double steps[] = {.001, .002, .005, .01, .02, .05, .1, .2, .5, 1, 2, 5, 10, 15, 20, 30, 50, 60, 100, 120, 200,
                                   300, 500, 600, 1000, 1200, 2000, 3600, 5000, 7200, 14400, 36000};
    double step = 36000;
    for (double n : steps)
        if (n / shown() * width >= 62) { step = n; break; }
    int decimals = step >= 1 ? 0 : std::max(1, int(std::ceil(-std::log10(step) - 1e-9)));
    for (long long i = (long long)std::ceil(left / step); i * step <= left + shown(); i++) {
        double at = i * step;
        int minutes = int(at + 1e-9) / 60;
        wchar_t text[40];
        swprintf(text, 40, L"%d:%0*.*f", minutes, decimals ? decimals + 3 : 2, decimals, at - minutes * 60);
        float x = wave_x(at);
        line(dc, u(x), u(y0 + TALL), u(y0 + TALL + 3), 1, RGB(0x8f, 0xa3, 0x96));
        art.text(dc, x + 2, y0 + TALL + 6, text, RGB(0xb9, 0xc4, 0xbd), 8);
    }
    float l = float(left / total()) * width, r = std::max(l + 10, float((left + shown()) / total()) * width);
    art.rect(dc, {inner, y0 + RULER + 2, width, 7}, RGB(0x17, 0x18, 0x1e));
    art.rect(dc, {inner + l, y0 + RULER + 2, std::min(r, width) - l, 7}, RGB(0x7c, 0x82, 0x94));
    for (double t : marks->of(list.at(cut_track).path)) {
        float x = wave_x(t);
        if (x < inner || x > inner + width) continue;
        line(dc, u(x), u(y0 + rim), u(y0 + TALL), std::max(1, u(0.6f)), BLUE);
        for (int i = 0; i < u(6); i++) line(dc, u(x) - i * 4 / 7, u(y0 + TALL) - u(6) + i, u(y0 + TALL) - u(6) + i + 1, i * 8 / 7 + 1, BLUE);
    }
    art.marker(dc, a, y0 + rim, TALL - 1, 1);
    art.marker(dc, b, y0 + rim, TALL - 1, -1);
    drawn_playhead = playhead_x();
    if (drawn_playhead > 0) line(dc, u(drawn_playhead), u(y0 + rim), u(y0 + TALL), std::max(1, u(1)), WHITE);
    RestoreDC(dc, saved);
}

// ---- mouse

void App::wave_press(float x, float y) {
    wave_grab = 0;
    if (!wave || total() <= 0) return;
    if (y - top(Panel::Cut) - skin().wave.y > RULER) {
        wave_grab = 2;
        return wave_motion(x);
    }
    float a = std::abs(x - wave_x(std::max(0.0, from))), b = std::abs(x - wave_x(end()));
    bool second = a == b ? x > wave_x(std::max(0.0, from)) : b < a;  // both bars in one place: the one on this side
    wave_grab = std::min(a, b) <= 9 ? 3 + second : 1;
    wave_origin = x;
    wave_moved = false;
}

void App::wave_motion(float x) {
    if (!wave || !wave_grab || total() <= 0) return;
    double now = wave_at(x), start = std::max(0.0, from), finish = end();
    auto ends = [&](double a, double b) { set_marks(a > 0 ? a : NONE, b < total() ? b : NONE); };
    if (wave_grab == 2) {
        auto& w = skin().wave;
        return look((x - w.x - w.pad) / wave_width(skin()) * total() - shown() / 2, shown());
    }
    if (wave_grab == 3) ends(std::min(now, finish - 0.01), finish);
    else if (wave_grab == 4) ends(start, std::max(now, start + 0.01));
    else if (wave_moved || std::abs(x - wave_origin) > 4) {
        double first = wave_at(wave_origin);
        if (std::abs(now - first) >= 0.01) {
            wave_moved = true;
            ends(std::min(now, first), std::max(now, first));
        }
    }
    focus = now;
}

// After moving a bar, play from it (for the end bar, from just before it) so the cut can be heard.
void App::wave_release(float x) {
    int was = wave_grab;
    wave_grab = 0;
    if (!was || was == 2 || !wave) return;
    double start = std::max(0.0, from);
    if (was == 1 && !wave_moved) return cut_go(focus = wave_at(x));
    cursor = start;
    if (playing && !player->paused()) cut_go(was == 4 ? std::max(start, end() - 1.5) : start);
}
