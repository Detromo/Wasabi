#include "skin.h"
#include <objidl.h>
#include <algorithm>
#include <cmath>
#include <emmintrin.h>
#include <initializer_list>
using std::max, std::min;
#include <gdiplus.h>
namespace gp = Gdiplus::DllExports;  // the plain C functions: smaller than the classes
using Gdiplus::ARGB;

static constexpr Color hex(unsigned v) { return (v >> 16 & 255) | (v & 0xff00) | (v & 255) << 16; }
static constexpr Color LCD = hex(0x060a07), GREEN = hex(0x35e867), AMBER = hex(0xffb83d), RED = hex(0xff3b3b),
                       WHITE = hex(0xffffff), BLACK = 0;

float eq_x(int i) { return 28.f + 28 * i + (i >= 10 ? 16 : 0); }

// ---------------------------------------------------------------- skins

struct Stop { float at; Color color; float alpha = 1; };
struct Aura { float x, y, r; Color color; float alpha; };

struct Look {  // settings that only the drawing needs
    Stop body[4] = {};
    int stops;
    float span, sheen, sheen_alpha;  // how far down the body's colours go; reflection over the top, 0: none
    float radius, screen_radius, gloss, curve, screen_gloss, lcd_glow;
    Color lcd[2], button[4], red[4];
    Aura aura[4];
    Box cards[3], screens[3];  // unused ones have no width
    float lines;               // where the title bar's lines start, 0: none
    const wchar_t *font, *title_font, *row_font;
};
struct Full { Skin s; Look l; };

static void buttons(Skin& s, ButtonId first, std::initializer_list<Button> list) {
    for (auto& b : list) s.buttons[first] = b, first = ButtonId(first + 1);
}

// round buttons in a row: middle and radius of prev, play, pause, stop, next, record
static void orbs(Skin& s, float y, std::initializer_list<Spot> list) {
    int id = B_PREV;
    for (auto [x, r] : list) s.buttons[id++] = {Panel::Main, {x - r, y - r, 2 * r, 2 * r}, L""};
}

static Full glass() {  // what the glass skins have in common
    constexpr Panel M = Panel::Main, E = Panel::Eq, C = Panel::Cut, P = Panel::Playlist;
    Full f{};
    Skin& s = f.s;
    s.cut_height = 150, s.row = 15.5f, s.label = 8.5f, s.row_size = 9.5f;
    s.amber = s.brand = AMBER, s.strip = GREEN, s.unlit = hex(0xaab1c2), s.unlit_clip = hex(0xa06a6c);
    s.text = s.info_color = hex(0xc0c6d4), s.entry = hex(0x08140c);
    s.head = {12, 11}, s.find_label = {233, -19}, s.marks = {8.6f, 6.2f}, s.volume_text = {-1, 0};
    s.name_at = {11, 11}, s.name_align = Align::Left;
    s.wave = {10, 18, 360, 104, 5}, s.rows = {10, 18, 360, -52, 4}, s.find = {258, -27, 111, 16};
    buttons(s, B_EQ, {{M, {262, 4, 24, 13}, L"EQ"}, {M, {289, 4, 30, 13}, L"SKIN"}, {M, {322, 4, 14.5f, 13}, L"–"},
                      {M, {339.5f, 4, 14.5f, 13}, L"▴"}, {M, {357, 4, 14.5f, 13}, L"×"}});
    buttons(s, B_EQ_ON, {{E, {206, 5, 34, 18}, L"ON"}, {E, {244, 5, 40, 18}, L"FLAT"}, {E, {288, 5, 82, 18}, L""},
                         {C, {10, 126, 22, 18}, L"–"}, {C, {34, 126, 22, 18}, L"+"}, {C, {58, 126, 52, 18}, L"FIT CLIP"},
                         {C, {112, 126, 30, 18}, L"ALL"}, {C, {144, 126, 44, 18}, L"CLEAR"}, {C, {190, 126, 46, 18}, L"BOOST"},
                         {C, {238, 126, 56, 18}, L"CUT OUT"}, {C, {296, 126, 74, 18}, L"SAVE CLIP"},
                         {P, {10, -28, 54, 18}, L"BROWSE"}, {P, {67, -28, 58, 18}, L"REFRESH"}, {P, {128, -28, 58, 18}, L""},
                         {P, {189, -28, 34, 18}, L"LIST"}});
    f.l = {.stops = 0, .span = 440, .sheen = 0, .sheen_alpha = 0, .radius = 4, .screen_radius = 5, .gloss = 0.42f, .curve = 1.5f, .screen_gloss = 0.2f, .lcd_glow = 0.12f,
           .lcd = {hex(0x030705), hex(0x0a1a10)},
           .button = {hex(0x7a8297), hex(0x4d5466), hex(0x2d313d), hex(0x454c5f)},
           .red = {hex(0xff8f86), hex(0xd2232a), hex(0x8d0b12), hex(0xd8322f)}, .aura = {}, .cards = {}, .screens = {}, .lines = 0,
           .font = L"Bahnschrift SemiBold", .title_font = L"Bahnschrift SemiBold", .row_font = L"Bahnschrift SemiBold"};
    return f;
}

static Full classic() {
    constexpr Panel M = Panel::Main;
    Full f = glass();
    Skin& s = f.s;
    s.height = 164;
    s.labels[0] = {159, 70, L"MIC"}, s.labels[1] = {159, 86, L"GAIN"}, s.labels[2] = {159, 102, L"VOL"};
    s.glyph = {15, 41, 1}, s.digits = {47, 35, 1, 2}, s.bars = {18, 66, 124, 41, 19, 0.28f}, s.visual = {10, 62, 140, 50};
    s.title = {164, 37, 11, 200}, s.title_color = hex(0x8dffae), s.info = {159, 55, 178};
    s.message[0] = {164, 37, 200}, s.message[1] = {159, 55, 178};
    s.speed = {341, 48.5f, 29, 12}, s.meter = {188, 67, 146, 6}, s.clip = {341, 64, 29, 12}, s.mute = {341, 80, 29, 12};
    s.gain = {193, 86, 136, 7}, s.volume = {193, 102, 170, 7}, s.seek = {17, 122, 346, 7};
    buttons(s, B_PREV, {{M, {10, 134, 31.5f, 22}, L""}, {M, {43.5f, 134, 31.5f, 22}, L""}, {M, {77, 134, 31.5f, 22}, L""},
                        {M, {110.5f, 134, 31.5f, 22}, L""}, {M, {144, 134, 31.5f, 22}, L""}, {M, {181, 134, 43, 22}, L"REC"},
                        {M, {230, 134, 35, 22}, L"SHUF"}, {M, {267.5f, 134, 37, 22}, L"REP"}, {M, {307, 134, 31, 22}, L"CUT"},
                        {M, {340.5f, 134, 29.5f, 22}, L"PL"}});
    f.l.lines = 78;
    f.l.screens[0] = {10, 28, 140, 84}, f.l.screens[1] = {158, 28, 212, 18}, f.l.screens[2] = {186, 65, 150, 10};
    return f;
}

static Full wide() {
    constexpr Panel M = Panel::Main;
    Full f = glass();
    Skin& s = f.s;
    s.height = 182, s.orbs = s.plain = true;
    s.name_at = {190, 11}, s.name_align = Align::Center;
    s.labels[0] = {210, 139, L"MIC"}, s.labels[1] = {210, 151, L"GAIN"}, s.labels[2] = {210, 164, L"VOL"};
    s.glyph = {22, 81.5f, 0.85f}, s.digits = {22, 36, 1.45f, 2}, s.bars = {150, 54, 208, 46, 34, 0.28f};
    s.visual = {146, 52, 216, 54}, s.title = {150, 38, 15, 184}, s.title_color = hex(0xb6ffca);
    s.info = {36, 86, 112}, s.info_color = GREEN, s.speed = {338, 31, 25, 13};
    s.message[0] = {150, 34, 184}, s.message[1] = {150, 48, 212};
    s.meter = {235, 136.8f, 48, 4.4f}, s.clip = {285, 133, 23, 11.5f}, s.mute = {285, 145, 23, 11.5f};
    s.volume_text = {308, 164}, s.gain = {239.5f, 151, 39, 5.5f}, s.volume = {239.5f, 164, 39, 5.5f};
    s.seek = {19.5f, 118, 341, 5.5f};
    orbs(s, 150, {{24, 12.5f}, {58, 17}, {92, 12.5f}, {120, 12.5f}, {148, 12.5f}, {184, 17}});
    buttons(s, B_SHUFFLE, {{M, {312, 132, 28, 17}, L"SHUF"}, {M, {342, 132, 28, 17}, L"REP"}, {M, {312, 152, 28, 17}, L"CUT"},
                           {M, {342, 152, 28, 17}, L"PL"}});
    f.l.screens[0] = {10, 24, 360, 84}, f.l.screens[1] = {234, 135.5f, 50, 7};
    return f;
}

