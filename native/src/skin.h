// Skins: layouts, colours and all artwork, drawn with GDI+ into cached pictures. Positions are 96-dpi pixels as in
// the Python version; `scale` turns them into screen pixels. A skin is settings only; nothing here tests a skin's name.
#pragma once
#include <windows.h>
#include <memory>
#include <string>
#include <vector>

constexpr int W = 380, BAR_H = 20, STRIP_H = 62;  // window width, title bar, skin selector
constexpr int EQ_H = 126, EQ_X = 28, EQ_STEP = 36, EQ_TOP = 43, EQ_TALL = 60;
constexpr int SLIDERS = 12;  // ten bands, then PRE (preamp) and BAL (balance); see eq_x()
float eq_x(int slider);      // middle of a slider; all 12 have to fit the window's width

using Color = COLORREF;
struct Box { float x, y, w, h; };
struct Spot { float x, y; };
struct Slider { float x, y, w, half; };  // where the knob's middle starts, how far it goes, half the knob's width
enum class Panel { Main, Skins, Eq, Cut, Playlist, Shade };
enum ButtonId { B_EQ, B_SKINS, B_MINIMIZE, B_SHADE, B_CLOSE, B_PREV, B_PLAY, B_PAUSE, B_STOP, B_NEXT, B_RECORD, B_SHUFFLE,
                B_REPEAT, B_CUT, B_PLAYLIST, B_EQ_ON, B_EQ_FLAT, B_EQ_PRESET, B_ZOOM_OUT, B_ZOOM_IN, B_ZOOM_CLIP,
                B_ZOOM_ALL, B_CLEAR, B_BOOST, B_CUT_OUT, B_SAVE_CLIP, B_BROWSE, B_REFRESH, B_SORT, B_LIST, BUTTONS };
struct Button { Panel panel; Box box; const wchar_t* label; };  // y below 0: from the playlist's bottom
enum class Align { Left, Center, Right };
enum class Face { Normal, Title, Row };
enum class Glyph { None, Prev, Play, Pause, Stop, Next, Record };

struct Skin {  // the resolved settings of one skin; the drawing-only ones stay inside skin.cpp
    const wchar_t* name;
    bool flat, orbs, plain, brushed;
    float height, cut_height, row, label, row_size;
    Color amber, brand, strip, unlit, unlit_clip, text, entry, title_color, info_color;
    Spot head, find_label, marks, volume_text;  // volume_text.x < 0: none
    Spot name_at; Align name_align;
    struct { float x, y, k; int places; } digits;
    struct { float x, y, k; } glyph;
    struct { float x, y, w, h; int count; float gap; } bars;
    struct { float x, y, size, w; } title;
    struct { float x, y, w; } info, message[2];
    struct { float x, y; const wchar_t* text; } labels[3];
    struct { float x, y, w, h, pad; } wave, rows;  // rows: h is negative, added to the playlist's height
    Box visual, speed, meter, clip, mute, find;
    Slider gain, volume, seek;
    Button buttons[BUTTONS];
};
const std::vector<Skin>& skins();

// Draws parts of one skin at one scale onto a device context, at skin coordinates (y from the window's top).
// Pictures are cached as premultiplied bitmaps, so drawing one again is a single AlphaBlend.
class Art {
public:
    Art();
    ~Art();
    void use(const Skin& skin, float scale);  // empties the cache if either changed
    const Skin& skin() const;
    int px(float v) const;                    // screen pixels, rounded

    void panel(HDC, Panel, float top, float height);  // background with everything that never moves; obeys the clip region
    void button(HDC, Box, bool red, Glyph, int lit, bool down);  // round when the skin wants it. lit: -1 has no light, 0, 1
    void light(HDC, Box, bool on, Color off);
    void digit(HDC, float x, float y, float k, wchar_t c);       // 0-9, blank or colon
    void glyph(HDC, float x, float y, float k, Glyph);
    void fill(HDC, const Slider&, float value, Color);           // lit part of a slider, value 0..1
    void knob(HDC, const Slider&, float value, Color, bool seek);
    void fader(HDC, float x, float top, float value, Color);     // upright slider: value -1..1, lit from the middle, knob
    void bar(HDC, float x, float y, float w, float h, float tall);  // one spectrum bar, h of tall high
    void level(HDC, float value);                                // microphone meter
    void chosen(HDC, Box);                                       // behind the selected row
    void marked(HDC, Box);                                       // over the marked part of the waveform
    void marker(HDC, float x, float y, float h, int side);
    void chip(HDC, Box, const Skin&);                            // sample of a skin for the selector
    void rect(HDC, Box, Color);

    HFONT font(float size, Face = Face::Normal);
    int measure(const std::wstring&, float size, Face = Face::Normal);  // screen pixels
    void text(HDC, float x, float y, const std::wstring&, Color, float size, Align = Align::Left, Face = Face::Normal);
    std::wstring fit(const std::wstring&, float size, float width, Face = Face::Normal, const wchar_t* end = L"…");
private:
    struct Impl;
    std::unique_ptr<Impl> me;
};
