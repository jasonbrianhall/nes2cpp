/*
 * NESticle-style GUI for the nes2cpp front end (main.cpp). See SDLGui.hpp.
 * Ported from WarpNES (source/SDLGui.cpp, same author, MIT): the game
 * browser, Game Genie and the scaled TrueType/xBRZ text are left out;
 * converted games have one built-in ROM.
 */
#include "SDLGui.hpp"
#include "SDLInput.hpp"
#include "GuiFontDejaVu.h"
#ifndef __DJGPP__
#include "GuiFontDejaVuHiRes.h"   // sharper text on big windows (not needed on DOS)
#endif

#include <SDL2/SDL.h>   // scancodes only

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

// ---------------------------------------------------------------- drawing
static constexpr uint16_t rgb(int r, int g, int b)
{
    return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}
static const uint16_t C_FACE = rgb(192, 192, 192);
static const uint16_t C_LIGHT = rgb(255, 255, 255);
static const uint16_t C_SHADOW = rgb(128, 128, 128);
static const uint16_t C_DARK = rgb(0, 0, 0);
static const uint16_t C_TITLE = rgb(0, 0, 128);
static const uint16_t C_TEXT = rgb(0, 0, 0);
static const uint16_t C_WHITE = rgb(255, 255, 255);
static const uint16_t C_GRAY = rgb(128, 128, 128);
static const uint16_t C_DIR = rgb(0, 0, 160);
static const uint16_t C_ACCENT = rgb(176, 0, 0);

static const int CHAR_W = 6;     // GUI font cell width (GuiFontDejaVu.h)
static const int LINE_H = 10;
static const int BAR_H = 11;

// The canvas being drawn on. Coordinates are in picture pixels (256x240);
// the canvas itself can be cvS times larger (cvS x cvS canvas pixels per
// picture pixel), so the desktop builds can draw the GUI at the window's
// resolution: boxes stay blocky-sharp, text is rendered at that size.
static uint16_t* cv;
static int cvW, cvH, cvY0, cvY1;   // in picture pixels
static int cvS = 1;                // scale
static int cvStride = 256;         // canvas pixels per row (cvW * cvS)

static void fill(int x, int y, int w, int h, uint16_t c)
{
    int x0 = std::max(x, 0), x1 = std::min(x + w, cvW);
    int y0 = std::max(y, cvY0), y1 = std::min(y + h, cvY1);
    if (x0 >= x1 || y0 >= y1) return;
    for (int yy = y0 * cvS; yy < y1 * cvS; yy++) {
        uint16_t* row = cv + yy * cvStride;
        for (int xx = x0 * cvS; xx < x1 * cvS; xx++) row[xx] = c;
    }
}

static inline void pset(int x, int y, uint16_t c) { fill(x, y, 1, 1, c); }

static void hline(int x, int y, int w, uint16_t c) { fill(x, y, w, 1, c); }
static void vline(int x, int y, int h, uint16_t c) { fill(x, y, 1, h, c); }

// Raised (windows, buttons) or sunken (list boxes, pressed buttons) border
static void bevel(int x, int y, int w, int h, bool raised)
{
    uint16_t tl = raised ? C_LIGHT : C_SHADOW, br = raised ? C_DARK : C_LIGHT;
    hline(x, y, w, tl);
    vline(x, y, h, tl);
    hline(x, y + h - 1, w, br);
    vline(x + w - 1, y, h, br);
    if (raised) {
        hline(x + 1, y + h - 2, w - 2, C_SHADOW);
        vline(x + w - 2, y + 1, h - 2, C_SHADOW);
    }
}