static Full cards() {
    constexpr Panel M = Panel::Main;
    Full f = glass();
    Skin& s = f.s;
    s.height = 186, s.orbs = s.plain = true;
    s.labels[0] = {198, 131, L"MIC"}, s.labels[1] = {198, 142, L"GAIN"}, s.labels[2] = {198, 153, L"VOL"};
    s.glyph = {130, 45.5f, 1.1f}, s.digits = {20, 36, 1.3f, 2}, s.bars = {176, 40, 186, 52, 30, 0.28f};
    s.visual = {170, 32, 198, 66}, s.title = {20, 80, 11.5f, 146}, s.title_color = WHITE, s.info = {20, 92.5f, 146};
    s.message[0] = {20, 79, 146}, s.message[1] = {20, 92, 146}, s.speed = {339, 26, 25, 12};
    s.meter = {226, 128.8f, 108, 4.4f}, s.clip = {338, 125.5f, 26, 11}, s.mute = {338, 136.5f, 26, 11};
    s.volume_text = {364, 153}, s.gain = {230.5f, 142, 99, 5.5f}, s.volume = {230.5f, 153, 99, 5.5f};
    s.seek = {21.5f, 112, 337, 5.5f};
    orbs(s, 142, {{26, 11.5f}, {56, 15.5f}, {86, 11.5f}, {112, 11.5f}, {138, 11.5f}, {166, 11.5f}});
    buttons(s, B_SHUFFLE, {{M, {8, 167.5f, 88, 15}, L"SHUFFLE"}, {M, {100, 167.5f, 88, 15}, L"REPEAT"},
                           {M, {192, 167.5f, 88, 15}, L"CUT"}, {M, {284, 167.5f, 88, 15}, L"PLAYLIST"}});
    f.l.cards[0] = {8, 24, 364, 78}, f.l.cards[1] = {8, 122, 176, 40}, f.l.cards[2] = {190, 122, 182, 40};
    f.l.screens[0] = {225, 127.5f, 110, 7};
    return f;
}

static void body(Look& l, std::initializer_list<Stop> stops) {
    std::copy(stops.begin(), stops.end(), l.body);
    l.stops = int(stops.size());
}
static void tones(Look& l, unsigned a, unsigned b, unsigned c, unsigned d) {
    l.button[0] = hex(a), l.button[1] = hex(b), l.button[2] = hex(c), l.button[3] = hex(d);
}

static Full glass_classic() {
    Full f = classic();
    f.s.name = L"Glass Classic";
    body(f.l, {{0, hex(0x5a6072)}, {0.05f, hex(0x3c404e)}, {0.36f, hex(0x262932)}, {1, hex(0x1b1d25)}});
    f.l.sheen = 60, f.l.sheen_alpha = 0.16f;
    return f;
}

static Full black_glass() {
    Full f = wide();
    Look& l = f.l;
    f.s.name = L"Black Glass";
    body(l, {{0, hex(0x2c2f39)}, {0.04f, hex(0x14151b)}, {0.4f, hex(0x08090c)}, {1, hex(0x101218)}});
    tones(l, 0x5b6172, 0x2b2e39, 0x0f1015, 0x2b2f3b);
    l.sheen = 150, l.sheen_alpha = 0.17f, l.radius = 6, l.screen_radius = 9;
    l.gloss = 0.5f, l.curve = 2.5f, l.screen_gloss = 0.24f, l.lcd_glow = 0.16f;
    return f;
}

static Full frosted_glass() {
    Full f = cards();
    Look& l = f.l;
    f.s.name = L"Frosted Glass", f.s.bars.gap = 0.35f;
    body(l, {{0, hex(0x2b3044)}, {0.5f, hex(0x171a26)}, {1, hex(0x10131c)}});
    tones(l, 0x8b95ad, 0x535c72, 0x363d4e, 0x58627a);
    l.aura[0] = {60, 40, 230, hex(0x1f9d4d), 0.42f}, l.aura[1] = {350, 170, 230, hex(0xc27a18), 0.36f};
    l.aura[2] = {60, 400, 260, hex(0x2c4fa0), 0.42f}, l.aura[3] = {330, 440, 200, hex(0x1f9d4d), 0.28f};
    l.radius = l.screen_radius = 8, l.gloss = 0.4f, l.curve = 2, l.screen_gloss = 0.13f;
    l.lcd[0] = hex(0x05090a), l.lcd[1] = hex(0x0b1713);
    return f;
}

static Full liquid_metal() {
    Full f = classic();
    Skin& s = f.s;
    Look& l = f.l;
    s.name = L"Liquid Metal", s.brushed = true, s.brand = hex(0x2b303d), s.strip = hex(0x0c2a15);
    s.unlit = hex(0x2f3646), s.unlit_clip = hex(0x7a1a20), s.text = s.info_color = hex(0xeef1f7);
    body(l, {{0, hex(0xaab1c2)}, {0.04f, hex(0x7d8598)}, {0.36f, hex(0x535a6b)}, {1, hex(0x3a3f4d)}});
    tones(l, 0xc4cbdb, 0x7d869b, 0x4b5367, 0x7a8398);
    l.sheen = 40, l.sheen_alpha = 0.25f, l.radius = 9, l.screen_radius = 7, l.gloss = 0.6f, l.curve = 2, l.screen_gloss = 0.26f;
    return f;
}

static Full winamp_classic() {  // flat metal with hard edges, no glass
    constexpr Panel M = Panel::Main, C = Panel::Cut, P = Panel::Playlist;
    Full f = classic();
    Skin& s = f.s;
    Look& l = f.l;
    s.name = L"Winamp Classic", s.flat = true, s.amber = s.brand = hex(0xe0a93f), s.unlit = WHITE;
    s.row_size = 12, s.row = 14, s.label = 9, s.text = hex(0xb9bdca), s.head = {10, 10}, s.name_at = {8, 10};
    s.cut_height = 152, s.wave = {10, 20, 360, 102, 0}, s.rows = {10, 20, 360, -56, 0};
    s.find = {258, -30, 114, 19}, s.find_label = {230, -20}, s.entry = LCD, s.marks = {9.5f, 5.5f};
    s.bars.gap = 0.23f, s.glyph = {20, 41, 1}, s.digits = {53, 35, 1, 3};
    s.title = {163, 37, 12.5f, 202}, s.title_color = s.info_color = GREEN, s.speed = {340, 49.5f, 30, 11};
    s.clip = {340, 65, 30, 10}, s.mute = {340, 80, 30, 12};
    s.gain = {193, 86.5f, 136, 7}, s.volume = {193, 102.5f, 170, 7}, s.seek = {24, 122.5f, 332, 14};
    buttons(s, B_EQ, {{M, {264, 3, 24, 14}, L"EQ"}, {M, {291, 3, 32, 14}, L"SKIN"}, {M, {326, 3, 15, 14}, L"–"},
                      {M, {343, 3, 15, 14}, L"▴"}, {M, {360, 3, 15, 14}, L"×"},
                      {M, {10, 134, 32, 22}, L""}, {M, {43, 134, 32, 22}, L""}, {M, {76, 134, 32, 22}, L""},
                      {M, {109, 134, 32, 22}, L""}, {M, {142, 134, 32, 22}, L""}, {M, {180, 134, 44, 22}, L"REC"},
                      {M, {230, 134, 36, 22}, L"SHUF"}, {M, {267, 134, 38, 22}, L"REP"}, {M, {308, 134, 30, 22}, L"CUT"},
                      {M, {340, 134, 30, 22}, L"PL"}});
    buttons(s, B_ZOOM_OUT, {{C, {8, 127, 23, 19}, L"–"}, {C, {33, 127, 23, 19}, L"+"}, {C, {58, 127, 52, 19}, L"FIT CLIP"},
                            {C, {112, 127, 30, 19}, L"ALL"}, {C, {144, 127, 44, 19}, L"CLEAR"}, {C, {190, 127, 48, 19}, L"BOOST"},
                            {C, {240, 127, 56, 19}, L"CUT OUT"}, {C, {298, 127, 74, 19}, L"SAVE CLIP"},
                            {P, {8, -30, 54, 19}, L"BROWSE"}, {P, {64, -30, 58, 19}, L"REFRESH"}, {P, {124, -30, 62, 19}, L""},
                            {P, {188, -30, 34, 19}, L"LIST"}});
    body(l, {{0, hex(0x3c3f48)}, {1, hex(0x2c2f38)}});
    l.span = 164, l.lines = 76, l.font = L"Tahoma", l.title_font = l.row_font = L"Consolas";
    return f;
}

static std::vector<Look> looks;  // in the same order as skins()

const std::vector<Skin>& skins() {
    static const std::vector<Skin> all = [] {
        std::vector<Skin> list;
        for (auto make : {glass_classic, black_glass, frosted_glass, liquid_metal, winamp_classic}) {
            Full f = make();
            list.push_back(f.s);
            looks.push_back(f.l);
        }
        return list;
    }();
    return all;
}

static int number_of(const Skin& s) {  // also finds a copy of a skin
    auto& all = skins();
    for (size_t i = 0; i < all.size(); i++)
        if (all[i].name == s.name) return int(i);
    return 0;
}

// ---------------------------------------------------------------- drawing into a bitmap

struct Fade {  // one colour, or a gradient between two places (units), down or across
    Stop stops[4];
    int count;
    bool across = false;
    float from = 0, to = 0;
    Fade(Color c, float alpha = 1) : stops{{0, c, alpha}}, count(1) {}
    Fade(std::initializer_list<Stop> list, float a = 0, float b = 0, bool sideways = false)
        : count(int(list.size())), across(sideways), from(a), to(b) { std::copy(list.begin(), list.end(), stops); }
    Fade(const Stop* list, int n, float a = 0, float b = 0) : count(n), from(a), to(b) { std::copy(list, list + n, stops); }
};

static ARGB argb(Color c, float alpha) {
    return ARGB(lrintf(alpha * 255)) << 24 | GetRValue(c) << 16 | GetGValue(c) << 8 | GetBValue(c);
}

struct Path {
    Gdiplus::GpPath* path = nullptr;
    float x, y;
    Path() { gp::GdipCreatePath(Gdiplus::FillModeWinding, &path); }
    ~Path() { gp::GdipDeletePath(path); }
    Path(const Path&) = delete;
    Path& move(float a, float b) { gp::GdipStartPathFigure(path); x = a, y = b; return *this; }
    Path& line(float a, float b) { gp::GdipAddPathLine(path, x, y, a, b); x = a, y = b; return *this; }
    Path& curve(float a, float b, float c, float d) {  // quadratic
        gp::GdipAddPathBezier(path, x, y, x + (a - x) * 2 / 3, y + (b - y) * 2 / 3, c + (a - c) * 2 / 3, d + (b - d) * 2 / 3, c, d);
        x = c, y = d;
        return *this;
    }
    Path& close() { gp::GdipClosePathFigure(path); return *this; }
};

struct Bitmap {  // premultiplied pixels, top row first
    HBITMAP handle = nullptr;
    DWORD* bits = nullptr;
    int w = 0, h = 0;
    Bitmap() = default;
    Bitmap(int wide, int high) : w(max(1, wide)), h(max(1, high)) {
        BITMAPINFO info{{sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB, 0, 0, 0, 0, 0}, {}};
        handle = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&bits), nullptr, 0);
        if (!handle) w = h = 0;
    }
    size_t bytes() const { return size_t(w) * h * 4; }
};

static const signed char SHAPES[][17] = {  // up to two polygons per glyph: number of points, then x and y in half units
    {0}, {4, 0, 0, 4, 0, 4, 20, 0, 20, 3, 22, 0, 22, 20, 6, 10}, {3, 4, 0, 22, 10, 4, 20},
    {4, 2, 0, 8, 0, 8, 20, 2, 20, 4, 14, 0}, {4, 3, 1, 21, 1, 21, 19, 3, 19},
    {3, 0, 0, 16, 10, 0, 20, 4, 18, 0, 22, 0, 22, 20}, {0}};
static const signed char PAUSE_RIGHT[] = {4, 14, 0, 20, 0, 20, 20, 14, 20}, NEXT_RIGHT[] = {4, 18, 0, 22, 0, 22, 20, 18, 20};

static const signed char SEGMENTS[7][4] = {{2, 0, 9, 0}, {11, 2, 11, 9}, {11, 13, 11, 20}, {2, 22, 9, 22}, {0, 13, 0, 20},
                                           {0, 2, 0, 9}, {2, 11, 9, 11}};  // LED digit strokes a to g
static const unsigned char DIGITS[10] = {0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f};  // bit 0 is a

// Draws the parts of a skin. Units are 96-dpi pixels; x0, y0 is the bitmap's corner, plus whole pixels ox, oy.
struct Painter {
    const Skin& s;
    const Look& l;
    Bitmap& to;
    float k, x0, y0;
    int ox, oy;
    Gdiplus::GpBitmap* image = nullptr;
    Gdiplus::GpGraphics* g = nullptr;

    Painter(int skin, Bitmap& b, float scale, float x, float y, int px = 0, int py = 0)
        : s(skins()[skin]), l(looks[skin]), to(b), k(scale), x0(x), y0(y), ox(px), oy(py) {}
    ~Painter() {
        if (g) gp::GdipDeleteGraphics(g);
        if (image) gp::GdipDisposeImage(image);
    }
    Painter(const Painter&) = delete;

    Gdiplus::GpGraphics* graphics() {
        if (g) return g;
        gp::GdipCreateBitmapFromScan0(to.w, to.h, to.w * 4, PixelFormat32bppPARGB, reinterpret_cast<BYTE*>(to.bits), &image);
        gp::GdipGetImageGraphicsContext(image, &g);
        gp::GdipSetSmoothingMode(g, Gdiplus::SmoothingModeAntiAlias8x8);
        gp::GdipSetPixelOffsetMode(g, Gdiplus::PixelOffsetModeHalf);
        turn();
        return g;
    }
    void turn() {
        gp::GdipResetWorldTransform(g);
        gp::GdipTranslateWorldTransform(g, -x0 * k - ox, -y0 * k - oy, Gdiplus::MatrixOrderPrepend);
        gp::GdipScaleWorldTransform(g, k, k, Gdiplus::MatrixOrderPrepend);
    }
    void place(float x, float y, int px, int py) {
        x0 = x, y0 = y, ox = px, oy = py;
        if (g) turn();
    }

    Gdiplus::GpBrush* brush(const Fade& f) {
        if (f.count == 1) {
            Gdiplus::GpSolidFill* b = nullptr;
            gp::GdipCreateSolidFill(argb(f.stops[0].color, f.stops[0].alpha), &b);
            return b;
        }
        // GDI+ repeats a gradient after its ends, so make it longer with the end colours
        float a = f.from - 3, length = f.to - f.from + 6, at[6];
        ARGB colors[6];
        for (int i = 0; i < f.count; i++) {
            at[i + 1] = (f.from + f.stops[i].at * (f.to - f.from) - a) / length;
            colors[i + 1] = argb(f.stops[i].color, f.stops[i].alpha);
        }
        int n = f.count + 2;
        at[0] = 0, at[n - 1] = 1, colors[0] = colors[1], colors[n - 1] = colors[n - 2];
        Gdiplus::PointF p{f.across ? a : 0, f.across ? 0 : a}, q{f.across ? a + length : 0, f.across ? 0 : a + length};
        Gdiplus::GpLineGradient* b = nullptr;
        gp::GdipCreateLineBrush(&p, &q, colors[0], colors[n - 1], Gdiplus::WrapModeTileFlipXY, &b);
        gp::GdipSetLinePresetBlend(b, colors, at, n);
        return b;
    }

    void fill(const Path& p, const Fade& f) {
        auto b = brush(f);
        gp::GdipFillPath(graphics(), b, p.path);
        gp::GdipDeleteBrush(b);
    }
    void stroke(const Path& p, const Fade& f, float width) {
        auto b = brush(f);
        Gdiplus::GpPen* pen = nullptr;
        gp::GdipCreatePen2(b, width, Gdiplus::UnitWorld, &pen);
        gp::GdipSetPenLineCap197819(pen, Gdiplus::LineCapRound, Gdiplus::LineCapRound, Gdiplus::DashCapRound);
        gp::GdipSetPenLineJoin(pen, Gdiplus::LineJoinRound);
        gp::GdipDrawPath(graphics(), pen, p.path);
        gp::GdipDeletePen(pen);
        gp::GdipDeleteBrush(b);
    }