// Mix two RGB565 colours: a/255 of c over d
static inline uint16_t mix565(uint16_t d, uint16_t c, int a)
{
    int r = ((d >> 11) * (255 - a) + (c >> 11) * a + 127) / 255;
    int g = (((d >> 5) & 63) * (255 - a) + ((c >> 5) & 63) * a + 127) / 255;
    int b = ((d & 31) * (255 - a) + (c & 31) * a + 127) / 255;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

// Text in the GUI font, DejaVu Sans Mono (the hinted bitmap in
// GuiFontDejaVu.h). y is the top of the old 8-pixel glyph box: the 6x10
// cell starts a line above it and the baseline is at y + 7.
static void text(int x, int y, const std::string& s, uint16_t c)
{
#ifndef __DJGPP__
    // Drawn larger than the picture: the font rendered at that size, so the
    // text is as sharp as the window
    const char* const* big = cvS == 2 ? guiFontX2 : cvS == 3 ? guiFontX3 : cvS == 4 ? guiFontX4 : nullptr;
    if (big) {
        const int gw = GUI_FONT_W * cvS, gh = GUI_FONT_H * cvS;
        const int top = (y - 1) * cvS, y0 = cvY0 * cvS, y1 = cvY1 * cvS, xMax = cvW * cvS;
        for (size_t i = 0; i < s.size(); i++, x += CHAR_W) {
            unsigned char ch = (unsigned char)s[i];
            if (ch == ' ') continue;
            if (ch < 33 || ch > 126) ch = '?';
            const char* g = big[ch - 32];
            for (int row = 0; row < gh; row++) {
                int py = top + row;
                if (py < y0 || py >= y1) continue;
                uint16_t* line = cv + py * cvStride;
                for (int col = 0; col < gw; col++) {
                    char d = g[row * gw + col];
                    if (d == '0') continue;
                    int a = d <= '9' ? d - '0' : d - 'a' + 10, px = x * cvS + col;
                    if (px < 0 || px >= xMax) continue;
                    line[px] = a == 15 ? c : mix565(line[px], c, a * 17);
                }
            }
        }
        return;
    }
#endif
    for (size_t i = 0; i < s.size(); i++, x += CHAR_W) {
        unsigned char ch = (unsigned char)s[i];
        if (ch == ' ') continue;
        if (ch < 33 || ch > 126) ch = '?';   // outside ASCII (DOS code page names)
        const unsigned int* g = guiFont[ch - 32];
        for (int row = 0; row < GUI_FONT_H; row++) {
            int py = y - 1 + row;
            if (py < cvY0 || py >= cvY1) continue;
            unsigned int bits = g[row];
            for (int col = 0; col < GUI_FONT_W && bits; col++, bits >>= 3) {
                int a = bits & 7, px = x + col;
                if (!a || px < 0 || px >= cvW) continue;
                uint16_t& d = cv[py * cvStride + px];
                d = a >= GUI_FONT_LEVELS ? c : mix565(d, c, a * 255 / GUI_FONT_LEVELS);
            }
        }
    }
}

static int textWidth(const std::string& s) { return (int)s.size() * CHAR_W; }

// Shorten to fit maxW pixels: "long name..." (or "...end" when keepEnd)
static std::string fitText(const std::string& s, int maxW, bool keepEnd = false)
{
    int maxChars = maxW / CHAR_W;
    if ((int)s.size() <= maxChars) return s;
    if (maxChars <= 3) return s.substr(0, std::max(maxChars, 0));
    if (keepEnd) return "..." + s.substr(s.size() - (maxChars - 3));
    return s.substr(0, maxChars - 3) + "...";
}

static void window(int x, int y, int w, int h, const std::string& title)
{
    fill(x, y, w, h, C_FACE);
    bevel(x, y, w, h, true);
    fill(x + 2, y + 2, w - 4, 10, C_TITLE);
    text(x + 4, y + 3, fitText(title, w - 8), C_WHITE);
}

static bool inside(int px, int py, int x, int y, int w, int h)
{
    return px >= x && px < x + w && py >= y && py < y + h;
}

// Picture src (sw x sh RGB565) drawn at x, y, dw x dh picture pixels
// (nearest neighbour, at the canvas scale)
static void blit(int x, int y, int dw, int dh, const uint16_t* src, int sw, int sh)
{
    if (!src || dw <= 0 || dh <= 0) return;
    int x0 = std::max(x, 0), x1 = std::min(x + dw, cvW);
    int y0 = std::max(y, cvY0), y1 = std::min(y + dh, cvY1);
    if (x0 >= x1 || y0 >= y1) return;
    int dwS = dw * cvS, dhS = dh * cvS;
    for (int yy = y0 * cvS; yy < y1 * cvS; yy++) {
        int sy = (yy - y * cvS) * sh / dhS;
        const uint16_t* srow = src + sy * sw;
        uint16_t* row = cv + yy * cvStride;
        for (int xx = x0 * cvS; xx < x1 * cvS; xx++) {
            uint16_t c = srow[(xx - x * cvS) * sw / dwS];
            row[xx] = c == 0xF81F ? 0xF81E : c;   // 0xF81F: the desktop overlay's transparent colour
        }
    }
}

// Mouse pointer: 1 = black outline, 2 = white fill
static const char* const cursorShape[] = {
    "1",
    "11",
    "121",
    "1221",
    "12221",
    "122221",
    "1222221",
    "12222221",
    "122222221",
    "1222211111",
    "1221221",
    "121 1221",
    "11  1221",
    "1    1221",
    "     1221",
    "      11",
};

static void drawCursor(int x, int y)
{
    for (int r = 0; r < 16; r++)
        for (int c = 0; cursorShape[r][c]; c++) {
            char k = cursorShape[r][c];
            if (k == '1') pset(x + c, y + r, C_DARK);
            else if (k == '2') pset(x + c, y + r, C_WHITE);
        }
}

// ---------------------------------------------------------------- widgets
struct Button
{
    int x = 0, y = 0, w = 0, h = 0;
    std::string label;
    void set(int bx, int by, int bw, const std::string& l) { x = bx; y = by; w = bw; h = 13; label = l; }
    bool hit(int px, int py) const { return inside(px, py, x, y, w, h); }
    void draw(bool hot, bool down = false, uint16_t textColor = C_TEXT) const
    {
        fill(x, y, w, h, C_FACE);
        bevel(x, y, w, h, !down);
        std::string t = fitText(label, w - 4);
        text(x + (w - textWidth(t)) / 2 + (down ? 1 : 0), y + 3 + (down ? 1 : 0), t, textColor);
        if (hot && !down) hline(x + 3, y + h - 3, w - 6, C_SHADOW);
    }
};

// Keyboard focus marker around a widget
static void focusRect(const Button& b)
{
    hline(b.x - 1, b.y - 1, b.w + 2, C_TITLE);
    hline(b.x - 1, b.y + b.h, b.w + 2, C_TITLE);
    vline(b.x - 1, b.y - 1, b.h + 2, C_TITLE);
    vline(b.x + b.w, b.y - 1, b.h + 2, C_TITLE);
}

// A scrolling list with a scroll bar on the right
struct ListBox
{
    int x = 0, y = 0, w = 0, h = 0;
    int count = 0, sel = 0, scroll = 0;
    bool dragging = false;
    int dragOffset = 0;

    static const int SB_W = 9;
    int rows() const { return std::max(1, (h - 4) / LINE_H); }
    int maxScroll() const { return std::max(0, count - rows()); }
    // Keep sel and scroll in range, without moving the view (the wheel and
    // the scroll bar may leave the selection out of sight)
    void bound()
    {
        if (count <= 0) { sel = 0; scroll = 0; return; }
        sel = std::max(0, std::min(sel, count - 1));
        scroll = std::max(0, std::min(scroll, maxScroll()));
    }
    // After the selection moved (keys, jump to letter): bring it into view
    void clamp()
    {
        bound();
        if (count <= 0) return;
        if (sel < scroll) scroll = sel;
        if (sel >= scroll + rows()) scroll = sel - rows() + 1;
        scroll = std::max(0, std::min(scroll, maxScroll()));
    }
    // Scroll bar thumb (in pixels, along the track)
    void thumb(int& ty, int& th) const
    {
        int track = h - 2;
        if (count <= rows()) { ty = y + 1; th = track; return; }
        th = std::max(8, track * rows() / count);
        ty = y + 1 + (track - th) * scroll / std::max(1, maxScroll());
    }

    template <class LabelFn>
    void draw(LabelFn label) const
    {
        fill(x, y, w, h, C_WHITE);
        bevel(x, y, w, h, false);
        int tw = w - SB_W - 4;
        for (int r = 0; r < rows(); r++) {
            int i = scroll + r;
            if (i >= count) break;
            int ry = y + 2 + r * LINE_H;
            uint16_t color = C_TEXT;
            std::string s = label(i, color);
            if (i == sel) {
                fill(x + 2, ry, tw, LINE_H, C_TITLE);
                color = C_WHITE;
            }
            text(x + 4, ry + 1, fitText(s, tw - 4), color);
        }
        // scroll bar
        int sx = x + w - SB_W - 1;
        fill(sx, y + 1, SB_W, h - 2, rgb(224, 224, 224));
        int ty, th;
        thumb(ty, th);
        fill(sx, ty, SB_W, th, C_FACE);
        bevel(sx, ty, SB_W, th, true);
    }

    // Index of the row at (px, py), or -1
    int rowAt(int px, int py) const
    {
        if (!inside(px, py, x + 2, y + 2, w - SB_W - 4, rows() * LINE_H)) return -1;
        int i = scroll + (py - y - 2) / LINE_H;
        return i < count ? i : -1;
    }

    // Mouse down: returns true when it was on the list (row selection is
    // left to the caller through rowAt)
    bool mouseDown(int px, int py)
    {
        int sx = x + w - SB_W - 1;
        if (inside(px, py, sx, y, SB_W, h)) {
            int ty, th;
            thumb(ty, th);
            if (py < ty) scroll = std::max(0, scroll - rows());
            else if (py >= ty + th) scroll = std::min(maxScroll(), scroll + rows());
            else { dragging = true; dragOffset = py - ty; }
            return true;
        }
        return inside(px, py, x, y, w, h);
    }
    void mouseMove(int py)
    {
        if (!dragging) return;
        int track = h - 2, ty, th;
        thumb(ty, th);
        int span = track - th;
        if (span <= 0) return;
        int pos = py - dragOffset - (y + 1);
        scroll = std::max(0, std::min(maxScroll(), (pos * maxScroll() + span / 2) / span));
    }
    void wheel(int d) { scroll = std::max(0, std::min(maxScroll(), scroll - d * 3)); }

    // Navigation keys; returns true when it was one
    bool key(int sc)
    {
        switch (sc) {
            case SDL_SCANCODE_UP: sel--; break;
            case SDL_SCANCODE_DOWN: sel++; break;
            case SDL_SCANCODE_PAGEUP: sel -= rows() - 1; break;
            case SDL_SCANCODE_PAGEDOWN: sel += rows() - 1; break;
            case SDL_SCANCODE_HOME: sel = 0; break;
            case SDL_SCANCODE_END: sel = count - 1; break;
            default: return false;
        }
        clamp();
        return true;
    }
};

// ---------------------------------------------------------------- dialogs
enum class DialogResult { Keep, Close, CloseGui };

class GuiDialog
{
public:
    GuiDialog(Gui& g, const std::string& t, int width, int height)
        : gui(g), title(t), w(width), h(height) {}
    virtual ~GuiDialog() {}
    virtual void draw(uint32_t now) = 0;
    virtual DialogResult handle(const GuiEvent& e, uint32_t now) = 0;
    // Covers the whole picture, no menu bar (the rewind menu)
    virtual bool fullScreen() const { return false; }

protected:
    Gui& gui;
    std::string title;
    int x = 0, y = 0, w, h;
    // Center in the visible part of the picture, below the menu bar
    void place()
    {
        int top = gui.top + BAR_H, bottom = gui.bottom;
        h = std::min(h, bottom - top - 2);
        x = (gui.width - w) / 2;
        y = top + std::max(0, (bottom - top - h) / 2);
    }
    int mx() const { return gui.mouseX; }
    int my() const { return gui.mouseY; }
    // visible part of the picture
    int guiTop() const { return gui.top; }
    int guiBottom() const { return gui.bottom; }
    int guiWidth() const { return gui.width; }
};

// --- message box
class MessageDialog : public GuiDialog
{
public:
    MessageDialog(Gui& g, const std::string& t, const std::string& msg) : GuiDialog(g, t, 200, 60)
    {
        // word wrap
        int maxChars = (w - 12) / CHAR_W;
        std::string line, word;
        auto flush = [&]() { if (!line.empty()) lines.push_back(line); line.clear(); };
        for (size_t i = 0; i <= msg.size(); i++) {
            char c = i < msg.size() ? msg[i] : ' ';
            if (c == ' ' || c == '\n') {
                if ((int)(line.size() + word.size() + 1) > maxChars) flush();
                if (!word.empty()) line += (line.empty() ? "" : " ") + word;
                word.clear();
                if (c == '\n') flush();
            } else {
                word += c;
            }
        }
        flush();
        h = 36 + (int)lines.size() * LINE_H;
    }
    void draw(uint32_t) override
    {
        place();
        window(x, y, w, h, title);
        for (size_t i = 0; i < lines.size(); i++) text(x + 6, y + 16 + (int)i * LINE_H, lines[i], C_TEXT);
        ok.set(x + (w - 50) / 2, y + h - 17, 50, "OK");
        ok.draw(ok.hit(mx(), my()));
    }
    DialogResult handle(const GuiEvent& e, uint32_t) override
    {
        if (e.type == GuiEvent::KeyDown &&
            (e.scancode == SDL_SCANCODE_ESCAPE || e.scancode == SDL_SCANCODE_RETURN || e.scancode == SDL_SCANCODE_SPACE))
            return DialogResult::Close;
        if (e.type == GuiEvent::MouseDown && ok.hit(e.x, e.y)) return DialogResult::Close;
        return DialogResult::Keep;
    }

private:
    std::vector<std::string> lines;
    Button ok;
};

// --- display mode
class VideoDialog : public GuiDialog
{
public:
    VideoDialog(Gui& g) : GuiDialog(g, "Display Mode", 180, 170)
    {
        list.count = gui.host.videoModeCount();
        current = gui.host.currentVideoMode();
        list.sel = std::max(0, current);
    }
    void draw(uint32_t) override
    {
        place();
        window(x, y, w, h, title);
        list.x = x + 4; list.y = y + 15; list.w = w - 8; list.h = h - 15 - 20;
        list.count = gui.host.videoModeCount();
        // the current mode in view when the dialog opens; after that the
        // view stays where the user scrolls it
        if (firstDraw) { list.clamp(); firstDraw = false; } else list.bound();
        list.draw([&](int i, uint16_t& color) {
            if (i == current) color = C_ACCENT;
            return (i == current ? "* " : "  ") + gui.host.videoModeName(i);
        });
        okBtn.set(x + w - 112, y + h - 17, 52, "OK");
        cancelBtn.set(x + w - 56, y + h - 17, 52, "Cancel");
        okBtn.draw(okBtn.hit(mx(), my()));
        cancelBtn.draw(cancelBtn.hit(mx(), my()));
    }
    DialogResult handle(const GuiEvent& e, uint32_t now) override
    {
        switch (e.type) {
            case GuiEvent::MouseDown:
                if (e.button != 1) break;
                if (okBtn.hit(e.x, e.y)) return apply();
                if (cancelBtn.hit(e.x, e.y)) return DialogResult::Close;
                if (list.mouseDown(e.x, e.y)) {
                    int r = list.rowAt(e.x, e.y);
                    if (r >= 0) {
                        bool dbl = (r == lastRow && now - lastTime < 450);
                        list.sel = r; lastRow = r; lastTime = now;
                        if (dbl) return apply();
                    }
                }
                break;
            case GuiEvent::MouseUp: list.dragging = false; break;
            case GuiEvent::MouseMove: list.mouseMove(e.y); break;
            case GuiEvent::MouseWheel: list.wheel(e.wheel); break;
            case GuiEvent::KeyDown:
                if (e.scancode == SDL_SCANCODE_ESCAPE) return DialogResult::Close;
                if (e.scancode == SDL_SCANCODE_RETURN || e.scancode == SDL_SCANCODE_KP_ENTER) return apply();
                list.key(e.scancode);
                break;
            default: break;
        }
        return DialogResult::Keep;
    }

private:
    ListBox list;
    Button okBtn, cancelBtn;
    bool firstDraw = true;
    int current, lastRow = -1;
    uint32_t lastTime = 0;
    DialogResult apply()
    {
        if (list.sel != current && !gui.host.setVideoMode(list.sel)) {
            std::string why = gui.host.videoError();
            gui.showMessage("Error", "Couldn't switch to " + gui.host.videoModeName(list.sel) + "." +
                                     (why.empty() ? "" : " (" + why + ")"));
            return DialogResult::Keep;
        }
        return DialogResult::Close;
    }
};

// --- input configuration
class InputDialog : public GuiDialog
{
public:
    InputDialog(Gui& g, int p)
        : GuiDialog(g, "Player " + std::to_string(p + 1) + " Controls", 236, 228), player(p)
    {
        saved = gui.host.input().player[p];
    }

    void draw(uint32_t now) override
    {
        place();
        window(x, y, w, h, title);
        InputConfig& in = gui.host.input();
        PlayerInput& pi = in.player[player];

        text(x + 6, y + 17, "Joystick:", C_TEXT);
        std::string jn;
        if (pi.joystick < 0) jn = "None";
        else {
            jn = std::to_string(pi.joystick + 1) + ": ";
            std::string name = in.joystickName(pi.joystick);
            jn += name.empty() ? "(not connected)" : name;
        }
        joyBtn.set(x + 64, y + 14, w - 70, jn);
        joyBtn.draw(joyBtn.hit(mx(), my()));

        int ty = y + 29;
        text(x + 6, ty, "Button", C_GRAY);
        text(x + 56, ty, "Key", C_GRAY);
        text(x + 158, ty, "Joystick", C_GRAY);
        bool blink = (now / 400) % 2 == 0;
        for (int b = 0; b < rows(); b++) {
            int nb = rowBinding(b);
            int ry = ty + 10 + b * 13;
            text(x + 6, ry + 3, InputConfig::buttonName(nb), C_TEXT);

            std::string k = (captureKey == nb) ? (blink ? "Press a key" : "") : InputConfig::keyName(pi.key[nb]);
            keyBtn[nb].set(x + 50, ry, 100, k);
            keyBtn[nb].draw(keyBtn[nb].hit(mx(), my()), captureKey == nb);

            std::string j;
            if (captureJoy == nb) j = blink ? "Press button" : "";
            else if (pi.joyButton[nb] >= 0) j = "Button " + std::to_string(pi.joyButton[nb]);
            else j = (nb >= 4 && nb < NES_BUTTONS) ? "Stick/hat" : "(none)";
            joyCell[nb].set(x + 152, ry, w - 158, j);
            joyCell[nb].draw(joyCell[nb].hit(mx(), my()), captureJoy == nb);
        }
        int sy = ty + 10 + ROWS * 13;
        if (PAGES > 1) {
            // SNES games: the pad on one page, turbo and rewind on the other
            moreBtn.set(x + 6, sy, 72, page == 0 ? "More..." : "Pad buttons");
            moreBtn.draw(moreBtn.hit(mx(), my()));
        }
        if (onRatePage()) {
            int rx = PAGES > 1 ? x + 84 : x + 6;
            text(rx, sy + 3, PAGES > 1 ? "Turbo:" : "Turbo speed:", C_TEXT);
            rateBtn.set(rx + (PAGES > 1 ? 38 : 78), sy, 50, InputConfig::turboRateName(pi.turboRate));
            rateBtn.draw(rateBtn.hit(mx(), my()));
        }
        int by = y + h - 17;
        defaultsBtn.set(x + 6, by, 60, "Defaults");
        okBtn.set(x + w - 112, by, 52, "OK");
        cancelBtn.set(x + w - 56, by, 52, "Cancel");
        defaultsBtn.draw(defaultsBtn.hit(mx(), my()));
        okBtn.draw(okBtn.hit(mx(), my()));
        cancelBtn.draw(cancelBtn.hit(mx(), my()));
        if (PAGES == 1 || !onRatePage()) text(x + 140 + (PAGES > 1 ? 32 : 0), sy + 3, "Del clears", C_GRAY);
        if (const Button* f = focused()) focusRect(*f);
    }

    DialogResult handle(const GuiEvent& e, uint32_t) override
    {
        InputConfig& in = gui.host.input();
        PlayerInput& pi = in.player[player];

        if (captureKey >= 0 && e.type == GuiEvent::KeyDown) {
            if (e.scancode != SDL_SCANCODE_ESCAPE) pi.key[captureKey] = e.scancode;
            captureKey = -1;
            return DialogResult::Keep;
        }
        if (captureJoy >= 0) {
            if (e.type == GuiEvent::KeyDown) {          // Esc (or any key) cancels
                captureJoy = -1;
                return DialogResult::Keep;
            }
            if (e.type == GuiEvent::JoyButton) {
                if (pi.joystick < 0) pi.joystick = e.joystick;
                if (e.joystick == pi.joystick) {
                    pi.joyButton[captureJoy] = e.button;
                    captureJoy = -1;
                }
                return DialogResult::Keep;
            }
        }

        switch (e.type) {
            case GuiEvent::MouseDown: {
                captureKey = captureJoy = -1;
                if (joyBtn.hit(e.x, e.y)) {
                    // cycle None, 1, 2, ... (up to the joysticks present, at least 2,
                    // and at least this player's number)
                    int n = std::max(std::max(2, player + 1), in.joystickCount());
                    pi.joystick = (pi.joystick + 2) % (n + 1) - 1;
                    break;
                }
                if (onRatePage() && rateBtn.hit(e.x, e.y)) { nextRate(pi); break; }
                if (PAGES > 1 && moreBtn.hit(e.x, e.y)) { page = (page + 1) % PAGES; break; }
                for (int r = 0; r < rows(); r++) {
                    int b = rowBinding(r);
                    if (keyBtn[b].hit(e.x, e.y)) {
                        if (e.button == 3) pi.key[b] = 0; else captureKey = b;
                        return DialogResult::Keep;
                    }
                    if (joyCell[b].hit(e.x, e.y)) {
                        if (e.button == 3) pi.joyButton[b] = -1; else captureJoy = b;
                        return DialogResult::Keep;
                    }
                }
                if (e.button != 1) break;
                if (defaultsBtn.hit(e.x, e.y)) { in.setDefaults(player); break; }
                if (okBtn.hit(e.x, e.y)) { gui.host.inputChanged(); return DialogResult::Close; }
                if (cancelBtn.hit(e.x, e.y)) { pi = saved; return DialogResult::Close; }
                break;
            }
            case GuiEvent::KeyDown: {
                // Keyboard use: arrows move the focus, Enter/Space activates,
                // Delete/Backspace clears a binding, Esc cancels
                int rateCols = PAGES > 1 ? (onRatePage() ? 2 : 1) : 1;
                int cols = focusRow == 0 ? 1 : focusRow == RATE_ROW ? rateCols : (focusRow < RATE_ROW ? 2 : 3);
                switch (e.scancode) {
                    case SDL_SCANCODE_ESCAPE: pi = saved; return DialogResult::Close;
                    case SDL_SCANCODE_UP:
                        focusRow = std::max(0, focusRow - 1);
                        if (focusRow > rows() && focusRow <= ROWS) focusRow = rows();   // past a short page's rows
                        break;
                    case SDL_SCANCODE_DOWN:
                        focusRow = std::min(RATE_ROW + 1, focusRow + 1);
                        if (focusRow > rows() && focusRow <= ROWS) focusRow = RATE_ROW;
                        break;
                    case SDL_SCANCODE_LEFT: focusCol = std::max(0, std::min(focusCol, cols - 1) - 1); break;
                    case SDL_SCANCODE_RIGHT: focusCol = std::min(cols - 1, focusCol + 1); break;
                    case SDL_SCANCODE_DELETE:
                    case SDL_SCANCODE_BACKSPACE:
                        if (focusRow >= 1 && focusRow <= rows()) {
                            int nb = rowBinding(focusRow - 1);
                            if (focusCol == 0) pi.key[nb] = 0; else pi.joyButton[nb] = -1;
                        }
                        break;
                    case SDL_SCANCODE_RETURN:
                    case SDL_SCANCODE_KP_ENTER:
                    case SDL_SCANCODE_SPACE:
                        if (focusRow == 0) {
                            int n = std::max(std::max(2, player + 1), in.joystickCount());
                            pi.joystick = (pi.joystick + 2) % (n + 1) - 1;
                        } else if (focusRow <= ROWS) {
                            int nb = rowBinding(focusRow - 1);
                            if (nb < 0) break;
                            if (std::min(focusCol, 1) == 0) captureKey = nb; else captureJoy = nb;
                        } else if (focusRow == RATE_ROW) {
                            if (PAGES > 1 && std::min(focusCol, 1) == 0) page = (page + 1) % PAGES;
                            else if (onRatePage()) nextRate(pi);
                        } else {
                            int c = std::min(focusCol, 2);
                            if (c == 0) in.setDefaults(player);
                            else if (c == 1) { gui.host.inputChanged(); return DialogResult::Close; }
                            else { pi = saved; return DialogResult::Close; }
                        }
                        break;
                    default: break;
                }
                break;
            }
            default: break;
        }
        return DialogResult::Keep;
    }

private:
    // rows in the usual order: directions, then Select, Start, B, A, Turbo B,
    // Turbo A, then the rewind buttons. SNES games: two pages, the pad's twelve
    // buttons (directions, Select, Start, B, A, Y, X, L, R), then turbo and
    // rewind.
#ifdef SNES2CPP
    enum { PAGES = 2, ROWS = 12 };
    int rowBinding(int r) const
    {
        static const int pad[12] = { 4, 5, 6, 7, 2, 3, 1, 0, PAD_Y, PAD_X, PAD_L, PAD_R };
        static const int more[4] = { TURBO_B, TURBO_A, REWIND_MENU, REWIND_QUICK };
        if (page == 0) return pad[r];
        return r < 4 ? more[r] : -1;
    }
    int rows() const { return page == 0 ? 12 : 4; }
    bool onRatePage() const { return page == 1; }
#else
    enum { PAGES = 1, ROWS = 12 };
    int rowBinding(int r) const
    {
        static const int order[12] = { 4, 5, 6, 7, 2, 3, 1, 0, TURBO_B, TURBO_A, REWIND_MENU, REWIND_QUICK };
        return order[r];
    }
    int rows() const { return 12; }
    bool onRatePage() const { return true; }
#endif
    int page = 0;
    enum { RATE_ROW = ROWS + 1 };
    static void nextRate(PlayerInput& pi)
    {
        pi.turboRate = pi.turboRate >= TURBO_RATE_MAX ? TURBO_RATE_MIN : pi.turboRate + 1;
    }
    int player;
    PlayerInput saved;
    int captureKey = -1, captureJoy = -1;
    // keyboard focus: row 0 joystick, 1-12 the buttons (col 0 key, 1 joystick),
    // 13 turbo speed, 14 Defaults / OK / Cancel
    int focusRow = 1, focusCol = 0;
    const Button* focused() const
    {
        if (focusRow == 0) return &joyBtn;
        if (focusRow <= ROWS) {
            int nb = rowBinding(focusRow - 1);
            if (nb < 0) return nullptr;
            return std::min(focusCol, 1) == 0 ? &keyBtn[nb] : &joyCell[nb];
        }
        if (focusRow == RATE_ROW) {
            if (PAGES > 1 && (std::min(focusCol, 1) == 0 || !onRatePage())) return &moreBtn;
            return &rateBtn;
        }
        int c = std::min(focusCol, 2);
        return c == 0 ? &defaultsBtn : (c == 1 ? &okBtn : &cancelBtn);
    }
    Button joyBtn, keyBtn[INPUT_BINDINGS], joyCell[INPUT_BINDINGS], rateBtn, moreBtn, defaultsBtn, okBtn, cancelBtn;
};

// --- rewind: pick a snapshot to go back to (Switch Online style)
class RewindDialog : public GuiDialog
{
public:
    RewindDialog(Gui& g) : GuiDialog(g, "Rewind", 256, 240)
    {
        size_t n = gui.host.rewindCount();
        sel = n > 0 ? (int)n - 1 : 0;   // the newest snapshot
    }
    bool fullScreen() const override { return true; }

    static std::string ageText(int secs)
    {
        if (secs <= 0) return "Just now";
        char b[24];
        if (secs < 60) snprintf(b, sizeof(b), "%ds ago", secs);
        else snprintf(b, sizeof(b), "%d:%02d ago", secs / 60, secs % 60);
        return b;
    }

    void draw(uint32_t) override
    {
        GuiHost& h = gui.host;
        int items = (int)h.rewindCount() + 1;   // + now
        sel = std::max(0, std::min(sel, items - 1));
        int top = guiTop(), bottom = guiBottom(), W = guiWidth(), H = bottom - top;
        static const uint16_t BG = rgb(20, 20, 32), HI = rgb(255, 200, 0), DIM = rgb(150, 150, 170);

        fill(0, top, W, H, BG);
        fill(0, top, W, 12, C_TITLE);
        text(4, top + 2, "Rewind", C_WHITE);
        std::string cnt = std::to_string(items - 1) + " points";
        text(W - 4 - textWidth(cnt), top + 2, cnt, DIM);

        // Big preview of the one chosen
        int ph = std::max(60, std::min(120, H - 100));
        int pw = ph * 16 / 15;
        // the rest: preview, label, strip, timeline, hints; spare room above and below
        int content = ph + 4 + 12 + TH + 5 + 9 + 10;
        int y = top + 16 + std::max(0, (H - 16 - content) / 2);
        int px = (W - pw) / 2;
        fill(px - 2, y - 2, pw + 4, ph + 4, HI);
        blit(px, y, pw, ph, h.rewindThumb(sel), 128, 120);
        y += ph + 4;
        std::string lbl = sel == items - 1 ? "Now" : ageText(h.rewindAge(sel));
        text((W - textWidth(lbl)) / 2, y, lbl, C_WHITE);
        y += 12;

        // Strip: five pictures, the chosen one in the middle
        stripY = y;
        for (int k = -2; k <= 2; k++) {
            int i = sel + k;
            int tx = slotX(k);
            if (i < 0 || i >= items) continue;
            uint16_t frame = k == 0 ? HI : rgb(90, 90, 110);
            int b = k == 0 ? 2 : 1;
            fill(tx - b, y - b, TW + 2 * b, TH + 2 * b, frame);
            blit(tx, y, TW, TH, h.rewindThumb(i), 128, 120);
            if (i == items - 1) {
                fill(tx, y + TH - 9, TW, 9, rgb(0, 0, 0));
                text(tx + (TW - textWidth("Now")) / 2, y + TH - 9, "Now", C_WHITE);
            }
        }
        // Arrows when there is more that way
        if (sel - 2 > 0) text(0, y + TH / 2 - 4, "<", HI);
        if (sel + 2 < items - 1) text(W - CHAR_W, y + TH / 2 - 4, ">", HI);
        y += TH + 5;

        // Timeline: a tick for each snapshot, oldest on the left
        int lx = 8, lw = W - 16;
        hline(lx, y + 2, lw, rgb(70, 70, 90));
        int oldest = items > 1 ? h.rewindAge(0) : 0;
        // (a tick every 10 seconds when they'd run together)
        auto posOf = [&](int age) { return lx + (oldest > 0 ? (int)((long)(oldest - age) * (lw - 1) / oldest) : lw - 1); };
        bool sparse = items * 4 > lw;
        for (int i = 0; i < items; i++) {
            int age = i == items - 1 ? 0 : h.rewindAge(i);
            if (!sparse || age % 10 == 0) vline(posOf(age), y + 1, 3, DIM);
        }
        fill(posOf(sel == items - 1 ? 0 : h.rewindAge(sel)) - 1, y, 3, 5, HI);
        y += 9;

        const char* hint = "<> 1s  ^v 10s  A Go back  B Cancel";
        text((W - textWidth(hint)) / 2, std::min(y, bottom - 10), hint, DIM);
    }

    DialogResult handle(const GuiEvent& e, uint32_t) override
    {
        GuiHost& h = gui.host;
        int items = (int)h.rewindCount() + 1;
        auto pick = [&]() { h.rewindTo((size_t)sel); return DialogResult::CloseGui; };
        switch (e.type) {
            case GuiEvent::KeyDown: {
                // the arrows, Enter/Esc, and the player's own A, B and rewind keys
                const InputConfig& in = h.input();
                auto is = [&](int binding) {
                    return e.scancode == in.player[0].key[binding] || e.scancode == in.player[1].key[binding];
                };
                if (e.scancode == SDL_SCANCODE_LEFT || is(6)) { sel = std::max(0, sel - 1); break; }
                if (e.scancode == SDL_SCANCODE_RIGHT || is(7)) { sel = std::min(items - 1, sel + 1); break; }
                if (e.scancode == SDL_SCANCODE_UP || e.scancode == SDL_SCANCODE_PAGEUP || is(4)) { sel = std::max(0, sel - 10); break; }
                if (e.scancode == SDL_SCANCODE_DOWN || e.scancode == SDL_SCANCODE_PAGEDOWN || is(5)) { sel = std::min(items - 1, sel + 10); break; }
                if (e.repeat) break;   // holding the key that opened it doesn't close it
                if (e.scancode == SDL_SCANCODE_HOME) { sel = 0; break; }
                if (e.scancode == SDL_SCANCODE_END) { sel = items - 1; break; }
                if (e.scancode == SDL_SCANCODE_RETURN || e.scancode == SDL_SCANCODE_KP_ENTER ||
                    e.scancode == SDL_SCANCODE_SPACE || is(0))
                    return pick();
                if (e.scancode == SDL_SCANCODE_ESCAPE || is(1) || is(REWIND_MENU))
                    return DialogResult::CloseGui;
                break;
            }
            case GuiEvent::MouseWheel:
                sel = std::max(0, std::min(items - 1, sel - e.wheel));
                break;
            case GuiEvent::MouseDown:
                if (e.button == 3) return DialogResult::CloseGui;
                if (e.button == 1 && e.y >= stripY && e.y < stripY + TH) {
                    for (int k = -2; k <= 2; k++) {
                        int tx = slotX(k), i = sel + k;
                        if (i < 0 || i >= items || e.x < tx || e.x >= tx + TW) continue;
                        if (k == 0) return pick();   // click the chosen one again: go
                        sel = i;
                    }
                } else if (e.button == 1 && e.y > guiTop() + 12 && e.y < stripY - 12) {
                    return pick();   // the big picture
                }
                break;
            default: break;
        }
        return DialogResult::Keep;
    }

private:
    enum { TW = 44, TH = 41, GAP = 6 };
    static int slotX(int k) { return 6 + (k + 2) * (TW + GAP); }
    int sel = 0;
    int stripY = 0;
};

// --- save/load state: the four slots with their pictures and when they were saved
static std::string savedAtText(long long t)
{
    time_t tt = (time_t)t, now = time(nullptr), yest = now - 24 * 3600;
    struct tm when = *localtime(&tt), today = *localtime(&now), yesterday = *localtime(&yest);
    char clock[16], date[24];
    int hour = when.tm_hour % 12;
    snprintf(clock, sizeof(clock), "%d:%02d %s", hour ? hour : 12, when.tm_min, when.tm_hour < 12 ? "AM" : "PM");
    static const char* const months[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                            "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    const char* mon = months[(when.tm_mon % 12 + 12) % 12];
    if (when.tm_year == today.tm_year && when.tm_yday == today.tm_yday) return std::string("Today ") + clock;
    if (when.tm_year == yesterday.tm_year && when.tm_yday == yesterday.tm_yday) return std::string("Yesterday ") + clock;
    if (when.tm_year == today.tm_year) snprintf(date, sizeof(date), "%s %d %s", mon, when.tm_mday, clock);
    else snprintf(date, sizeof(date), "%s %d %d", mon, when.tm_mday, when.tm_year + 1900);
    return date;
}

class StateSlotsDialog : public GuiDialog
{
public:
    StateSlotsDialog(Gui& g, bool save) : GuiDialog(g, save ? "Save State" : "Load State", 248, 216), saving(save)
    {
        gui.host.refreshStateInfo();
        // Loading: the newest save. Saving: the first empty slot, else the oldest.
        long long best = 0;
        for (int s = 1; s <= 4; s++) {
            long long t = gui.host.stateSavedAt(s);
            if (saving) {
                if (!t) { cur = s; break; }
                if (s == 1 || t < best) { best = t; cur = s; }
            } else if (t > best) { best = t; cur = s; }
        }
    }

    void draw(uint32_t) override
    {
        // pictures as big as the visible lines allow (MS-DOS shows 200)
        int avail = guiBottom() - guiTop() - BAR_H - 2;
        th = std::max(40, std::min(80, (avail - 16 - 12 - 2 * 16) / 2));
        tw = th * 16 / 15;
        h = 16 + 2 * (th + 16) + 12;
        place();
        window(x, y, w, h, title);
        int cw = (w - 18) / 2;
        for (int s = 1; s <= 4; s++) {
            int cx, cy;
            cell(s, cx, cy);
            long long t = gui.host.stateSavedAt(s);
            bool sel = s == cur, usable = saving || t;
            fill(cx, cy, cw, th + 15, sel ? C_TITLE : C_FACE);
            int px = cx + (cw - tw) / 2, py = cy + 2;
            bevel(px - 1, py - 1, tw + 2, th + 2, false);
            const uint16_t* pic = t ? gui.host.stateThumb(s) : nullptr;
            if (pic) blit(px, py, tw, th, pic, 128, 120);
            else {
                fill(px, py, tw, th, rgb(48, 48, 64));
                const char* e = t ? "No picture" : "Empty";
                text(px + (tw - textWidth(e)) / 2, py + th / 2 - 4, e, rgb(160, 160, 176));
            }
            // slot number in the corner
            fill(px, py, 9, 10, sel ? C_ACCENT : C_TITLE);
            text(px + 2, py + 1, std::to_string(s), C_WHITE);
            std::string when = t ? savedAtText(t) : "Empty";
            text(cx + (cw - textWidth(when)) / 2, py + th + 2, fitText(when, cw - 2),
                 sel ? C_WHITE : (usable ? C_TEXT : C_GRAY));
        }
        const char* hint = saving ? "Arrows/1-4, Enter: save  Esc: back" : "Arrows/1-4, Enter: load  Esc: back";
        text(x + (w - textWidth(hint)) / 2, y + h - 11, hint, C_GRAY);
    }

    DialogResult handle(const GuiEvent& e, uint32_t) override
    {
        switch (e.type) {
            case GuiEvent::KeyDown:
                switch (e.scancode) {
                    case SDL_SCANCODE_ESCAPE: return DialogResult::Close;
                    case SDL_SCANCODE_LEFT: if (cur == 2 || cur == 4) cur--; break;
                    case SDL_SCANCODE_RIGHT: if (cur == 1 || cur == 3) cur++; break;
                    case SDL_SCANCODE_UP: if (cur > 2) cur -= 2; break;
                    case SDL_SCANCODE_DOWN: if (cur < 3) cur += 2; break;
                    case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: case SDL_SCANCODE_SPACE:
                        return choose(cur);
                    case SDL_SCANCODE_1: case SDL_SCANCODE_2: case SDL_SCANCODE_3: case SDL_SCANCODE_4:
                        return choose(e.scancode - SDL_SCANCODE_1 + 1);
                    default: break;
                }
                break;
            case GuiEvent::MouseMove:
                if (int s = slotAt(e.x, e.y)) cur = s;
                break;
            case GuiEvent::MouseDown:
                if (e.button == 3) return DialogResult::Close;
                if (int s = slotAt(e.x, e.y)) return choose(s);
                break;
            default: break;
        }
        return DialogResult::Keep;
    }

private:
    bool saving;
    int cur = 1;
    int tw = 85, th = 80;
    void cell(int s, int& cx, int& cy) const
    {
        int cw = (w - 18) / 2;
        cx = x + 6 + ((s - 1) % 2) * (cw + 6);
        cy = y + 15 + ((s - 1) / 2) * (th + 16);
    }
    int slotAt(int px, int py) const
    {
        int cw = (w - 18) / 2;
        for (int s = 1; s <= 4; s++) {
            int cx, cy;
            cell(s, cx, cy);
            if (inside(px, py, cx, cy, cw, th + 15)) return s;
        }
        return 0;
    }
    DialogResult choose(int s)
    {
        cur = s;
        if (!saving && !gui.host.stateSavedAt(s)) return DialogResult::Keep;   // empty: nothing to load
        gui.host.useStateSlot(s, saving);
        return DialogResult::CloseGui;
    }
};

// --- about / keys
class AboutDialog : public GuiDialog
{
public:
    AboutDialog(Gui& g) : GuiDialog(g, "About", 232, 200) {}
    void draw(uint32_t) override
    {
        place();
        window(x, y, w, h, title);
        const std::string name = gui.host.gameTitle();
        const char* const lines[] = {
            name.c_str(),
#ifdef SNES2CPP
            "Converted to C++ by nes2cpp (snes2cpp)",
#else
            "Converted to C++ by nes2cpp",
#endif
            "",
            "Esc         Menus (pauses game)",
            "Ctrl+R      Reset",
            "Ctrl+P      Pause",
            "Ctrl+= -  M Volume up/down, mute",
            "F5-F8       Save state (Ctrl: load)",
#ifdef SNES2CPP
            "Backspace   Rewind menu (hold L+R)",
            "\\           Back 5 seconds",
#else
            "Backspace   Rewind menu (pad L1)",
            "\\           Back 5 seconds (pad R1)",
#endif
            "Tab (hold)  Fast forward (` slow)",
            "Alt+X       Exit",
#ifndef __DJGPP__
            "F11         Full screen",
#endif
            "F12         Screenshot (PNG)",
#ifdef SNES2CPP
            "F10         Statistics",
#endif
            "Controls: Input menu",
#ifndef SNES2CPP
            "Zapper: mouse (Input > Zapper)",
#endif
        };
        int ly = y + 16;
        for (const char* l : lines) { text(x + 8, ly, l, C_TEXT); ly += LINE_H; }
        ok.set(x + (w - 50) / 2, y + h - 17, 50, "OK");
        ok.draw(ok.hit(mx(), my()));
    }
    DialogResult handle(const GuiEvent& e, uint32_t) override
    {
        if (e.type == GuiEvent::KeyDown &&
            (e.scancode == SDL_SCANCODE_ESCAPE || e.scancode == SDL_SCANCODE_RETURN))
            return DialogResult::Close;
        if (e.type == GuiEvent::MouseDown && ok.hit(e.x, e.y)) return DialogResult::Close;
        return DialogResult::Keep;
    }

private:
    Button ok;
};

// ---------------------------------------------------------------- menus
enum MenuId {
    M_RESET = 1, M_PAUSE, M_EXIT, M_BGPAUSE, M_AUTORESUME, M_FFSPEED, M_SLOWMO,
    M_SAVEPICK, M_LOADPICK, M_SCREENSHOT,
    M_VIDEO, M_SCALE, M_SMOOTH, M_FILTER, M_OVERSCAN,   // (host.videoOption(id - M_SCALE))
    M_SPRLIMIT, M_FRAMESKIP, M_TURBO,
    M_INPUT1, M_INPUT2, M_INPUT3, M_INPUT4, M_ZAPPER, M_FOURSCORE, M_LRREWIND,
    M_VOLUP, M_VOLDOWN, M_MUTE,
    M_STATS,
    M_ABOUT
};

struct MenuItem { const char* label; const char* keys; int id; };   // label null: separator
struct Menu { const char* title; std::vector<MenuItem> items; };

static const std::vector<Menu>& menus()
{
    static const std::vector<Menu> m = {
        { "Game", { { "Reset", "Ctrl+R", M_RESET },
                    { "Pause", "Ctrl+P", M_PAUSE },
#ifndef __DJGPP__
                    { "Pause in Background", "", M_BGPAUSE },
#endif
                    { "Resume at Start", "", M_AUTORESUME },
                    { "Fast Forward (Tab)", "", M_FFSPEED },
                    { "Slow Motion (`)", "", M_SLOWMO },
#ifdef SNES2CPP
                    { "CPU Turbo", "", M_TURBO },
#endif
                    { nullptr, nullptr, 0 },
                    { "Save State...", "F5-F8", M_SAVEPICK },
                    { "Load State...", "Ctrl+F5-F8", M_LOADPICK },
                    { "Screenshot", "F12", M_SCREENSHOT },
                    { nullptr, nullptr, 0 },
                    { "Exit", "Alt+X", M_EXIT } } },
        { "Video", { { "Display Mode...", "", M_VIDEO },
#ifndef SNES2CPP
                     { "8 Sprites per Line", "", M_SPRLIMIT },
#else
                     { "Frame Skip", "", M_FRAMESKIP },
#endif
                     { nullptr, nullptr, 0 },
#ifndef __DJGPP__
                     { "Scaling", "", M_SCALE },
#endif
                     { "Overscan", "", M_OVERSCAN },
#ifndef __DJGPP__
                     { "Smoothing", "", M_SMOOTH },
                     { "Filter", "", M_FILTER },
#endif
                   } },
        { "Sound", { { "Volume Up", "Ctrl+=", M_VOLUP },
                     { "Volume Down", "Ctrl+-", M_VOLDOWN },
                     { nullptr, nullptr, 0 },
                     { "Mute", "Ctrl+M", M_MUTE } } },
#ifdef SNES2CPP
        { "Input", { { "Player 1...", "", M_INPUT1 }, { "Player 2...", "", M_INPUT2 },
                     { "Player 3...", "", M_INPUT3 }, { "Player 4...", "", M_INPUT4 },
                     { nullptr, nullptr, 0 },
                     { "Multitap (4 players)", "", M_FOURSCORE },
                     { "Hold L+R to Rewind", "", M_LRREWIND } } },
#else
        { "Input", { { "Player 1...", "", M_INPUT1 }, { "Player 2...", "", M_INPUT2 },
                     { "Player 3...", "", M_INPUT3 }, { "Player 4...", "", M_INPUT4 },
                     { nullptr, nullptr, 0 },
                     { "Zapper (mouse)", "", M_ZAPPER },
                     { "Four Score (4 players)", "", M_FOURSCORE } } },
#endif
#ifdef SNES2CPP
        { "Help", { { "About / Keys...", "", M_ABOUT },
                    { nullptr, nullptr, 0 },
                    { "Statistics (F10)", "", M_STATS } } },
#else
        { "Help", { { "About / Keys...", "", M_ABOUT } } },
#endif
    };
    return m;
}

static bool needsGame(int) { return false; }

// Right-hand column of a menu item
static const char* itemKeys(const MenuItem& it, GuiHost& host)
{
    if (it.id == M_PAUSE) return host.paused() ? "On" : "Ctrl+P";
    if (it.id >= M_SCALE && it.id <= M_OVERSCAN) {
        const char* v = host.videoOption(it.id - M_SCALE);
        return v ? v : "";
    }
    if (it.id == M_BGPAUSE) return host.pauseInBackground() ? "On" : "Off";
    if (it.id == M_LRREWIND) return host.lrRewind() ? "On" : "Off";
    if (it.id == M_STATS) return host.statsShown() > 0 ? "On" : "Off";
    if (it.id == M_SPRLIMIT) return host.spriteLimit() ? "On" : "Off";
    if (it.id == M_AUTORESUME) return host.autoResume() ? "On" : "Off";
    if (it.id == M_FRAMESKIP) {
        static char fs[12];
        int v = host.frameSkip();
        if (v < 0) return "Auto";
        if (v == 0) return "Off";
        std::snprintf(fs, sizeof(fs), "%d", v);
        return fs;
    }
    if (it.id == M_TURBO) {
        int v = host.cpuTurbo();
        return v == 2 ? "2x" : v == 3 ? "3x" : "Off";
    }
    if (it.id == M_SLOWMO) {
        int v = host.slowMotion();
        return v == 2 ? "1/2" : v == 4 ? "1/4" : "Off";
    }
    if (it.id == M_FFSPEED) {
        static char ff[16];
        int v = host.fastForwardSpeed();
        if (v <= 0) return "Max";
        std::snprintf(ff, sizeof(ff), "%dx", v);
        return ff;
    }
    if (it.id == M_VOLUP || it.id == M_VOLDOWN) {
        static char pct[8];
        std::snprintf(pct, sizeof(pct), "%d%%", host.volume());
        return it.id == M_VOLUP ? pct : it.keys;
    }
    if (it.id == M_MUTE) return host.muted() ? "On" : "Off";
    if (it.id == M_ZAPPER) {
        switch (host.zapperSetting()) {
            case 1: return "On";
            case 2: return "Off";
            default: return host.zapperActive() ? "Auto: on" : "Auto: off";
        }
    }
    if (it.id == M_FOURSCORE) {
        switch (host.fourScoreSetting()) {
            case 1: return "On";
            case 2: return "Off";
            default: return host.fourScoreActive() ? "Auto: on" : "Auto: off";
        }
    }
    return it.keys;
}

static int menuTitleX(int menu)
{
    int x = 4;
    for (int i = 0; i < menu; i++) x += textWidth(menus()[i].title) + 12;
    return x;
}

// ---------------------------------------------------------------- Gui
Gui::Gui(GuiHost& h) : host(h) {}
Gui::~Gui() {}

void Gui::open()
{
    barOpen = true;
    openMenu = -1;
    hotItem = -1;
}

void Gui::close()
{
    if (!host.gameLoaded()) return;   // nothing to go back to
    barOpen = false;
    openMenu = -1;
    dialog.reset();
}

void Gui::openRewind()
{
    open();
    dialog.reset(new RewindDialog(*this));
}

bool Gui::rewinding() const
{
    return barOpen && dialog && dialog->fullScreen();
}

void Gui::showMessage(const std::string& title, const std::string& text)
{
    // Shown on top of the current dialog; when it closes, that one comes back
    pendingMessage.reset(new MessageDialog(*this, title, text));
}

bool Gui::visible(uint32_t now) const
{
    return barOpen || dialog || pendingMessage || pausedLabel || !ffLabel.empty() || !slowLabel.empty() || toastShowing(now) ||
           !statsLines.empty() ||
           (mouseSeen && now - lastMouseMove < 2500);
}

// ---- Save/load state notice

static const uint32_t TOAST_MS = 2000;   // how long it stays up
static const uint32_t TOAST_SLIDE_MS = 150;

void Gui::showToast(const std::string& text, ToastKind kind, uint32_t now)
{
    toastText = text;
    toastKind = kind;
    toastStart = now;
    toastOn = true;
}

bool Gui::toastShowing(uint32_t now) const
{
    return toastOn && now - toastStart < TOAST_MS;
}

// 9x9 icons: floppy disk (save), arrow out of a tray (load), X (error), speaker (volume)
static const char* const toastIcons[5][9] = {
    { "#######..", "#.###.#.#", "#.###.#.#", "#.....#.#", "#########",
      "#.......#", "#.#####.#", "#.......#", "#########" },
    { "....#....", "...###...", "..#####..", "....#....", "....#....",
      "#...#...#", "#.......#", "#.......#", "#########" },
    { "#.......#", ".#.....#.", "..#...#..", "...#.#...", "....#....",
      "...#.#...", "..#...#..", ".#.....#.", "#.......#" },
    { "....#....", "...##..#.", "#####...#", "#####.#.#", "#####.#.#",
      "#####.#.#", "#####...#", "...##..#.", "....#...." },
    { "....#...#", "...##..##", "..###.###", ".########", "#########",
      ".########", "..###.###", "...##..##", "....#...#" },
};

void Gui::drawToast(uint32_t now)
{
    uint32_t age = now - toastStart;
    static const uint16_t colors[5] = { rgb(0, 112, 40), rgb(0, 72, 160), C_ACCENT, rgb(96, 64, 144),
                                        rgb(160, 96, 0) };
    uint16_t bg = colors[toastKind];

    int tw = textWidth(toastText);
    int w = tw + 9 + 3 * 4, h = 18;
    int x = (width - w) / 2;
    int y = top + (barOpen || (mouseSeen && now - lastMouseMove < 2500) ? BAR_H : 0) + 6;
    if (age < TOAST_SLIDE_MS) y -= (int)((TOAST_SLIDE_MS - age) * (h + 6) / TOAST_SLIDE_MS);

    fill(x, y, w, h, bg);
    bevel(x, y, w, h, true);

    const char* const* icon = toastIcons[toastKind];
    for (int r = 0; r < 9; r++)
        for (int c = 0; c < 9; c++)
            if (icon[r][c] == '#') pset(x + 4 + c, y + 3 + r, C_WHITE);
    text(x + 4 + 9 + 4, y + 4, toastText, C_WHITE);

    // Time bar: shrinks to nothing as the notice expires
    int barW = (w - 6) - (int)((uint64_t)(w - 6) * std::min(age, TOAST_MS) / TOAST_MS);
    hline(x + 3, y + h - 4, barW, C_WHITE);
}

void Gui::menuBox(int menu, int& x, int& y, int& w, int& h) const
{
    const Menu& m = menus()[menu];
    int labelW = 0, keysW = 0;
    for (const MenuItem& it : m.items) {
        if (!it.label) continue;
        labelW = std::max(labelW, textWidth(it.label));
        // settings shown on the right: room for the longest value
        const char* widest = (it.id == M_ZAPPER || it.id == M_FOURSCORE) ? "Auto: off" : it.id == M_VOLUP ? "100%" : (it.id == M_LRREWIND || it.id == M_STATS) ? "Off"
                           : (it.id >= M_SCALE && it.id <= M_OVERSCAN) ? "Sharp bilinear" : it.keys;
        keysW = std::max(keysW, textWidth(widest));
    }
    w = labelW + (keysW ? keysW + 18 : 0) + 16;
    h = 4;
    for (const MenuItem& it : m.items) h += it.label ? LINE_H + 1 : 5;
    x = menuTitleX(menu) - 2;
    if (x + w > width - 1) x = width - 1 - w;
    y = top + BAR_H;
}

int Gui::menuAt(int x, int y) const
{
    if (y < top || y >= top + BAR_H) return -1;
    for (size_t i = 0; i < menus().size(); i++) {
        int tx = menuTitleX((int)i) - 4;
        if (x >= tx && x < tx + textWidth(menus()[i].title) + 12) return (int)i;
    }
    return -1;
}

int Gui::itemAt(int menu, int px, int py) const
{
    if (menu < 0) return -1;
    int x, y, w, h;
    menuBox(menu, x, y, w, h);
    if (!inside(px, py, x, y, w, h)) return -1;
    int iy = y + 2;
    const Menu& m = menus()[menu];
    for (size_t i = 0; i < m.items.size(); i++) {
        int ih = m.items[i].label ? LINE_H + 1 : 5;
        if (py >= iy && py < iy + ih) return m.items[i].label ? (int)i : -1;
        iy += ih;
    }
    return -1;
}

void Gui::runMenuItem(int menu, int item)
{
    const MenuItem& it = menus()[menu].items[item];
    openMenu = -1;
    hotItem = -1;
    if (needsGame(it.id) && !host.gameLoaded()) return;
    switch (it.id) {
        case M_EXIT: host.quit(); break;
        case M_RESET: host.resetGame(); close(); break;
        case M_PAUSE: host.setPaused(!host.paused()); close(); break;
        case M_BGPAUSE: host.setPauseInBackground(!host.pauseInBackground()); break;
        case M_LRREWIND: host.setLrRewind(!host.lrRewind()); break;
        case M_STATS: host.toggleStats(); break;
        case M_FFSPEED: {
            // 2x -> 3x -> 4x -> Max -> 2x; the menu stays open to show it
            int v = host.fastForwardSpeed();
            host.setFastForwardSpeed(v <= 0 ? 2 : (v >= 4 ? 0 : v + 1));
            openMenu = menu;
            hotItem = item;
            break;
        }
        case M_SLOWMO:
            // Off -> 1/2 -> 1/4 -> Off; the menu stays open to show it
            host.cycleSlowMotion();
            openMenu = menu;
            hotItem = item;
            break;
        case M_TURBO: {
            // Off -> 2x -> 3x -> Off; the menu stays open to show it
            int v = host.cpuTurbo();
            host.setCpuTurbo(v == 1 ? 2 : v == 2 ? 3 : 1);
            openMenu = menu;
            hotItem = item;
            break;
        }
        case M_FRAMESKIP: {
            // Off -> Auto -> 1 -> 2 -> 3 -> Off; the menu stays open to show it
            int v = host.frameSkip();
            host.setFrameSkip(v == 0 ? -1 : (v < 0 ? 1 : (v >= 3 ? 0 : v + 1)));
            openMenu = menu;
            hotItem = item;
            break;
        }
        case M_AUTORESUME:
            // the menu stays open to show it
            host.setAutoResume(!host.autoResume());
            openMenu = menu;
            hotItem = item;
            break;
        case M_SAVEPICK: dialog.reset(new StateSlotsDialog(*this, true)); break;
        case M_LOADPICK: dialog.reset(new StateSlotsDialog(*this, false)); break;
        case M_SCREENSHOT: close(); host.screenshot(); break;
        case M_VIDEO: dialog.reset(new VideoDialog(*this)); break;
        case M_SPRLIMIT:
            host.setSpriteLimit(!host.spriteLimit());   // the menu stays open to show it
            openMenu = menu;
            hotItem = item;
            break;
        case M_SCALE: case M_SMOOTH: case M_FILTER: case M_OVERSCAN:
            // next choice; the menu stays open to show it
            host.cycleVideoOption(it.id - M_SCALE);
            openMenu = menu;
            hotItem = item;
            break;
        case M_INPUT1: dialog.reset(new InputDialog(*this, 0)); break;
        case M_INPUT2: dialog.reset(new InputDialog(*this, 1)); break;
        case M_INPUT3: dialog.reset(new InputDialog(*this, 2)); break;
        case M_INPUT4: dialog.reset(new InputDialog(*this, 3)); break;
        case M_ABOUT: dialog.reset(new AboutDialog(*this)); break;
        case M_VOLUP: case M_VOLDOWN: case M_MUTE:
            // the menu stays open, showing the new volume
            if (it.id == M_MUTE) host.setMuted(!host.muted());
            else host.setVolume(host.volume() + (it.id == M_VOLUP ? 10 : -10));
            openMenu = menu;
            hotItem = item;
            break;
        case M_ZAPPER:
            // Auto -> On -> Off -> Auto; the menu stays open to show it
            host.setZapperSetting((host.zapperSetting() + 1) % 3);
            openMenu = menu;
            hotItem = item;
            break;
        case M_FOURSCORE:
            // Auto -> On -> Off -> Auto; the menu stays open to show it
            host.setFourScoreSetting((host.fourScoreSetting() + 1) % 3);
            openMenu = menu;
            hotItem = item;
            break;
    }
}

bool Gui::handle(const GuiEvent& e, uint32_t now)
{
    bool mouse = e.type == GuiEvent::MouseMove || e.type == GuiEvent::MouseDown ||
                 e.type == GuiEvent::MouseUp || e.type == GuiEvent::MouseWheel;
    // Aiming the Zapper in the game: the mouse belongs to the game
    bool aiming = zapperMode && !barOpen && !dialog && !pendingMessage;
    if (mouse) {
        if (!(e.type == GuiEvent::MouseWheel && e.x < 0)) {   // wheel without a position: keep the last
            mouseX = std::max(0, std::min(width - 1, e.x));
            mouseY = std::max(top, std::min(bottom - 1, e.y));
        }
        if (!aiming) {
            lastMouseMove = now;
            mouseSeen = true;
        } else {
            mouseSeen = false;   // no pointer or menu bar over the game
        }
    }
    GuiEvent ev = e;
    if (mouse) { ev.x = mouseX; ev.y = mouseY; }

    // Message box over everything
    if (pendingMessage) {
        if (pendingMessage->handle(ev, now) != DialogResult::Keep) pendingMessage.reset();
        return true;
    }

    // Right click while playing: open the menus
    if (!barOpen) {
        if (ev.type == GuiEvent::MouseDown && ev.button == 3) { open(); return true; }
        if (ev.type == GuiEvent::MouseDown && ev.button == 1) {
            int m = menuAt(ev.x, ev.y);
            if (m >= 0 && visible(now)) { open(); openMenu = m; hotItem = -1; return true; }
        }
        return false;
    }

    if (dialog) {
        DialogResult r = dialog->handle(ev, now);
        if (r == DialogResult::Close) dialog.reset();
        else if (r == DialogResult::CloseGui) { dialog.reset(); barOpen = false; openMenu = -1; }
        return true;
    }

    switch (ev.type) {
        case GuiEvent::MouseDown: {
            int m = menuAt(ev.x, ev.y);
            if (m >= 0) {
                openMenu = (openMenu == m) ? -1 : m;
                hotItem = -1;
                return true;
            }
            if (openMenu >= 0) {
                int it = itemAt(openMenu, ev.x, ev.y);
                if (it >= 0) runMenuItem(openMenu, it);
                else openMenu = -1;
                return true;
            }
            if (ev.button == 3) close();   // right click outside the menus: back to the game
            return true;
        }
        case GuiEvent::MouseMove:
            if (openMenu >= 0) {
                int m = menuAt(ev.x, ev.y);
                if (m >= 0 && m != openMenu) { openMenu = m; hotItem = -1; }
                else hotItem = itemAt(openMenu, ev.x, ev.y);
            }
            return true;
        case GuiEvent::KeyDown: {
            int n = (int)menus().size();
            auto step = [&](int dir) {
                const Menu& mm = menus()[openMenu];
                int cnt = (int)mm.items.size();
                int i = hotItem;
                for (int k = 0; k < cnt; k++) {
                    i = (i < 0) ? (dir > 0 ? 0 : cnt - 1) : (i + dir + cnt) % cnt;
                    if (mm.items[i].label) { hotItem = i; return; }
                }
            };
            switch (ev.scancode) {
                case SDL_SCANCODE_ESCAPE:
                    if (openMenu >= 0) openMenu = -1;
                    else close();
                    break;
                case SDL_SCANCODE_LEFT:
                    openMenu = (openMenu < 0 ? 0 : (openMenu + n - 1) % n);
                    hotItem = -1; step(1);
                    break;
                case SDL_SCANCODE_RIGHT:
                    openMenu = (openMenu < 0 ? 0 : (openMenu + 1) % n);
                    hotItem = -1; step(1);
                    break;
                case SDL_SCANCODE_DOWN:
                    if (openMenu < 0) { openMenu = 0; hotItem = -1; }
                    step(1);
                    break;
                case SDL_SCANCODE_UP:
                    if (openMenu < 0) { openMenu = 0; hotItem = -1; }
                    step(-1);
                    break;
                case SDL_SCANCODE_RETURN:
                case SDL_SCANCODE_KP_ENTER:
                case SDL_SCANCODE_SPACE:
                    if (openMenu < 0) { openMenu = 0; hotItem = -1; step(1); }
                    else if (hotItem >= 0) runMenuItem(openMenu, hotItem);
                    break;
                default:
                    break;
            }
            return true;
        }
        default:
            return true;
    }
}

void Gui::draw(uint16_t* pixels, int w, int h, int y0, int y1, uint32_t now, int scale)
{
    cvS = std::max(1, scale);
    cv = pixels; cvW = w; cvH = h; cvY0 = std::max(0, y0); cvY1 = std::min(h, y1);
    cvStride = w * cvS;
    width = w; top = cvY0; bottom = cvY1;

    bool recentMouse = mouseSeen && now - lastMouseMove < 2500;
    bool fullScreen = dialog && dialog->fullScreen();
    bool showBar = (barOpen || recentMouse) && !fullScreen;

    if (showBar) {
        fill(0, top, w, BAR_H, C_FACE);
        hline(0, top + BAR_H - 1, w, C_SHADOW);
        for (size_t i = 0; i < menus().size(); i++) {
            int tx = menuTitleX((int)i);
            if ((int)i == openMenu) {
                fill(tx - 3, top + 1, textWidth(menus()[i].title) + 6, BAR_H - 2, C_TITLE);
                text(tx, top + 2, menus()[i].title, C_WHITE);
            } else {
                text(tx, top + 2, menus()[i].title, C_TEXT);
            }
        }
        if (barOpen && host.gameLoaded()) text(w - textWidth("Paused") - 4, top + 2, "Paused", C_ACCENT);
    }

    if (barOpen && openMenu >= 0 && !fullScreen) {
        int x, y, mw, mh;
        menuBox(openMenu, x, y, mw, mh);
        fill(x, y, mw, mh, C_FACE);
        bevel(x, y, mw, mh, true);
        int iy = y + 2;
        const Menu& m = menus()[openMenu];
        for (size_t i = 0; i < m.items.size(); i++) {
            const MenuItem& it = m.items[i];
            if (!it.label) {
                hline(x + 3, iy + 2, mw - 6, C_SHADOW);
                hline(x + 3, iy + 3, mw - 6, C_LIGHT);
                iy += 5;
                continue;
            }
            bool enabled = !needsGame(it.id) || host.gameLoaded();
            uint16_t col = enabled ? C_TEXT : C_GRAY;
            if ((int)i == hotItem && enabled) {
                fill(x + 2, iy, mw - 4, LINE_H + 1, C_TITLE);
                col = C_WHITE;
            }
            text(x + 8, iy + 2, it.label, col);
            const char* keys = itemKeys(it, host);
            if (keys && *keys) text(x + mw - 6 - textWidth(keys), iy + 2, keys, col);
            iy += LINE_H + 1;
        }
    }

    if (dialog) dialog->draw(now);
    if (pendingMessage) pendingMessage->draw(now);

    if (pausedLabel && !barOpen) {
        int lw = textWidth("PAUSED") + 8;
        int lx = (w - lw) / 2, ly = (top + bottom) / 2 - 6;
        fill(lx, ly, lw, 12, C_TITLE);
        text(lx + 4, ly + 2, "PAUSED", C_WHITE);
    }

    // Fast forward: "3x" or "Max" in a badge in the corner while it runs
    if (!ffLabel.empty() && !barOpen) {
        int bw = 4 + 9 + 3 + textWidth(ffLabel) + 4, bh = 12;
        int bx = w - bw - 4, by = top + 4 + (recentMouse ? BAR_H : 0);
        fill(bx, by, bw, bh, C_TITLE);
        for (int r = 0; r < 7; r++) {   // two arrowheads
            int len = r < 4 ? r + 1 : 7 - r;
            hline(bx + 4, by + 2 + r, len, C_WHITE);
            hline(bx + 9, by + 2 + r, len, C_WHITE);
        }
        text(bx + 16, by + 2, ffLabel, C_WHITE);
    }
    // Slow motion: "1/2" or "1/4" in the same corner, with one arrowhead
    else if (!slowLabel.empty() && !barOpen) {
        int bw = 4 + 4 + 3 + textWidth(slowLabel) + 4, bh = 12;
        int bx = w - bw - 4, by = top + 4 + (recentMouse ? BAR_H : 0);
        fill(bx, by, bw, bh, C_TITLE);
        for (int r = 0; r < 7; r++) {
            int len = r < 4 ? r + 1 : 7 - r;
            hline(bx + 4, by + 2 + r, len, C_WHITE);
        }
        text(bx + 11, by + 2, slowLabel, C_WHITE);
    }

    // Statistics: top left, under the menu bar when it shows
    if (!statsLines.empty() && !barOpen && !dialog) {
        int sw = 0;
        for (const std::string& l : statsLines) sw = std::max(sw, textWidth(l));
        int sx = 4, sy = top + 4 + (recentMouse ? BAR_H : 0);
        int sh = (int)statsLines.size() * LINE_H + 4;
        if (sy + sh > bottom) sh = bottom - sy;
        fill(sx, sy, sw + 6, sh, C_DARK);
        for (size_t i = 0; i < statsLines.size(); i++) {
            int ly = sy + 2 + (int)i * LINE_H;
            if (ly + LINE_H > sy + sh) break;
            text(sx + 3, ly, statsLines[i], i == 0 ? rgb(255, 255, 96) : C_WHITE);
        }
    }

    if (toastShowing(now)) drawToast(now);
    else toastOn = false;

    if (softwareCursor && ((barOpen && !fullScreen) || recentMouse)) drawCursor(mouseX, mouseY);
}