    static Fade fitted(Fade f, float x, float y, float w, float h) {  // a gradient without a place covers the shape
        if (f.from == f.to) f.from = f.across ? x : y, f.to = f.across ? x + w : y + h;
        return f;
    }

    // mix a colour over whole pixels; alpha 0..256
    static DWORD mix(DWORD under, Color c, unsigned alpha) {
        unsigned rest = 256 - alpha, rb = GetRValue(c) << 16 | GetBValue(c), ag = 0xff0000 | GetGValue(c);
        rb = ((under & 0xff00ff) * rest + rb * alpha) >> 8, ag = (under >> 8 & 0xff00ff) * rest + ag * alpha;
        return (rb & 0xff00ff) | (ag & 0xff00ff00);
    }

    void rect(float x, float y, float w, float h, const Fade& f, float r = 0) {
        if (w <= 0 || h <= 0) return;
        if (s.flat) {  // hard edges on whole screen pixels
            int a = lrintf((x - x0) * k), b = lrintf((y - y0) * k), c = lrintf((x + w - x0) * k), d = lrintf((y + h - y0) * k);
            if (f.count == 1) {
                int left = max(a - ox, 0), right = min(c - ox, to.w), top = max(b - oy, 0), bottom = min(d - oy, to.h);
                unsigned alpha = lrintf(f.stops[0].alpha * 256);
                for (int row = top; row < bottom; row++)
                    for (DWORD *p = to.bits + row * to.w + left, *end = p + max(0, right - left); p < end; p++)
                        *p = mix(*p, f.stops[0].color, alpha);
                return;
            }
            x = a / k + x0, y = b / k + y0, w = (c - a) / k, h = (d - b) / k;
        }
        if (r <= 0) {
            auto b = brush(fitted(f, x, y, w, h));
            gp::GdipFillRectangle(graphics(), b, x, y, w, h);
            gp::GdipDeleteBrush(b);
            return;
        }
        Path p;
        round(p, x, y, w, h, r);
        fill(p, fitted(f, x, y, w, h));
    }
    static void round(Path& p, float x, float y, float w, float h, float r) {
        float a = 2 * min(r, w / 2), b = 2 * min(r, h / 2);
        gp::GdipAddPathArc(p.path, x, y, a, b, 180, 90);
        gp::GdipAddPathArc(p.path, x + w - a, y, a, b, 270, 90);
        gp::GdipAddPathArc(p.path, x + w - a, y + h - b, a, b, 0, 90);
        gp::GdipAddPathArc(p.path, x, y + h - b, a, b, 90, 90);
        p.close();
    }
    void edge(float x, float y, float w, float h, float r, float width, const Fade& f) {
        Path p;
        round(p, x, y, w, h, r);
        stroke(p, fitted(f, x, y, w, h), width);
    }
    void ellipse(float x, float y, float rx, float ry, const Fade& f) {
        auto b = brush(fitted(f, x - rx, y - ry, 2 * rx, 2 * ry));
        gp::GdipFillEllipse(graphics(), b, x - rx, y - ry, 2 * rx, 2 * ry);
        gp::GdipDeleteBrush(b);
    }
    void circle(float x, float y, float r, const Fade& f) { ellipse(x, y, r, r, f); }

    // light that fades out from a middle, by hand: much faster than GDI+.
    // With a circle around it, it stays inside that and also gets darker outwards.
    void glow(float x, float y, float r, Color c, float alpha, const Box* inside = nullptr) {
        if (s.flat) return;
        if (g) gp::GdipFlush(g, Gdiplus::FlushIntentionSync);
        float cx = (x - x0) * k - ox - 0.5f, cy = (y - y0) * k - oy - 0.5f, wide = r * k;
        float ix = 0, iy = 0, ir = 0;
        if (inside) ix = (inside->x - x0) * k - ox - 0.5f, iy = (inside->y - y0) * k - oy - 0.5f, ir = inside->w * k + 0.5f;
        int top = max(0, int(std::ceil(cy - wide))), bottom = min(to.h - 1, int(std::floor(cy + wide)));
        const __m128i zero = _mm_setzero_si128();
        const __m128 color = _mm_setr_ps(GetBValue(c), GetGValue(c), GetRValue(c), 255);
        for (int row = top; row <= bottom; row++) {
            float dy = row - cy, half = std::sqrt(max(0.f, wide * wide - dy * dy));
            int left = max(0, int(std::ceil(cx - half))), right = min(to.w - 1, int(std::floor(cx + half)));
            DWORD* line = to.bits + row * to.w;
            for (int i = left; i <= right; i++) {
                float dx = i - cx, share = 1 - _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(dx * dx + dy * dy))) / wide, a = alpha * share;
                __m128 light = color;
                if (inside) {
                    a *= std::clamp(ir - std::sqrt((i - ix) * (i - ix) + (row - iy) * (row - iy)), 0.f, 1.f);
                    light = _mm_mul_ps(color, _mm_setr_ps(share, share, share, 1));
                }
                __m128 under = _mm_cvtepi32_ps(_mm_unpacklo_epi16(_mm_unpacklo_epi8(_mm_cvtsi32_si128(int(line[i])), zero), zero));
                __m128i out = _mm_cvtps_epi32(_mm_add_ps(under, _mm_mul_ps(_mm_sub_ps(light, under), _mm_set1_ps(a))));
                out = _mm_packs_epi32(out, zero);
                line[i] = DWORD(_mm_cvtsi128_si32(_mm_packus_epi16(out, zero)));
            }
        }
    }

    void box(float x, float y, float w, float h, Color c, bool sunken = false) {  // the flat skin's bevelled box
        Color light = sunken ? hex(0x14151a) : hex(0x6b7080), shadow = sunken ? hex(0x6b7080) : hex(0x14151a);
        rect(x, y, w, h, light);
        rect(x + 1, y + 1, w - 1, h - 1, shadow);
        rect(x + 1, y + 1, w - 2, h - 2, c);
    }

    void shine(float x, float y, float w, float h, float r, float alpha, float curve, float part = 0.5f) {
        // the reflection on the upper part of something made of glass
        float low = y + h * part, right = x + w - 1;
        Path p;
        p.move(x + 1, low).line(x + 1, y + r).curve(x + 1, y + 1, x + r, y + 1).line(x + w - r, y + 1);
        p.curve(right, y + 1, right, y + r).line(right, low).curve(x + w / 2, low + curve * 2, x + 1, low).close();
        fill(p, {{{0, WHITE, alpha}, {1, WHITE, alpha * 0.12f}}, y + 1, low + curve});
    }

    // ---- parts

    void symbol(Glyph what, float x, float y, float size, Color c, float alpha = 1) {
        Path p;
        auto add = [&](const signed char* v) {
            for (int i = 0; i < v[0]; i++) {
                float a = x + v[1 + i * 2] * size / 2, b = y + v[2 + i * 2] * size / 2;
                if (i) p.line(a, b);
                else p.move(a, b);
            }
            p.close();
        };
        const signed char* v = SHAPES[int(what)];
        if (!v[0]) return;
        add(v);
        if (what == Glyph::Prev) add(v + 9);
        if (what == Glyph::Pause) add(PAUSE_RIGHT);
        if (what == Glyph::Next) add(NEXT_RIGHT);
        fill(p, {c, alpha});
    }

    void glyph(float w, float h, Glyph what) {
        if (what == Glyph::Record) {
            glow(w / 2, h / 2, w, RED, 0.5f);
            return circle(w / 2, h / 2, w / 2, RED);
        }
        glow(w / 2, h / 2, w, GREEN, 0.3f);
        symbol(what, 0, 0, w / 12, GREEN);
    }

    void button(float x, float y, float w, float h, bool red, Glyph what, int lit, bool down) {
        float middle = y + h / 2;
        if (s.flat) {
            box(x, y, w, h, red ? hex(0xa81e22) : hex(0x434754), down);
            if (lit >= 0 && h > 16) rect(x + 5, middle - 7, w - 10, 2, lit ? GREEN : hex(0x20281f));
            return symbol(what, x + w / 2 - 6 + down, middle - 5 + down, 1, hex(0xe6e8ef));
        }
        const Color* tone = red ? l.red : l.button;
        bool on = lit > 0;
        float r = min(l.radius, h / 2), top = on ? 0.5f : 0.58f;
        rect(x - 0.5f, y + 1.2f, w + 1, h + 0.8f, {BLACK, 0.55f}, r + 0.5f);
        rect(x, y, w, h, {{0, tone[0]}, {0.48f, tone[1]}, {0.52f, tone[2]}, {1, tone[3]}}, r);
        Color light = red ? hex(0xff8a6a) : on ? GREEN : hex(0x9fb4e8);
        float alpha = red ? on ? 1 : 0.75f : on ? 0.6f : 0.22f;
        rect(x + 2, y + h * top, w - 4, h * (0.97f - top), {{0, light, 0}, {1, light, alpha}}, r * 0.8f);
        shine(x, y, w, h, r, l.gloss, l.curve);
        edge(x + 0.4f, y + 0.4f, w - 0.8f, h - 0.8f, r, 0.8f, {{0, WHITE, 0.65f}, {0.5f, WHITE, 0.12f}, {1, BLACK, 0.5f}});
        symbol(what, x + w / 2 - 6, middle - 4.2f, 1, BLACK, 0.6f);
        symbol(what, x + w / 2 - 6, middle - 5, 1, on ? hex(0xb9ffd0) : hex(0xe8ecf6));
        if (down) rect(x, y, w, h, {BLACK, 0.35f}, r);
    }

    void orb(float x, float y, float w, bool red, Glyph what, int lit, bool down) {  // a round button
        const Color* tone = red ? l.red : l.button;
        bool on = lit > 0;
        float r = w / 2, size = r * 0.068f;
        x += r, y += r;
        if (red || on) glow(x, y, r * 1.6f, red ? RED : GREEN, red && on ? 0.7f : 0.4f);
        circle(x, y + 0.8f, r + 1.6f, {BLACK, 0.6f});
        circle(x, y, r + 1, {{0, hex(0x8b93a8)}, {0.5f, hex(0x2a2d37)}, {1, hex(0x5b6274)}});
        circle(x, y, r, {{0, tone[0]}, {0.5f, tone[1]}, {0.53f, tone[2]}, {1, tone[3]}});
        Box inside{x, y, r - 0.5f, 0};
        glow(x, y + r * 0.95f, r * 1.1f, red ? hex(0xff9a7a) : on ? GREEN : hex(0x9fb4e8), red || on ? 0.65f : 0.3f, &inside);
        Path p;
        gp::GdipAddPathArc(p.path, x - r * 0.88f, y - r * 0.7734f, r * 1.76f, r * 1.76f, 192.24f, 155.52f);
        p.x = x + r * 0.86f, p.y = y - r * 0.08f;
        p.curve(x, y + r * 0.28f, x - r * 0.86f, y - r * 0.08f).close();
        fill(p, {{{0, WHITE, 0.75f}, {1, WHITE, 0.08f}}, y - r * 0.7734f, y + r * 0.1f});
        if (what != Glyph::None) {
            symbol(what, x - 6 * size, y - 5 * size + 0.7f, size, BLACK, 0.55f);
            symbol(what, x - 6 * size, y - 5 * size, size, WHITE);
        } else if (red) {
            circle(x, y, r * 0.34f, WHITE);
        }
        if (down) circle(x, y, r, {BLACK, 0.35f});
    }

    void screen(float x, float y, float w, float h) {
        if (s.flat) return box(x, y, w, h, LCD, true);
        float r = min(l.screen_radius, h / 2), shine = l.screen_gloss;
        rect(x - 1.5f, y - 1.5f, w + 3, h + 3, {{0, BLACK, 0.75f}, {0.6f, hex(0x0a0b10), 0.6f}, {1, WHITE, 0.32f}}, r + 1.5f);
        rect(x, y, w, h, {{0, l.lcd[0]}, {1, l.lcd[1]}}, r);
        rect(x, y, w, h, {{0, GREEN, 0}, {1, GREEN, l.lcd_glow}}, r);
        rect(x, y, w, min(7.f, h / 2), {{0, BLACK, 0.7f}, {1, BLACK, 0}}, min(r, h / 4));
        if (h < 12) return;
        float m = h * 0.42f, right = x + w - 1;
        Path p;
        p.move(x + 1, y + m * 1.25f).line(x + 1, y + r).curve(x + 1, y + 1, x + r, y + 1).line(x + w - r, y + 1);
        p.curve(right, y + 1, right, y + r).line(right, y + m * 0.55f).curve(x + w / 2, y + m * 0.8f, x + 1, y + m * 1.25f).close();
        fill(p, {{{0, WHITE, shine}, {1, WHITE, shine * 0.15f}}, y + 1, y + m * 1.25f});
        edge(x + 0.5f, y + 0.5f, w - 1, h - 1, r, 0.7f, {{0, WHITE, 0.05f}, {1, WHITE, 0.2f}});
    }

    void card(const Box& b) {  // a sheet of frosted glass
        rect(b.x, b.y + 1.5f, b.w, b.h, {BLACK, 0.35f}, 10);
        rect(b.x, b.y, b.w, b.h, {{0, WHITE, 0.17f}, {0.5f, WHITE, 0.07f}, {1, WHITE, 0.04f}}, 10);
        edge(b.x + 0.4f, b.y + 0.4f, b.w - 0.8f, b.h - 0.8f, 10, 0.8f, {{0, WHITE, 0.6f}, {0.4f, WHITE, 0.12f}, {1, WHITE, 0.16f}});
    }

    void track(const Slider& t, float high, Color flat) {  // the groove of a slider
        float x = t.x - t.half, w = t.w + 2 * t.half;
        if (s.flat) return box(x, t.y - high / 2, w, high, flat, true);
        rect(x, t.y - 2.2f, w, 4.4f, {{0, BLACK, 0.9f}, {1, hex(0x2a2d38), 0.9f}}, 2.2f);
        edge(x, t.y - 2.2f, w, 4.4f, 2.2f, 0.6f, {{0, BLACK, 0.5f}, {1, WHITE, 0.3f}});
    }

    void groove(float x, float y, float w, float h) {  // of an upright slider, with a line at the middle
        rect(x - 7, y + h / 2 - 0.5f, w + 14, 1, {s.text, 0.45f});
        if (s.flat) return box(x, y, w, h, hex(0x17181e), true);
        rect(x, y, w, h, {{{0, BLACK, 0.9f}, {1, hex(0x2a2d38), 0.9f}}, 0, 0, true}, w / 2);
        edge(x, y, w, h, w / 2, 0.6f, {{{0, BLACK, 0.5f}, {1, WHITE, 0.3f}}, 0, 0, true});
    }

    void knob(float w, float h, Color c, bool upright) {
        if (s.flat) return box(0, 0, w, h, w > 20 ? hex(0xb08a3c) : hex(0x7c8294));
        float x = w / 2, y = h / 2;
        glow(x, y, 9, c, 0.35f);
        if (s.orbs) {
            circle(x, y + 0.8f, 6.1f, {BLACK, 0.55f});
            circle(x, y, 5.5f, {{0, hex(0xeef2fb)}, {0.5f, hex(0x9aa3b8)}, {0.53f, hex(0x6b748a)}, {1, hex(0xb4bdd2)}});
            return ellipse(x, y - 2.2f, 3.7f, 2.3f, {WHITE, 0.75f});
        }
        rect(0, 1, w, h, {BLACK, 0.5f}, 3.4f);
        rect(0, 0, w, h, {{0, hex(0xdfe5f2)}, {0.48f, hex(0x949db3)}, {0.52f, hex(0x69728a)}, {1, hex(0xa4adc4)}}, 3.2f);
        edge(0.4f, 0.4f, w - 0.8f, h - 0.8f, 3, 0.7f, {{0, WHITE, 0.9f}, {1, BLACK, 0.4f}});
        if (upright) rect(x - 3, y - 0.5f, 6, 1, {hex(0x1c202b), 0.6f}, 0.4f);
        else rect(x - 0.5f, y - 3, 1, 6, {hex(0x1c202b), 0.6f}, 0.4f);
    }

    void digit(float size, wchar_t c) {
        if (c == L':') {
            for (float top : {6 * size, 15 * size}) {
                glow(1.5f * size, top + 1.5f * size, 6 * size, GREEN, 0.5f);
                rect(0, top, 3 * size, 3 * size, GREEN, s.flat ? 0 : 0.9f * size);
            }
            return;
        }
        int on = c >= L'0' && c <= L'9' ? DIGITS[c - L'0'] : 0;
        for (int i = 0; i < 7; i++, on >>= 1) {
            auto [a, b, c1, d] = SEGMENTS[i];
            if (s.flat) {
                rect(a - 1.2f, b - 1.2f, c1 - a + 2.4f, d - b + 2.4f, on & 1 ? GREEN : hex(0x0d2414));
                continue;
            }
            Path p;
            p.move(a * size, b * size).line(c1 * size, d * size);
            if (on & 1)
                for (auto [width, alpha] : {Spot{8, 0.07f}, {5.5f, 0.12f}, {3.8f, 0.22f}, {2.4f, 1}}) stroke(p, {GREEN, alpha}, width * size);
            else stroke(p, {GREEN, 0.07f}, 2.4f * size);
            if (on & 1) stroke(p, {hex(0xd9ffe4), 0.7f}, 0.8f * size);
        }
    }

    void bar(float x, float y, float w, float h, float tall) {
        float bottom = y + h;
        if (s.flat) {
            const Stop parts[] = {{0, GREEN, 0.5f}, {0.5f, s.amber, 0.8f}, {0.8f, RED, 1}};
            for (auto& [low, c, high] : parts)
                if (h > low * tall) rect(x, bottom - min(h, high * tall), w, min(h, high * tall) - low * tall, c);
            return;
        }
        rect(x, y, w, h, {{{0, hex(0xff5040)}, {0.28f, s.amber}, {0.6f, GREEN}, {1, hex(0x12a546)}}, bottom - tall, bottom}, min(1.f, w / 2));
        rect(x + w * 0.12f, y + 0.5f, w * 0.32f, h - 1, {WHITE, 0.28f}, 0.5f);
    }

    void level(float w, float h) {  // the microphone meter, full length
        rect(0, 0, w, h, {{{0, GREEN}, {0.6f, GREEN}, {0.85f, s.amber}, {1, RED}}, 0, 0, true}, 2);
        rect(0, 0, w, h * 0.43f, {WHITE, 0.35f}, 1.5f);
    }

    void chosen(float w, float h) {
        if (s.flat) return rect(0, 0, w, h, hex(0x1c4a2c));
        rect(0, 0, w, h, {{0, GREEN, 0.42f}, {0.5f, GREEN, 0.22f}, {0.52f, GREEN, 0.12f}, {1, GREEN, 0.26f}}, l.radius * 0.4f);
    }

    void marked(float w, float h) {
        if (s.flat) return rect(0, 0, w, h, hex(0x12351d));
        rect(0, 0, w, h, {{0, GREEN, 0.26f}, {0.5f, GREEN, 0.08f}, {1, GREEN, 0.26f}});
    }

    void marker(float w, float h, int side) {  // a draggable bar in the middle, with a tab on one side
        float x = w / 2;
        glow(x, h / 2, 14, s.amber, 0.22f);
        Path p;
        p.move(x, 0).line(x + side * 9.5f, 0).line(x + side * 9.5f, 8.5f).line(x, 15.5f).close();
        if (s.flat) {
            rect(x - 0.75f, 0, 1.5f, h, s.amber);
            return fill(p, s.amber);
        }
        rect(x - 0.75f, 0, 1.5f, h, {{0, hex(0xffe3a3)}, {1, hex(0xe08a14)}});
        fill(p, {{{0, hex(0xffe9b8)}, {0.5f, hex(0xf2a52a)}, {1, hex(0xb86a08)}}, 0, 15.5f});
    }

    // the plain part of a panel has one colour per row of pixels
    void backdrop(float y, float h) {
        std::vector<float> rows(to.h * 3);
        for (int i = 0; i < to.h; i++) {
            float at = ((i + oy + 0.5f) / k + y0) / l.span;
            int n = 1;
            while (n < l.stops - 1 && at > l.body[n].at) n++;
            const Stop &a = l.body[n - 1], &b = l.body[n];
            float t = std::clamp((at - a.at) / (b.at - a.at), 0.f, 1.f);
            for (int c = 0; c < 3; c++) {
                int shift = 16 - 8 * c;
                rows[i * 3 + c] = (a.color >> shift & 255) * (1 - t) + (b.color >> shift & 255) * t;
            }
        }
        if (s.brushed) {  // thin light and dark lines, always the same ones
            unsigned random = unsigned(y) * 2654435761u + 12345;
            for (int i = 0; i < int(h * 1.3f); i++) {
                random = random * 1664525 + 1013904223;
                float light = random >> 31 ? 255 : 0, alpha = (random >> 8 & 0xffff) / 65536.f * 0.055f;
                float a = (y + i / 1.3f - y0) * k - oy, b = a + 0.5f * k;
                for (int row = max(0, int(a)); row < min(b, float(to.h)); row++) {
                    float part = alpha * (min(b, row + 1.f) - max(a, float(row)));
                    if (part <= 0) continue;
                    for (int c = 0; c < 3; c++) rows[row * 3 + c] += (light - rows[row * 3 + c]) * part;
                }
            }
        }
        for (int i = 0; i < to.h; i++) {
            DWORD c = 0xff000000 | lrintf(rows[i * 3]) | lrintf(rows[i * 3 + 1]) << 8 | lrintf(rows[i * 3 + 2]) << 16;
            std::fill_n(to.bits + i * to.w, to.w, c);
        }
    }

    // everything on a panel that never changes; y counts from the window's top
    void panel(Panel kind, float y, float h) {
        if (s.flat && y) box(0, y, W, h, hex(0x2f323c));
        else backdrop(y, h);
        for (auto& a : l.aura)
            if (a.r) glow(a.x, a.y, a.r, a.color, a.alpha);
        if (l.sheen && !y) {
            Path p;
            p.move(0, 0).line(W, 0).line(W, l.sheen * 0.55f).curve(W / 2.f, l.sheen * 0.75f, 0, l.sheen).close();
            fill(p, {{{0, WHITE, l.sheen_alpha}, {1, WHITE, 0.015f}}, 0, l.sheen});
        }
        if (y && l.cards[0].w) {
            card({4, y + 1, W - 8, h - 4});
        } else if (y && !s.flat) {
            rect(0, y - 0.1f, W, 0.7f, {BLACK, 0.7f});
            rect(0, y + 0.6f, W, 0.7f, {WHITE, 0.18f});
        } else if (!y && s.flat) {
            box(0, 0, W, BAR_H, hex(0x23252e));
        } else if (!y) {
            rect(0, 0, W, 0.8f, {WHITE, 0.5f});
        }
        float rim = 2 * s.flat;
        if (kind == Panel::Main) {
            face();
        } else if (kind == Panel::Eq) {
            for (int i = 0; i < SLIDERS; i++) groove(eq_x(i) - 2.5f, y + EQ_TOP - 4, 5, EQ_TALL + 8);
        } else if (kind == Panel::Cut) {
            screen(s.wave.x - rim, y + s.wave.y - rim, s.wave.w + 2 * rim, s.wave.h + 2 * rim);
        } else if (kind == Panel::Playlist) {
            screen(s.rows.x - rim, y + s.rows.y - rim, s.rows.w + 2 * rim, h + s.rows.h + 2 * rim);
            screen(s.find.x, y + h + s.find.y, s.find.w, s.find.h);
            for (int i = 0; i < 5; i++) rect(W / 2 - 14 + i * 6, y + h - 7, 3, 3, hex(0x6b7080), 1.5f);  // grip
        }
    }

    void face() {  // what is fixed on the main panel
        if (l.lines)
            for (int i = 0; i < 3; i++) {
                float wide = s.buttons[B_EQ].box.x - 7 - l.lines;
                if (s.flat) rect(l.lines, 6 + 3 * i, wide, 1, hex(0x7a6331));
                else rect(l.lines, 7.6f + 3 * i, wide, 0.8f, {s.brand, 0.4f});
            }
        for (auto& c : l.cards)
            if (c.w) card(c);
        if (auto& c = l.cards[0]; c.w) shine(c.x, c.y, c.w, c.h, 10, 0.2f, 2, 0.4f);
        for (auto& b : l.screens)
            if (b.w) screen(b.x, b.y, b.w, b.h);
        track(s.gain, 5, hex(0x3a321d));
        track(s.volume, 5, hex(0x1d3a25));
        track(s.seek, 9, hex(0x17181e));
    }

    void chip(float w, float h) {  // a small sample of a skin for the selector
        rect(0, 0, w, h, {l.body, l.stops}, s.flat ? 0 : 4);
        for (int i = 0; i < 2; i++)
            if (auto& a = l.aura[i]; a.r) glow(12 + w * 0.7f * (a.x > 100), h / 2, 20, a.color, a.alpha);
        screen(5, 5, w - 10, h * 0.45f);
        float tall = h * 0.45f - 4, step = (w - 18) / 12, wide = (w - 11) / 4;
        for (int i = 0; i < 12; i++) {
            float high = tall * (0.35f + 0.6f * std::abs(std::sin(i * 0.9f + 1)));
            bar(9 + i * step, 3 + h * 0.45f - high, step * 0.7f, high, tall);
        }
        for (int i = 0; i < 4; i++)
            if (s.orbs) orb(w / 2 - 23 + i * 12.5f, h * 0.62f, 8, i == 3, Glyph::None, -1, false);
            else button(6 + i * wide, h * 0.65f, wide - 2, h * 0.24f, i == 3, Glyph::None, -1, false);
    }
};

// ---------------------------------------------------------------- pictures, fonts

enum class Part { Panel, Button, Orb, Digit, Glyph, Fill, Knob, Rise, Bars, Level, Chosen, Marked, Marker, Chip };

struct Key {  // what a picture shows
    Part part;
    int skin;
    float w, h;
    int a = 0, b = 0, c = 0, d = 0;  // the part's settings
    bool operator==(const Key&) const = default;
};
struct Picture { Key key; Bitmap map; unsigned used; };
struct Font { float size; Face face; HFONT font; int height; };

constexpr size_t MOST = 2 << 20, MOST_PANEL = 512 << 10;  // bytes in all, bytes of one piece of a panel
constexpr int STEPS = 40;                                 // heights of a spectrum bar

static int gdiplus_users;
static ULONG_PTR gdiplus;

struct Art::Impl {
    int skin = 0;
    float scale = 1;
    HDC dc = CreateCompatibleDC(nullptr);
    HGDIOBJ blank_bitmap = GetCurrentObject(dc, OBJ_BITMAP), blank_font = GetCurrentObject(dc, OBJ_FONT);
    std::vector<Picture> pictures;
    std::vector<Font> fonts;
    size_t bytes = 0;
    unsigned clock = 0;
    HGDIOBJ chosen = blank_bitmap;
    Key seen[4] = {};  // pieces of panels drawn lately
    int last = 0;

    int px(float v) const { return int(lrintf(v * scale)); }  // to even at .5, as Python rounds

    void select(HGDIOBJ bitmap) {  // selecting costs as much as drawing a small picture
        if (bitmap != chosen) SelectObject(dc, chosen = bitmap);
    }
    void drop(size_t i) {
        select(blank_bitmap);
        DeleteObject(pictures[i].map.handle);
        bytes -= pictures[i].map.bytes();
        pictures[i] = pictures.back();
        pictures.pop_back();
    }
    void clear() {
        while (!pictures.empty()) drop(pictures.size() - 1);
        SelectObject(dc, blank_font);
        for (auto& f : fonts) DeleteObject(f.font);
        fonts.clear();
    }

    Bitmap* find(const Key& key) {
        for (auto& p : pictures)
            if (p.key == key) return p.used = ++clock, &p.map;
        return nullptr;
    }
    Bitmap* keep(const Key& key, const Bitmap& map) {
        while (!pictures.empty() && bytes + map.bytes() > MOST) {
            size_t oldest = 0;
            for (size_t i = 1; i < pictures.size(); i++)
                if (pictures[i].used < pictures[oldest].used) oldest = i;
            drop(oldest);
        }
        bytes += map.bytes();
        pictures.push_back({key, map, ++clock});
        return &pictures.back().map;
    }

    // the picture for a key, with an empty margin around it (units)
    Bitmap* picture(const Key& key, float margin) {
        if (Bitmap* old = find(key)) return old;
        float w = key.w, h = key.h;
        int cell = px(w);
        Bitmap map(key.part == Part::Bars ? cell * STEPS : px(w + 2 * margin), px(h + 2 * margin));
        if (!map.handle) return nullptr;
        Painter p(key.skin, map, scale, -margin, -margin);
        switch (key.part) {
            case Part::Button: p.button(0, 0, w, h, key.a, Glyph(key.b), key.c, key.d); break;
            case Part::Orb: p.orb(0, 0, w, key.a, Glyph(key.b), key.c, key.d); break;
            case Part::Digit: p.digit(h / 22, wchar_t(key.a)); break;
            case Part::Glyph: p.glyph(w, h, Glyph(key.a)); break;
            case Part::Fill: p.rect(0.6f, 0, w - 1.2f, h, {{0, Color(key.a)}, {1, Color(key.a), 0.45f}}, h / 2); break;
            case Part::Knob: p.knob(w, h, Color(key.a), key.b); break;
            case Part::Rise: p.rect(0, 0, w, h, {Color(key.a), 0.85f}, w / 2); break;
            case Part::Bars:  // every height side by side
                for (int i = 0; i < STEPS; i++) p.place(0, 0, -i * cell, 0), p.bar(0, 0, w, h * (i + 1) / STEPS, h);
                break;
            case Part::Level: p.level(w, h); break;
            case Part::Chosen: p.chosen(w, h); break;
            case Part::Marked: p.marked(w, h); break;
            case Part::Marker: p.marker(w, h, key.a); break;
            case Part::Chip: p.chip(w, h); break;
            case Part::Panel: break;
        }
        return keep(key, map);
    }

    void blend(HDC to, int x, int y, int w, int h, const Bitmap* map, int from = 0, int top = 0) {
        w = min(w, map->w - from), h = min(h, map->h - top);
        if (w <= 0 || h <= 0) return;
        select(map->handle);
        AlphaBlend(to, x, y, w, h, dc, from, top, w, h, {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA});
    }

    // nothing is drawn, or even looked up, outside the clip region
    static bool visible(HDC to, int x, int y, int w, int h) {
        RECT r{x, y, x + w, y + h};
        return RectVisible(to, &r);
    }
    void put(HDC to, float x, float y, const Key& key, float margin = 0) {
        int left = px(x - margin), top = px(y - margin), w = px(key.w + 2 * margin), h = px(key.h + 2 * margin);
        if (!visible(to, left, top, w, h)) return;
        if (Bitmap* map = picture(key, margin)) blend(to, left, top, map->w, map->h, map);
    }
    void put_part(HDC to, float x, float y, const Key& key, float share) {  // the left part of a picture
        int left = px(x), top = px(y), w = int(lrintf(px(key.w) * std::clamp(share, 0.f, 1.f)));
        if (w <= 0 || !visible(to, left, top, w, px(key.h))) return;
        if (Bitmap* map = picture(key, 0)) blend(to, left, top, w, map->h, map);
    }

    const Font& font(float size, Face face) {
        for (auto& f : fonts)
            if (f.size == size && f.face == face) return f;
        const Look& l = looks[skin];
        const wchar_t* name = face == Face::Title ? l.title_font : face == Face::Row ? l.row_font : l.font;
        bool bold = !wcscmp(name, L"Tahoma");
        HFONT made = nullptr;
        TEXTMETRICW m{};
        for (const wchar_t* family : {name, L"Segoe UI Semibold", L"Segoe UI", L""}) {
            if (made) SelectObject(dc, blank_font), DeleteObject(made);
            made = CreateFontW(-max(1, px(size)), 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, QUALITY, 0, family);
            SelectObject(dc, made);
            GetTextMetricsW(dc, &m);
            wchar_t got[LF_FACESIZE] = L"";
            GetTextFaceW(dc, LF_FACESIZE, got);
            if (!lstrcmpiW(got, family)) break;
        }
        fonts.push_back({size, face, made, m.tmHeight});
        return fonts.back();
    }
    static constexpr DWORD QUALITY = CLEARTYPE_QUALITY;

    // Windows finds a missing symbol in another font only in "complex" text; an invisible mark at the end makes it that
    static std::wstring marked(const std::wstring& text) {
        for (wchar_t c : text)
            if (c >= 0x2190 && c < 0x2c00) return text + L'\x200e';
        return text;
    }
    int measure(const wchar_t* text, int n, const Font& f) {
        SIZE size{};
        SelectObject(dc, f.font);
        GetTextExtentPoint32W(dc, text, n, &size);
        return size.cx;
    }
};

// ---------------------------------------------------------------- the public part

Art::Art() : me((skins(), new Impl)) {
    Gdiplus::GdiplusStartupInput input;
    if (!gdiplus_users++) Gdiplus::GdiplusStartup(&gdiplus, &input, nullptr);
}
Art::~Art() {
    me->clear();
    DeleteDC(me->dc);
    if (!--gdiplus_users) Gdiplus::GdiplusShutdown(gdiplus);
}

void Art::use(const Skin& skin, float scale) {
    int number = number_of(skin);
    if (number == me->skin && scale == me->scale) return;
    me->clear();
    me->skin = number, me->scale = scale;
}
const Skin& Art::skin() const { return skins()[me->skin]; }
int Art::px(float v) const { return me->px(v); }

// Only small pieces that are drawn again soon are kept: the ones behind moving parts. Anything else is drawn anew.
void Art::panel(HDC dc, Panel kind, float top, float height) {
    int y = px(top), bottom = px(top + height);
    RECT clip, all{0, y, px(W), bottom}, r;
    if (GetClipBox(dc, &clip) == NULLREGION || !IntersectRect(&r, &clip, &all)) return;
    Key key{Part::Panel, me->skin, top, height, int(kind), int(r.left << 16 | r.top), int(r.right), int(r.bottom)};
    Bitmap *map = me->find(key), fresh;
    if (!map) {
        fresh = Bitmap(r.right - r.left, r.bottom - r.top);
        if (!fresh.handle) return;
        Painter(me->skin, fresh, me->scale, 0, top, r.left, r.top - y).panel(kind, top, height);
        map = &fresh;
    }
    if (map == &fresh && fresh.bytes() <= MOST_PANEL) {
        if (std::find(me->seen, me->seen + 4, key) != me->seen + 4) map = me->keep(key, fresh);
        else me->seen[me->last++ & 3] = key;
    }
    me->select(map->handle);
    BitBlt(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, me->dc, 0, 0, SRCCOPY);
    if (map == &fresh) me->select(me->blank_bitmap), DeleteObject(fresh.handle);
}

void Art::button(HDC dc, Box b, bool red, Glyph glyph, int lit, bool down) {
    bool round = skin().orbs && (red || glyph != Glyph::None);
    if (glyph == Glyph::Record) glyph = Glyph::None;  // the red button has its own dot
    me->put(dc, b.x, b.y, {round ? Part::Orb : Part::Button, me->skin, b.w, b.h, red, int(glyph), lit, down}, round ? 8 : 2);
}

void Art::light(HDC dc, Box b, bool on, Color off) {
    if (!skin().flat) return me->put(dc, b.x, b.y, {Part::Button, me->skin, b.w, b.h, on, 0, -1, 0}, 2);
    int x = px(b.x), y = px(b.y), w = px(b.w), h = px(b.h), one = px(1);  // a sunken box
    if (!me->visible(dc, x, y, w, h)) return;
    auto fill = [&](int l, int t, int r, int d, Color c) {
        RECT q{l, t, r, d};
        SetBkColor(dc, c);
        ExtTextOutW(dc, 0, 0, ETO_OPAQUE, &q, nullptr, 0, nullptr);
    };
    fill(x, y, x + w, y + h, hex(0x14151a));
    fill(x + one, y + one, x + w, y + h, hex(0x6b7080));
    fill(x + one, y + one, x + px(b.w - 1), y + px(b.h - 1), on ? RED : off);
}

void Art::digit(HDC dc, float x, float y, float k, wchar_t c) {
    bool colon = c == L':';
    me->put(dc, x, y, {Part::Digit, me->skin, (colon ? 3 : 11) * k, 22 * k, c}, (colon ? 5 : 4.5f) * k);
}

void Art::glyph(HDC dc, float x, float y, float k, Glyph glyph) {
    if (glyph != Glyph::None) me->put(dc, x, y, {Part::Glyph, me->skin, 12 * k, 10 * k, int(glyph)}, 8);
}

void Art::fill(HDC dc, const Slider& s, float value, Color c) {
    float whole = s.w + 2 * s.half;
    if (!skin().flat) me->put_part(dc, s.x - s.half, s.y - 1.4f, {Part::Fill, me->skin, whole, 2.8f, int(c)}, (s.half + value * s.w) / whole);
}

void Art::knob(HDC dc, const Slider& s, float value, Color c, bool seek) {
    float h = !skin().flat ? 11 : seek ? 9 : 13;
    me->put(dc, s.x + value * s.w - s.half, s.y - h / 2, {Part::Knob, me->skin, 2 * s.half, h, int(c)}, 5);
}

void Art::fader(HDC dc, float x, float top, float value, Color c) {
    constexpr float half = EQ_TALL / 2.f;
    float middle = top + half, y = middle - value * half;
    int a = px(min(y, middle)), h = px(max(y, middle)) - a, left = px(x - 1.5f);
    if (h > 0 && me->visible(dc, left, a, px(3), h))  // one picture of the full length: the knob hides where it is cut off
        if (Bitmap* map = me->picture({Part::Rise, me->skin, 3, half, int(c)}, 0)) me->blend(dc, left, a, map->w, h, map, 0, value > 0 ? max(0, map->h - h) : 0);
    me->put(dc, x - 7, y - 5.5f, {Part::Knob, me->skin, 14, 11, int(c), 1}, 5);
}

void Art::bar(HDC dc, float x, float y, float w, float h, float tall) {
    int step = min(STEPS, int(lrintf(h / tall * STEPS)));
    if (step <= 0) return;
    float high = tall * step / STEPS;
    int left = px(x), top = px(y + h - high);
    if (Bitmap* map = me->picture({Part::Bars, me->skin, w, tall}, 0)) me->blend(dc, left, top, map->w / STEPS, px(high), map, map->w / STEPS * (step - 1));
}

void Art::level(HDC dc, float value) {
    const Skin& s = skin();
    const Box& m = s.meter;
    if (s.flat) return rect(dc, {m.x, m.y, m.w * value, m.h}, value > 0.95f ? RED : value > 0.8f ? s.amber : GREEN);
    me->put_part(dc, m.x, m.y, {Part::Level, me->skin, m.w, m.h}, value);
}

void Art::chosen(HDC dc, Box b) { me->put(dc, b.x, b.y, {Part::Chosen, me->skin, b.w, b.h}); }

void Art::marked(HDC dc, Box b) {  // the colours only change downwards, so a narrow picture can be stretched
    int x = px(b.x), y = px(b.y), w = px(b.x + b.w) - x, h = px(b.y + b.h) - y;
    if (w <= 0 || h <= 0 || !me->visible(dc, x, y, w, h)) return;
    Bitmap* map = me->picture({Part::Marked, me->skin, 4, b.h}, 0);
    if (!map) return;
    me->select(map->handle);
    AlphaBlend(dc, x, y, w, h, me->dc, 1, 0, 1, map->h, {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA});
}

void Art::marker(HDC dc, float x, float y, float h, int side) {
    me->put(dc, x - 14, y, {Part::Marker, me->skin, 28, h, side});
}

void Art::chip(HDC dc, Box b, const Skin& other) { me->put(dc, b.x, b.y, {Part::Chip, number_of(other), b.w, b.h}); }

void Art::rect(HDC dc, Box b, Color c) {
    RECT r{px(b.x), px(b.y), px(b.x + b.w), px(b.y + b.h)};
    if (r.right <= r.left || r.bottom <= r.top) return;
    Color was = SetBkColor(dc, c);
    ExtTextOutW(dc, 0, 0, ETO_OPAQUE, &r, nullptr, 0, nullptr);
    SetBkColor(dc, was);
}

HFONT Art::font(float size, Face face) { return me->font(size, face).font; }

int Art::measure(const std::wstring& text, float size, Face face) {
    std::wstring full = me->marked(text);
    return me->measure(full.data(), int(full.size()), me->font(size, face));
}

void Art::text(HDC dc, float x, float y, const std::wstring& plain, Color c, float size, Align align, Face face) {
    if (plain.empty()) return;
    const Font& f = me->font(size, face);
    int left = px(x), top = px(y) - f.height / 2;
    if (!me->visible(dc, align == Align::Left ? left : 0, top, 1 << 14, f.height)) return;
    std::wstring text = me->marked(plain);
    if (align != Align::Left) left -= me->measure(text.data(), int(text.size()), f) / (align == Align::Center ? 2 : 1);
    HGDIOBJ was = SelectObject(dc, f.font);
    int mode = SetBkMode(dc, TRANSPARENT);
    Color old = SetTextColor(dc, c);
    TextOutW(dc, left, top, text.data(), int(text.size()));
    SetTextColor(dc, old);
    SetBkMode(dc, mode);
    SelectObject(dc, was);
}

std::wstring Art::fit(const std::wstring& text, float size, float width, Face face, const wchar_t* end) {
    const Font& f = me->font(size, face);
    int most = px(width), low = 0, high = int(text.size());
    if (me->measure(text.data(), high, f) <= most) return text;
    most -= me->measure(end, int(wcslen(end)), f);
    if (most > 0) {
        SIZE all;
        SelectObject(me->dc, f.font);
        GetTextExtentExPointW(me->dc, text.data(), high, most, &low, nullptr, &all);
    }
    if (low && IS_HIGH_SURROGATE(text[low - 1])) low--;
    return text.substr(0, low) + end;
}
