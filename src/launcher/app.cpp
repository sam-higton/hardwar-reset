// Hardwar Reset: window, drawing (Direct2D) and input (mouse, keyboard, Xbox controller).
#include <windows.h>
#include <windowsx.h>
#include <d2d1.h>
#include <dwrite.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <xinput.h>

#include <algorithm>
#include <cmath>

#include "common/padmap.h"
#include "common/png.h"
#include "launcher/app.h"
#include "launcher/model.h"
#include "launcher/resource.h"

namespace hw::launcher {

namespace {

// ---- layout, in device-independent pixels ----------------------------------------------------
const float kW = 1060, kH = 704, kSide = 232, kPad = 30, kTop = 86, kHelpH = 88;
const float kRowH = 42, kHeadH = 46, kPadViewH = 312, kTabH = 44, kTabTop = 128;
const float kPopupW = 500, kPopupItemH = 36, kPopupTitleH = 46;
const int kPopupMax = 12;

const UINT32 cBg = 0x0D0E11, cSide = 0x14161A, cPanel = 0x1B1E24, cFocus = 0x242830, cLine = 0x2A2E36;
const UINT32 cText = 0xECE9E4, cDim = 0x9297A0, cFaint = 0x555A64;
const UINT32 cAccent = 0xFF8A1F, cGood = 0x5CC878, cWarn = 0xF0B43C, cBad = 0xF05A4A;

HWND g_hwnd = nullptr;
ID2D1Factory* g_d2d = nullptr;
IDWriteFactory* g_dw = nullptr;
ID2D1RenderTarget* g_target = nullptr;        // the window's, or a bitmap's when saving a picture of a page
ID2D1HwndRenderTarget* g_windowTarget = nullptr;
ID2D1SolidColorBrush* g_brush = nullptr;
IDWriteTextFormat *g_fLogo = nullptr, *g_fTitle = nullptr, *g_fRow = nullptr, *g_fRowBold = nullptr, *g_fSmall = nullptr, *g_fHead = nullptr, *g_fHelp = nullptr;
float g_dpi = 96;

// The Hardwar wordmark at the top left, taken from the game's own manager program and drawn at
// exactly the size it is shown at (it is flat pixel art, so it is resampled by area: straight
// edges stay sharp at any screen scaling). Remade when the scaling or the game folder changes.
ID2D1Bitmap* g_logo = nullptr;
std::wstring g_logoMadeFor;
float g_logoW = 0, g_logoH = 0;      // its size in device-independent pixels
const float kLogoX = 26, kLogoY = 28, kLogoW = 176;

std::vector<Page> g_pages;
int g_page = 0;
int g_focus = -1;          // row with the focus on the current page
bool g_sidebar = false;    // the focus is on the page list instead
float g_scroll = 0;
std::vector<float> g_rowTop;
float g_contentH = 0;

int g_popupRow = -1, g_popupSel = 0, g_popupFirst = 0;
bool g_editing = false;
std::wstring g_editText;
int g_dragRow = -1;
bool g_padLast = false;    // the last input came from the controller (for the hints at the bottom)

std::wstring g_notice;
DWORD g_noticeUntil = 0;

HANDLE g_game = nullptr;
DWORD g_gameStarted = 0;

struct PadNow {
    bool connected = false;
    WORD buttons = 0;
    float lx = 0, ly = 0, rx = 0, ry = 0, lt = 0, rt = 0;
} g_pad;

// ---- drawing helpers --------------------------------------------------------------------------
D2D1_COLOR_F Col(UINT32 rgb, float a = 1.0f) { return D2D1::ColorF(rgb, a); }
D2D1_RECT_F R(float x0, float y0, float x1, float y1) { return D2D1::RectF(x0, y0, x1, y1); }

void Fill(const D2D1_RECT_F& r, UINT32 rgb, float a = 1.0f) {
    g_brush->SetColor(Col(rgb, a));
    g_target->FillRectangle(r, g_brush);
}
void FillRound(const D2D1_RECT_F& r, float radius, UINT32 rgb, float a = 1.0f) {
    g_brush->SetColor(Col(rgb, a));
    g_target->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), g_brush);
}
void StrokeRound(const D2D1_RECT_F& r, float radius, UINT32 rgb, float width = 1.0f, float a = 1.0f) {
    g_brush->SetColor(Col(rgb, a));
    g_target->DrawRoundedRectangle(D2D1::RoundedRect(r, radius, radius), g_brush, width);
}
void Circle(float x, float y, float radius, UINT32 rgb, bool fill, float width = 1.5f, float a = 1.0f) {
    g_brush->SetColor(Col(rgb, a));
    D2D1_ELLIPSE e = D2D1::Ellipse(D2D1::Point2F(x, y), radius, radius);
    if (fill) g_target->FillEllipse(e, g_brush);
    else g_target->DrawEllipse(e, g_brush, width);
}
void Line(float x0, float y0, float x1, float y1, UINT32 rgb, float width = 1.0f) {
    g_brush->SetColor(Col(rgb));
    g_target->DrawLine(D2D1::Point2F(x0, y0), D2D1::Point2F(x1, y1), g_brush, width);
}
enum Align { Left, Centre, Right };
void Text(const std::wstring& s, IDWriteTextFormat* f, const D2D1_RECT_F& r, UINT32 rgb, Align align = Left, bool top = false, float a = 1.0f) {
    if (s.empty()) return;
    f->SetTextAlignment(align == Left ? DWRITE_TEXT_ALIGNMENT_LEADING : align == Centre ? DWRITE_TEXT_ALIGNMENT_CENTER : DWRITE_TEXT_ALIGNMENT_TRAILING);
    f->SetParagraphAlignment(top ? DWRITE_PARAGRAPH_ALIGNMENT_NEAR : DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    g_brush->SetColor(Col(rgb, a));
    g_target->DrawText(s.c_str(), (UINT32)s.size(), f, r, g_brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

float TextWidth(const std::wstring& s, IDWriteTextFormat* f) {
    IDWriteTextLayout* layout = nullptr;
    if (s.empty() || FAILED(g_dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), f, 4000, 100, &layout))) return 0;
    DWRITE_TEXT_METRICS m = {};
    layout->GetMetrics(&m);
    layout->Release();
    return m.widthIncludingTrailingWhitespace;
}

IDWriteTextFormat* Font(const wchar_t* family, float size, DWRITE_FONT_WEIGHT weight, bool wrap = false) {
    IDWriteTextFormat* f = nullptr;
    g_dw->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"en-gb", &f);
    if (f && !wrap) {
        f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        DWRITE_TRIMMING trim = {DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        IDWriteInlineObject* dots = nullptr;
        g_dw->CreateEllipsisTrimmingSign(f, &dots);
        f->SetTrimming(&trim, dots);
        if (dots) dots->Release();
    }
    return f;
}

bool CreateTarget() {
    if (g_target) return true;
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties();
    props.dpiX = props.dpiY = g_dpi;
    if (FAILED(g_d2d->CreateHwndRenderTarget(props, D2D1::HwndRenderTargetProperties(g_hwnd, D2D1::SizeU(rc.right, rc.bottom)), &g_windowTarget))) return false;
    g_target = g_windowTarget;
    g_target->CreateSolidColorBrush(Col(cText), &g_brush);
    g_target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
    return true;
}
void DropTarget() {
    if (g_logo) g_logo->Release(), g_logo = nullptr;
    g_logoMadeFor.clear();
    if (g_brush) g_brush->Release(), g_brush = nullptr;
    if (g_target) g_target->Release(), g_target = nullptr;
    g_windowTarget = nullptr;
}

// ---- the wordmark ------------------------------------------------------------------------------
// Area-averages one coverage plane from sw x sh to dw x dh.
std::vector<float> ResampleArea(const std::vector<BYTE>& src, int sw, int sh, int dw, int dh) {
    std::vector<float> out((size_t)dw * dh, 0.0f);
    double fx = (double)sw / dw, fy = (double)sh / dh;
    for (int y = 0; y < dh; ++y) {
        double y0 = y * fy, y1 = (y + 1) * fy;
        for (int x = 0; x < dw; ++x) {
            double x0 = x * fx, x1 = (x + 1) * fx, sum = 0;
            for (int sy = (int)y0; sy < sh && sy < y1; ++sy) {
                double wy = std::min(y1, sy + 1.0) - std::max(y0, (double)sy);
                for (int sx = (int)x0; sx < sw && sx < x1; ++sx) {
                    double wx = std::min(x1, sx + 1.0) - std::max(x0, (double)sx);
                    sum += wx * wy * src[(size_t)sy * sw + sx];
                }
            }
            out[(size_t)y * dw + x] = (float)(sum / (fx * fy) / 255.0);
        }
    }
    return out;
}

bool EnsureLogo() {
    float dpiX = 96, dpiY = 96;
    g_target->GetDpi(&dpiX, &dpiY);
    std::wstring key = g_m.gameDir + L"|" + std::to_wstring((int)dpiX);
    if (key == g_logoMadeFor) return g_logo != nullptr;
    g_logoMadeFor = key;
    if (g_logo) g_logo->Release(), g_logo = nullptr;
    Wordmark mark;
    if (!LoadWordmark(mark)) return false;
    float scale = dpiX / 96.0f;
    int w = (int)std::lround(kLogoW * scale), h = (int)std::lround((double)w * mark.h / mark.w);
    if (w < 8 || h < 2) return false;
    std::vector<float> letters = ResampleArea(mark.letters, mark.w, mark.h, w, h), bracket = ResampleArea(mark.bracket, mark.w, mark.h, w, h);
    std::vector<BYTE> pixels((size_t)w * h * 4);
    for (size_t i = 0; i < (size_t)w * h; ++i) {
        float l = letters[i], b = bracket[i];   // premultiplied: cream letters, orange bracket (the game's own two colours)
        pixels[i * 4 + 0] = (BYTE)std::min(255.0f, l * 240 + b * 33 + 0.5f);
        pixels[i * 4 + 1] = (BYTE)std::min(255.0f, l * 251 + b * 132 + 0.5f);
        pixels[i * 4 + 2] = (BYTE)std::min(255.0f, l * 255 + b * 247 + 0.5f);
        pixels[i * 4 + 3] = (BYTE)std::min(255.0f, (l + b) * 255 + 0.5f);
    }
    D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), dpiX, dpiY);
    if (FAILED(g_target->CreateBitmap(D2D1::SizeU((UINT32)w, (UINT32)h), pixels.data(), (UINT32)w * 4, props, &g_logo))) return false;
    g_logoW = w / scale;
    g_logoH = h / scale;
    return true;
}

// The name at the top of the page list: the game's wordmark with RESET and the version under it.
void DrawName() {
    float under = 70;
    if (EnsureLogo()) {
        float dpiX = 96, dpiY = 96;
        g_target->GetDpi(&dpiX, &dpiY);
        float scale = dpiX / 96.0f;
        float x = std::round(kLogoX * scale) / scale, y = std::round(kLogoY * scale) / scale;   // on whole pixels, so nothing is blurred
        g_target->DrawBitmap(g_logo, R(x, y, x + g_logoW, y + g_logoH), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
        under = y + g_logoH + 6;
    } else {
        Text(L"HARDWAR", g_fLogo, R(26, 30, kSide, 70), cAccent);
    }
    Text(L"R E S E T", g_fHead, R(kLogoX + 1, under, kSide, under + 20), cAccent);
    Text(L"VERSION " + OwnVersion(), g_fHead, R(kLogoX, under, kLogoX + kLogoW, under + 20), cFaint, Right);
}

// ---- rows -------------------------------------------------------------------------------------
Page& Cur() { return g_pages[g_page]; }

bool Focusable(const Row& r) {
    if (!r.enabled) return false;
    switch (r.kind) {
        case Row::Header:
        case Row::PadView: return false;
        case Row::Info: return !r.help.empty();
        default: return true;
    }
}
float RowHeight(const Row& r) { return r.kind == Row::Header ? kHeadH : r.kind == Row::PadView ? kPadViewH : kRowH; }
float ViewH() { return kH - kTop - kHelpH; }
float X0() { return kSide + kPad; }
float X1() { return kW - kPad; }
float ValueX0() { return X0() + (X1() - X0()) * 0.50f; }

void Layout() {
    Page& p = Cur();
    g_rowTop.resize(p.rows.size());
    float y = 0;
    for (size_t i = 0; i < p.rows.size(); ++i) {
        g_rowTop[i] = y;
        y += RowHeight(p.rows[i]);
    }
    g_contentH = y + 12;
}
void ClampScroll() { g_scroll = std::max(0.0f, std::min(g_scroll, g_contentH - ViewH())); }

int StepFocus(int from, int dir) {
    Page& p = Cur();
    for (int i = from + dir; i >= 0 && i < (int)p.rows.size(); i += dir)
        if (Focusable(p.rows[i])) return i;
    return -1;
}
void EnsureVisible() {
    if (g_focus < 0 || g_focus >= (int)g_rowTop.size()) return;
    float top = g_rowTop[g_focus], bottom = top + RowHeight(Cur().rows[g_focus]);
    if (StepFocus(g_focus, -1) < 0) top = 0;   // the first one: show what is above it too
    else if (g_focus > 0 && Cur().rows[g_focus - 1].kind == Row::Header) top = g_rowTop[g_focus - 1];
    if (top < g_scroll) g_scroll = top;
    if (bottom > g_scroll + ViewH()) g_scroll = bottom - ViewH();
    ClampScroll();
}
void Redraw() {
    if (g_hwnd) InvalidateRect(g_hwnd, nullptr, FALSE);
}

void Rebuild() {
    BuildPages(g_pages);
    for (Page& p : g_pages)
        for (Row& r : p.rows) {
            if (r.get) r.cur = r.get();
            if (r.getf) r.curf = r.getf();
            if (r.gets) r.curs = r.gets();
        }
    g_page = std::clamp(g_page, 0, (int)g_pages.size() - 1);
    Layout();
    if (g_focus >= (int)Cur().rows.size() || g_focus < 0 || !Focusable(Cur().rows[g_focus])) {
        int f = StepFocus(std::min(g_focus, (int)Cur().rows.size()), -1);
        g_focus = f >= 0 ? f : StepFocus(-1, 1);
    }
    ClampScroll();
    Redraw();
}

void FocusFirst() {
    g_focus = StepFocus(-1, 1);
    // on the Play page the main action is the natural start
    for (int i = 0; i < (int)Cur().rows.size(); ++i)
        if (Cur().rows[i].primary && Focusable(Cur().rows[i])) {
            g_focus = i;
            break;
        }
    g_scroll = 0;
    EnsureVisible();
}

// ---- actions on rows --------------------------------------------------------------------------
void SetChoice(int row, int value) {
    Row& r = Cur().rows[row];
    int n = (int)r.options.size();
    if (!r.set || n == 0) return;
    value = ((value % n) + n) % n;
    auto set = r.set;   // the row is rebuilt below: call through a copy
    set(value);
    Rebuild();
}
void SetSlider(int row, float value) {
    Row& r = Cur().rows[row];
    if (!r.setf) return;
    value = std::round((value - r.lo) / r.step) * r.step + r.lo;
    value = std::clamp(value, r.lo, r.hi);
    if (std::fabs(value - r.curf) < r.step * 0.25f) return;
    auto set = r.setf;
    set(value);
    Rebuild();
}
bool Adjust(int dir) {
    if (g_focus < 0) return false;
    Row& r = Cur().rows[g_focus];
    switch (r.kind) {
        case Row::Choice: SetChoice(g_focus, r.cur + dir); return true;
        case Row::Toggle:
            if ((dir > 0) != (r.cur != 0)) SetChoice(g_focus, dir > 0 ? 1 : 0);
            return true;
        case Row::Slider: SetSlider(g_focus, r.curf + dir * r.step); return true;
        default: return false;
    }
}
void OpenPopup(int row) {
    g_popupRow = row;
    g_popupSel = Cur().rows[row].cur;
    int n = (int)Cur().rows[row].options.size();
    g_popupFirst = std::clamp(g_popupSel - kPopupMax / 2, 0, std::max(0, n - kPopupMax));
    Redraw();
}
void BeginEdit() {
    g_editing = true;
    g_editText = Cur().rows[g_focus].curs;
    Redraw();
}
void EndEdit(bool keep) {
    if (!g_editing) return;
    g_editing = false;
    if (keep && g_focus >= 0 && Cur().rows[g_focus].sets) {
        auto set = Cur().rows[g_focus].sets;
        set(g_editText);
    }
    Rebuild();
}
void Activate() {
    if (g_focus < 0) return;
    Row& r = Cur().rows[g_focus];
    switch (r.kind) {
        case Row::Button:
            if (r.act) {
                auto act = r.act;
                act();
                Rebuild();
            }
            break;
        case Row::Toggle: SetChoice(g_focus, r.cur ? 0 : 1); break;
        case Row::Choice:
            if (r.options.size() > 3) OpenPopup(g_focus);
            else SetChoice(g_focus, r.cur + 1);
            break;
        case Row::Text: BeginEdit(); break;
        default: break;
    }
}

enum Cmd { C_UP, C_DOWN, C_LEFT, C_RIGHT, C_ACCEPT, C_BACK, C_PREV, C_NEXT, C_PLAY };

void Command(Cmd c) {
    int pages = (int)g_pages.size();
    if (g_editing) {
        if (c == C_ACCEPT) EndEdit(true);
        else if (c == C_BACK) EndEdit(false);
        return;
    }
    if (g_popupRow >= 0) {
        int n = (int)Cur().rows[g_popupRow].options.size();
        if (c == C_UP) g_popupSel = (g_popupSel + n - 1) % n;
        else if (c == C_DOWN) g_popupSel = (g_popupSel + 1) % n;
        else if (c == C_ACCEPT) {
            int row = g_popupRow, sel = g_popupSel;
            g_popupRow = -1;
            SetChoice(row, sel);
            return;
        } else if (c == C_BACK) g_popupRow = -1;
        if (g_popupSel < g_popupFirst) g_popupFirst = g_popupSel;
        if (g_popupSel >= g_popupFirst + kPopupMax) g_popupFirst = g_popupSel - kPopupMax + 1;
        Redraw();
        return;
    }
    switch (c) {
        case C_PREV: GoToPage((g_page + pages - 1) % pages); return;
        case C_NEXT: GoToPage((g_page + 1) % pages); return;
        case C_PLAY:
            GoToPage(0);
            if (g_focus >= 0 && Cur().rows[g_focus].primary) Activate();
            return;
        default: break;
    }
    if (g_sidebar) {
        if (c == C_UP || c == C_DOWN) {
            GoToPage((g_page + pages + (c == C_UP ? -1 : 1)) % pages);
            g_sidebar = true;
        } else if (c == C_RIGHT || c == C_ACCEPT) {
            g_sidebar = false;
        }
        Redraw();
        return;
    }
    switch (c) {
        case C_UP:
        case C_DOWN: {
            int f = StepFocus(g_focus, c == C_UP ? -1 : 1);
            if (f >= 0) g_focus = f;
            EnsureVisible();
            break;
        }
        case C_LEFT:
            if (!Adjust(-1)) g_sidebar = true;
            break;
        case C_RIGHT: Adjust(1); break;
        case C_ACCEPT: Activate(); break;
        case C_BACK: g_sidebar = true; break;
        default: break;
    }
    Redraw();
}

// ---- geometry shared by drawing and the mouse -------------------------------------------------
D2D1_RECT_F RowRect(int i) {
    float y = kTop + g_rowTop[i] - g_scroll;
    return R(X0(), y, X1(), y + RowHeight(Cur().rows[i]));
}
D2D1_RECT_F SliderTrack(const D2D1_RECT_F& rr) { return R(ValueX0() + 8, rr.top, X1() - 78, rr.bottom); }
D2D1_RECT_F TabRect(int i) { return R(14, kTabTop + i * kTabH, kSide - 14, kTabTop + (i + 1) * kTabH - 4); }

D2D1_RECT_F PopupRect() {
    int n = (int)Cur().rows[g_popupRow].options.size();
    float h = kPopupTitleH + std::min(n, kPopupMax) * kPopupItemH + 10;
    float x = kSide + (kW - kSide - kPopupW) / 2, y = (kH - h) / 2;
    return R(x, y, x + kPopupW, y + h);
}

// ---- drawing ----------------------------------------------------------------------------------
// Whether one of the controller's inputs (common/padmap.h) is pressed right now.
bool PadDown(int input) {
    using namespace hw::padmap;
    const PadNow& p = g_pad;
    switch (input) {
        case IN_A: return (p.buttons & XINPUT_GAMEPAD_A) != 0;
        case IN_B: return (p.buttons & XINPUT_GAMEPAD_B) != 0;
        case IN_X: return (p.buttons & XINPUT_GAMEPAD_X) != 0;
        case IN_Y: return (p.buttons & XINPUT_GAMEPAD_Y) != 0;
        case IN_LB: return (p.buttons & XINPUT_GAMEPAD_LEFT_SHOULDER) != 0;
        case IN_RB: return (p.buttons & XINPUT_GAMEPAD_RIGHT_SHOULDER) != 0;
        case IN_LT: return p.lt > 0.25f;
        case IN_RT: return p.rt > 0.25f;
        case IN_BACK: return (p.buttons & XINPUT_GAMEPAD_BACK) != 0;
        case IN_START: return (p.buttons & XINPUT_GAMEPAD_START) != 0;
        case IN_LS: return (p.buttons & XINPUT_GAMEPAD_LEFT_THUMB) != 0;
        case IN_RS: return (p.buttons & XINPUT_GAMEPAD_RIGHT_THUMB) != 0;
        case IN_UP: return (p.buttons & XINPUT_GAMEPAD_DPAD_UP) != 0;
        case IN_DOWN: return (p.buttons & XINPUT_GAMEPAD_DPAD_DOWN) != 0;
        case IN_LEFT: return (p.buttons & XINPUT_GAMEPAD_DPAD_LEFT) != 0;
        case IN_RIGHT: return (p.buttons & XINPUT_GAMEPAD_DPAD_RIGHT) != 0;
        case IN_LS_UP: return p.ly > 0.55f;
        case IN_LS_DOWN: return p.ly < -0.55f;
        case IN_LS_LEFT: return p.lx < -0.55f;
        case IN_LS_RIGHT: return p.lx > 0.55f;
        case IN_RS_UP: return p.ry > 0.55f;
        case IN_RS_DOWN: return p.ry < -0.55f;
        case IN_RS_LEFT: return p.rx < -0.55f;
        case IN_RS_RIGHT: return p.rx > 0.55f;
    }
    return false;
}

// The controller picture on the Controller page. It is a test (what is pressed lights up) and a
// reference: beside each control, joined to it by a thin line, is what it does in flight. While
// the second-layer button is held on the controller the labels show that layer instead.
void DrawPad(const D2D1_RECT_F& rr, const Row& row) {
    using namespace hw::padmap;
    D2D1_RECT_F box = R(rr.left, rr.top + 6, rr.right, rr.bottom - 10);
    FillRound(box, 8, cPanel);
    const PadNow& p = g_pad;
    float cx = (box.left + box.right) / 2, cy = box.top + 132;
    UINT32 line = p.connected ? cDim : cFaint;
    Text(p.connected ? L"Controller connected: move the sticks and press buttons to test them here."
                     : L"No controller found. Connect an Xbox controller by USB, wireless adapter or Bluetooth.",
         g_fSmall, R(box.left + 16, box.top + 8, box.right - 16, box.top + 30), p.connected ? cGood : cWarn);

    // ---- the controller, as seen from above ----
    const float kStickR = 24, kLsX = -144, kLsY = -8, kRsX = 58, kRsY = 40, kDpadX = -58, kDpadY = 40, kFaceX = 144, kFaceY = -8, kOvalX = 28, kOvalY = -14;
    const float kBarX = 144, kTriggerY = -84, kBumperY = -64, kBarW = 28;
    auto button = [&](float x, float y, float radius, bool on, const wchar_t* name) {
        Circle(x, y, radius, on ? cAccent : line, on);
        Text(name, g_fSmall, R(x - 20, y - 10, x + 20, y + 10), on ? cBg : line, Centre);
    };
    auto stick = [&](float x, float y, float sx, float sy, bool click) {
        Circle(x, y, kStickR, line, false);
        Circle(x + sx * 15, y - sy * 15, 9, click ? cAccent : (p.connected ? cText : cFaint), true);
    };
    auto bar = [&](float x, float y, float value, bool pressed, const wchar_t* name) {   // triggers and bumpers
        D2D1_RECT_F r = R(x - kBarW, y - 7, x + kBarW, y + 7);
        StrokeRound(r, 4, line);
        if (value > 0.01f) FillRound(R(r.left, r.top, r.left + (r.right - r.left) * value, r.bottom), 4, cAccent);
        Text(name, g_fSmall, r, pressed ? cBg : line, Centre);
    };
    stick(cx + kLsX, cy + kLsY, p.lx, p.ly, (p.buttons & XINPUT_GAMEPAD_LEFT_THUMB) != 0);
    stick(cx + kRsX, cy + kRsY, p.rx, p.ry, (p.buttons & XINPUT_GAMEPAD_RIGHT_THUMB) != 0);
    auto dpad = [&](float ox, float oy, WORD bit) {
        bool on = (p.buttons & bit) != 0;
        float x = cx + kDpadX + ox * 14, y = cy + kDpadY + oy * 14;
        D2D1_RECT_F r = R(x - 6.5f, y - 6.5f, x + 6.5f, y + 6.5f);
        if (on) FillRound(r, 3, cAccent);
        else StrokeRound(r, 3, line);
    };
    dpad(0, -1, XINPUT_GAMEPAD_DPAD_UP);
    dpad(0, 1, XINPUT_GAMEPAD_DPAD_DOWN);
    dpad(-1, 0, XINPUT_GAMEPAD_DPAD_LEFT);
    dpad(1, 0, XINPUT_GAMEPAD_DPAD_RIGHT);
    float fx = cx + kFaceX, fy = cy + kFaceY;
    button(fx, fy + 19, 10, (p.buttons & XINPUT_GAMEPAD_A) != 0, L"A");
    button(fx + 19, fy, 10, (p.buttons & XINPUT_GAMEPAD_B) != 0, L"B");
    button(fx - 19, fy, 10, (p.buttons & XINPUT_GAMEPAD_X) != 0, L"X");
    button(fx, fy - 19, 10, (p.buttons & XINPUT_GAMEPAD_Y) != 0, L"Y");
    auto oval = [&](float x, bool on, const wchar_t* name) {
        D2D1_RECT_F r = R(x - 22, cy + kOvalY - 8, x + 22, cy + kOvalY + 8);
        if (on) FillRound(r, 8, cAccent);
        else StrokeRound(r, 8, line);
        Text(name, g_fSmall, r, on ? cBg : line, Centre);
    };
    oval(cx - kOvalX, (p.buttons & XINPUT_GAMEPAD_BACK) != 0, L"View");
    oval(cx + kOvalX, (p.buttons & XINPUT_GAMEPAD_START) != 0, L"Menu");
    bar(cx - kBarX, cy + kTriggerY, p.lt, p.lt > 0.5f, L"LT");
    bar(cx + kBarX, cy + kTriggerY, p.rt, p.rt > 0.5f, L"RT");
    bar(cx - kBarX, cy + kBumperY, (p.buttons & XINPUT_GAMEPAD_LEFT_SHOULDER) ? 1.0f : 0.0f, (p.buttons & XINPUT_GAMEPAD_LEFT_SHOULDER) != 0, L"LB");
    bar(cx + kBarX, cy + kBumperY, (p.buttons & XINPUT_GAMEPAD_RIGHT_SHOULDER) ? 1.0f : 0.0f, (p.buttons & XINPUT_GAMEPAD_RIGHT_SHOULDER) != 0, L"RB");

    // ---- what each control does ----
    if ((int)row.padBase.size() != IN_COUNT || (int)row.padShift.size() != IN_COUNT) return;
    int shiftInput = row.padShiftInput;
    bool layer2 = shiftInput >= 0 && PadDown(shiftInput);

    struct Entry {
        std::wstring text;
        UINT32 color;
    };
    // the action of one input in the layer being shown; `before` and `after` go around it
    auto entry = [&](int input, const wchar_t* before, const wchar_t* after) {
        bool changed = layer2 && !row.padShift[input].empty();
        const std::wstring& t = changed ? row.padShift[input] : row.padBase[input];
        UINT32 c = t.empty() ? cFaint : layer2 ? (changed ? cAccent : cDim) : cText;
        return Entry{std::wstring(before) + (t.empty() ? L"Nothing" : t) + after, c};
    };
    // A group of lines in the column at the left or right, centred on `middle`, joined by a thin
    // line to the point (fromX, fromY) of the picture.
    const float kLineH = 15, kColumn = 196;
    auto group = [&](bool left, float middle, float fromX, float fromY, const std::vector<Entry>& lines) {
        int n = (int)lines.size();
        float first = cy + middle - (n - 1) * kLineH / 2, last = first + (n - 1) * kLineH;
        float edge = left ? cx - kColumn : cx + kColumn;      // where the texts end (left) or start (right)
        float joinX = left ? edge + 6 : edge - 6;
        float x = cx + fromX, y = cy + fromY, joinY = std::clamp(y, first - 3, last + 3);
        if (std::fabs(joinY - y) > 0.5f) Line(x, y, x, joinY, cFaint);
        Line(x, joinY, joinX, joinY, cFaint);
        if (n > 1) Line(joinX, first - 6, joinX, last + 6, cFaint);
        for (int i = 0; i < n; ++i) {
            float ly = first + i * kLineH;
            D2D1_RECT_F r = left ? R(box.left + 10, ly - kLineH / 2, edge, ly + kLineH / 2) : R(edge, ly - kLineH / 2, box.right - 10, ly + kLineH / 2);
            Text(lines[i].text, g_fSmall, r, lines[i].color, left ? Right : Left);
        }
    };
    // a control that is one button; the second-layer button says so, with its short press below where there is room
    auto single = [&](bool left, float middle, float fromX, float fromY, int input, bool roomForTwo) {
        std::vector<Entry> lines = {entry(input, L"", L"")};
        if (input == shiftInput && !layer2 && !row.padShiftTap.empty()) {
            if (roomForTwo) lines.push_back(Entry{L"Tap: " + row.padShiftTap, cText});
            else lines[0].text += L", tap: " + row.padShiftTap;
        }
        group(left, middle, fromX, fromY, lines);
    };
    // a stick: "Steering" unless its directions are buttons in the layer being shown, and its click
    auto stickLines = [&](bool left, int up, int click, bool steers) {
        std::vector<Entry> lines;
        bool directions = !steers;
        if (steers && layer2)
            for (int i = up; i < up + 4; ++i)
                if (!row.padShift[i].empty()) directions = true;
        if (directions) {
            static const wchar_t* const arrows[4] = {L"\u2191", L"\u2193", L"\u2190", L"\u2192"};
            for (int i = 0; i < 4; ++i) {
                std::wstring a = arrows[i];
                Entry e = left ? entry(up + i, L"", (L"  " + a).c_str()) : entry(up + i, (a + L"  ").c_str(), L"");
                if (steers && row.padShift[up + i].empty()) e = Entry{left ? L"Steering  " + a : a + L"  Steering", cDim};
                lines.push_back(e);
            }
        } else {
            lines.push_back(Entry{L"Steering", layer2 ? cDim : cText});
        }
        lines.push_back(left ? entry(click, L"", L"  (click)") : entry(click, L"Click:  ", L""));
        return lines;
    };

    float barEdge = kBarX + kBarW + 3;
    single(true, kTriggerY, -barEdge, kTriggerY, IN_LT, false);
    single(true, kBumperY, -barEdge, kBumperY, IN_LB, false);
    single(false, kTriggerY, barEdge, kTriggerY, IN_RT, false);
    single(false, kBumperY, barEdge, kBumperY, IN_RB, false);

    std::vector<Entry> ls = stickLines(true, IN_LS_UP, IN_LS, row.padSteerLeft);
    group(true, kLsY, kLsX - kStickR - 3, kLsY, ls);
    group(true, 66, kDpadX - 23, kDpadY, {entry(IN_UP, L"", L"  \u2191"), entry(IN_DOWN, L"", L"  \u2193"), entry(IN_LEFT, L"", L"  \u2190"), entry(IN_RIGHT, L"", L"  \u2192")});
    single(true, 115.5f, -kOvalX, kOvalY + 8, IN_BACK, true);

    group(false, -15.5f, kFaceX + 32, kFaceY, {entry(IN_Y, L"Y   ", L""), entry(IN_X, L"X   ", L""), entry(IN_B, L"B   ", L""), entry(IN_A, L"A   ", L"")});
    std::vector<Entry> rs = stickLines(false, IN_RS_UP, IN_RS, !row.padSteerLeft);
    group(false, rs.size() > 2 ? 54.0f : (float)kRsY, kRsX + kStickR + 3, kRsY, rs);
    single(false, 115.5f, kOvalX, kOvalY + 8, IN_START, true);

    if (shiftInput >= 0) {
        std::wstring name = kInputLabels[shiftInput];
        Text(layer2 ? L"Second layer: what the controls do while the " + name + L" is held. The ones in orange change."
                    : L"Hold the " + name + L" on the controller to see the second layer here.",
             g_fSmall, R(box.left + 16, box.bottom - 26, box.right - 16, box.bottom - 6), layer2 ? cAccent : cDim, Centre);
    }
}

void DrawRow(int i) {
    const Row& r = Cur().rows[i];
    D2D1_RECT_F rr = RowRect(i);
    if (rr.bottom < kTop || rr.top > kH - kHelpH) return;
    bool focus = !g_sidebar && i == g_focus && g_popupRow < 0;
    float x0 = rr.left, x1 = rr.right, vx0 = ValueX0();
    UINT32 text = r.enabled ? cText : cFaint;

    if (r.kind == Row::Header) {
        Text(r.label, g_fHead, R(x0 + 2, rr.top + 14, x1, rr.bottom - 6), cAccent, Left, false, 0.9f);
        Fill(R(x0, rr.bottom - 3, x1, rr.bottom - 2), cLine);
        return;
    }
    if (r.kind == Row::PadView) {
        DrawPad(rr, r);
        return;
    }
    if (focus) {
        FillRound(R(x0, rr.top + 2, x1, rr.bottom - 2), 6, cFocus);
        FillRound(R(x0, rr.top + 8, x0 + 3, rr.bottom - 8), 1.5f, cAccent);
    }
    D2D1_RECT_F labelRect = R(x0 + 16, rr.top, vx0 - 8, rr.bottom);
    D2D1_RECT_F valueRect = R(vx0, rr.top, x1 - 14, rr.bottom);

    switch (r.kind) {
        case Row::Info: {
            Text(r.label, g_fRow, labelRect, cDim);
            UINT32 c = r.status == 1 ? cGood : r.status == 2 ? cWarn : r.status == 3 ? cBad : cDim;
            Text(r.value, g_fRow, valueRect, r.status ? c : cText, Right);
            break;
        }
        case Row::Button: {
            // the label may run on as far as the text at the right leaves room (a folder path can be long)
            float valueW = TextWidth(r.value, g_fRow);
            float labelEnd = std::max(vx0 - 8, x1 - 44 - valueW - (valueW > 0 ? 24 : 0));
            Text(r.label, r.primary ? g_fRowBold : g_fRow, R(x0 + 16, rr.top, labelEnd, rr.bottom), r.primary ? cAccent : text);
            Text(r.value, g_fRow, R(std::min(vx0, x1 - 44 - valueW), rr.top, x1 - 44, rr.bottom), cDim, Right);
            Text(r.primary ? L"\u25B6" : L"\u203A", r.primary ? g_fRow : g_fTitle, R(x1 - 40, rr.top - (r.primary ? 0 : 3), x1 - 14, rr.bottom - (r.primary ? 0 : 3)),
                 focus || r.primary ? cAccent : cFaint, Right);
            break;
        }
        case Row::Choice: {
            Text(r.label, g_fRow, labelRect, text);
            std::wstring v = r.cur >= 0 && r.cur < (int)r.options.size() ? r.options[r.cur] : L"";
            Text(v, g_fRow, R(vx0 + 26, rr.top, x1 - 40, rr.bottom), r.enabled ? cText : cFaint, Centre);
            if (r.enabled) {
                Text(L"\u2039", g_fTitle, R(vx0, rr.top - 3, vx0 + 26, rr.bottom - 3), focus ? cAccent : cFaint, Centre);
                Text(L"\u203A", g_fTitle, R(x1 - 40, rr.top - 3, x1 - 14, rr.bottom - 3), focus ? cAccent : cFaint, Centre);
            }
            break;
        }
        case Row::Toggle: {
            Text(r.label, g_fRow, labelRect, text);
            bool on = r.cur != 0;
            D2D1_RECT_F pill = R(x1 - 62, rr.top + 11, x1 - 18, rr.bottom - 11);
            FillRound(pill, 10, on ? cAccent : cFaint, r.enabled ? 1.0f : 0.4f);
            Circle(on ? pill.right - 10 : pill.left + 10, (pill.top + pill.bottom) / 2, 7, on ? cBg : cText, true);
            Text(on ? L"On" : L"Off", g_fRow, R(vx0, rr.top, x1 - 76, rr.bottom), on ? cText : cDim, Right);
            break;
        }
        case Row::Slider: {
            Text(r.label, g_fRow, labelRect, text);
            D2D1_RECT_F tr = SliderTrack(rr);
            float mid = (tr.top + tr.bottom) / 2, t = r.hi > r.lo ? (r.curf - r.lo) / (r.hi - r.lo) : 0;
            t = std::clamp(t, 0.0f, 1.0f);
            float kx = tr.left + (tr.right - tr.left) * t;
            FillRound(R(tr.left, mid - 2, tr.right, mid + 2), 2, cFaint);
            FillRound(R(tr.left, mid - 2, kx, mid + 2), 2, cAccent);
            Circle(kx, mid, focus ? 8.0f : 6.5f, focus ? cText : cAccent, true);
            Text(r.format ? r.format(r.curf) : std::to_wstring(r.curf), g_fRow, R(x1 - 74, rr.top, x1 - 14, rr.bottom), cText, Right);
            break;
        }
        case Row::Text: {
            Text(r.label, g_fRow, labelRect, text);
            bool edit = g_editing && focus;
            D2D1_RECT_F box = R(vx0, rr.top + 6, x1 - 14, rr.bottom - 6);
            FillRound(box, 5, cBg);
            StrokeRound(box, 5, edit ? cAccent : cLine, edit ? 1.5f : 1.0f);
            Text(edit ? g_editText + L"\u2502" : r.curs, g_fRow, R(box.left + 10, box.top, box.right - 10, box.bottom), cText);
            break;
        }
        default: break;
    }
}

void DrawPopup() {
    const Row& r = Cur().rows[g_popupRow];
    Fill(R(0, 0, kW, kH), 0x000000, 0.55f);
    D2D1_RECT_F pr = PopupRect();
    FillRound(pr, 10, cPanel);
    StrokeRound(pr, 10, cLine);
    Text(r.label, g_fRowBold, R(pr.left + 20, pr.top + 4, pr.right - 20, pr.top + kPopupTitleH - 4), cAccent);
    int n = (int)r.options.size(), shown = std::min(n, kPopupMax);
    for (int k = 0; k < shown; ++k) {
        int i = g_popupFirst + k;
        D2D1_RECT_F ir = R(pr.left + 8, pr.top + kPopupTitleH + k * kPopupItemH, pr.right - 8, pr.top + kPopupTitleH + (k + 1) * kPopupItemH);
        if (i == g_popupSel) FillRound(R(ir.left, ir.top + 1, ir.right, ir.bottom - 1), 6, cFocus);
        Text(r.options[i], g_fRow, R(ir.left + 14, ir.top, ir.right - 40, ir.bottom), i == g_popupSel ? cText : cDim);
        if (i == r.cur) Text(L"\u2713", g_fRow, R(ir.right - 36, ir.top, ir.right - 12, ir.bottom), cAccent, Right);
    }
    if (n > shown) {   // scroll bar
        float trackTop = pr.top + kPopupTitleH + 4, trackH = shown * kPopupItemH - 8;
        float h = trackH * shown / n, y = trackTop + (trackH - h) * g_popupFirst / (n - shown);
        FillRound(R(pr.right - 6, y, pr.right - 3, y + h), 1.5f, cFaint);
    }
}

void Draw() {
    if (!g_target && !CreateTarget()) return;
    g_target->BeginDraw();
    g_target->SetTransform(D2D1::Matrix3x2F::Identity());
    g_target->Clear(Col(cBg));

    // the page list
    Fill(R(0, 0, kSide, kH), cSide);
    DrawName();
    for (int i = 0; i < (int)g_pages.size(); ++i) {
        D2D1_RECT_F tr = TabRect(i);
        bool cur = i == g_page;
        if (cur) FillRound(tr, 6, g_sidebar ? cFocus : cPanel);
        if (cur) FillRound(R(tr.left, tr.top + 9, tr.left + 3, tr.bottom - 9), 1.5f, cAccent);
        Text(g_pages[i].title, cur ? g_fRowBold : g_fRow, R(tr.left + 18, tr.top, tr.right, tr.bottom), cur ? cText : cDim);
    }
    Circle(32, kH - 30, 4, g_pad.connected ? cGood : cFaint, true);
    Text(g_pad.connected ? L"Controller connected" : L"No controller", g_fSmall, R(44, kH - 42, kSide, kH - 18), cDim);

    // the page
    Text(Cur().title, g_fTitle, R(X0(), 26, X1(), 74), cText);
    g_target->PushAxisAlignedClip(R(kSide, kTop, kW, kH - kHelpH), D2D1_ANTIALIAS_MODE_ALIASED);
    for (int i = 0; i < (int)Cur().rows.size(); ++i) DrawRow(i);
    g_target->PopAxisAlignedClip();
    if (g_contentH > ViewH()) {
        float track = ViewH() - 8, h = track * ViewH() / g_contentH, y = kTop + 4 + (track - h) * g_scroll / (g_contentH - ViewH());
        FillRound(R(kW - 10, y, kW - 6, y + h), 2, cFaint);
    }

    // help and hints
    Fill(R(kSide, kH - kHelpH, kW, kH - kHelpH + 1), cLine);
    std::wstring help;
    if (!g_sidebar && g_focus >= 0 && g_focus < (int)Cur().rows.size()) help = Cur().rows[g_focus].help;
    bool notice = !g_notice.empty();
    Text(notice ? g_notice : help, g_fHelp, R(X0(), kH - kHelpH + 10, X1(), kH - 30), notice ? cWarn : cDim, Left, true);
    Text(g_padLast ? L"D-pad  Move / change      A  Select      B  Back      LB / RB  Page      Menu  Play"
                   : L"\u2191\u2193  Move      \u2190\u2192  Change      Enter  Select      Tab  Next page      F5  Play",
         g_fSmall, R(X0(), kH - 28, X1(), kH - 8), cFaint);

    if (g_popupRow >= 0) DrawPopup();
    if (g_target->EndDraw() == D2DERR_RECREATE_TARGET) DropTarget();
}

// ---- mouse ------------------------------------------------------------------------------------
int RowAt(float x, float y) {
    if (x < X0() || x > X1() || y < kTop || y > kH - kHelpH) return -1;
    for (int i = 0; i < (int)Cur().rows.size(); ++i) {
        D2D1_RECT_F rr = RowRect(i);
        if (y >= rr.top && y < rr.bottom) return i;
    }
    return -1;
}
int TabAt(float x, float y) {
    for (int i = 0; i < (int)g_pages.size(); ++i) {
        D2D1_RECT_F tr = TabRect(i);
        if (x >= tr.left && x < tr.right && y >= tr.top && y < tr.bottom) return i;
    }
    return -1;
}
int PopupItemAt(float x, float y) {
    D2D1_RECT_F pr = PopupRect();
    if (x < pr.left || x > pr.right || y < pr.top + kPopupTitleH || y > pr.bottom) return -1;
    int k = (int)((y - pr.top - kPopupTitleH) / kPopupItemH) + g_popupFirst;
    return k < (int)Cur().rows[g_popupRow].options.size() ? k : -1;
}
void SliderFromMouse(int row, float x) {
    const Row& r = Cur().rows[row];
    D2D1_RECT_F tr = SliderTrack(RowRect(row));
    float t = std::clamp((x - tr.left) / (tr.right - tr.left), 0.0f, 1.0f);
    SetSlider(row, r.lo + t * (r.hi - r.lo));
}

void MouseMove(float x, float y) {
    if (g_dragRow >= 0) return SliderFromMouse(g_dragRow, x);
    if (g_editing) return;
    if (g_popupRow >= 0) {
        int k = PopupItemAt(x, y);
        if (k >= 0 && k != g_popupSel) {
            g_popupSel = k;
            Redraw();
        }
        return;
    }
    int i = RowAt(x, y);
    if (i >= 0 && Focusable(Cur().rows[i]) && (i != g_focus || g_sidebar)) {
        g_focus = i;
        g_sidebar = false;
        Redraw();
    }
}

void MouseDown(float x, float y) {
    g_padLast = false;
    if (g_editing) EndEdit(true);
    if (g_popupRow >= 0) {
        int k = PopupItemAt(x, y);
        int row = g_popupRow;
        g_popupRow = -1;
        if (k >= 0) SetChoice(row, k);
        Redraw();
        return;
    }
    int tab = TabAt(x, y);
    if (tab >= 0) return GoToPage(tab);
    int i = RowAt(x, y);
    if (i < 0 || !Focusable(Cur().rows[i])) return;
    g_focus = i;
    g_sidebar = false;
    const Row& r = Cur().rows[i];
    if (r.kind == Row::Choice) {
        if (x >= ValueX0() && x < ValueX0() + 34) SetChoice(i, r.cur - 1);
        else if (x >= X1() - 46) SetChoice(i, r.cur + 1);
        else Activate();
    } else if (r.kind == Row::Slider) {
        if (x >= ValueX0() - 4) {
            g_dragRow = i;
            SetCapture(g_hwnd);
            SliderFromMouse(i, x);
        }
    } else {
        Activate();
    }
    Redraw();
}

void Wheel(int delta) {
    if (g_popupRow >= 0) {
        int n = (int)Cur().rows[g_popupRow].options.size();
        g_popupFirst = std::clamp(g_popupFirst - delta / 120 * 2, 0, std::max(0, n - kPopupMax));
    } else {
        g_scroll -= delta / 120.0f * kRowH * 1.5f;
        ClampScroll();
    }
    Redraw();
}

// ---- controller -------------------------------------------------------------------------------
typedef DWORD(WINAPI* GetStateFn)(DWORD, XINPUT_STATE*);
GetStateFn g_getState = nullptr;

void LoadXInput() {
    for (const wchar_t* name : {L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll"}) {
        if (HMODULE m = LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
            g_getState = (GetStateFn)GetProcAddress(m, "XInputGetState");
            if (g_getState) return;
        }
    }
}

struct Repeat {
    bool down = false;
    DWORD next = 0;
    bool Fire(bool now, DWORD tick) {
        if (!now) {
            down = false;
            return false;
        }
        if (!down) {
            down = true;
            next = tick + 380;
            return true;
        }
        if ((LONG)(tick - next) >= 0) {
            next = tick + 95;
            return true;
        }
        return false;
    }
};

void PollPad() {
    static int user = -1;
    static DWORD nextScan = 0;
    static WORD prevButtons = 0;
    static Repeat up, down, left, right;
    if (!g_getState) return;
    DWORD tick = GetTickCount();
    XINPUT_STATE st = {};
    PadNow now;
    if (user >= 0 && g_getState((DWORD)user, &st) != ERROR_SUCCESS) user = -1;
    if (user < 0 && (LONG)(tick - nextScan) >= 0) {
        nextScan = tick + 1000;
        for (int i = 0; i < 4 && user < 0; ++i)
            if (g_getState((DWORD)i, &st) == ERROR_SUCCESS) user = i;
    }
    if (user >= 0) {
        auto axis = [](SHORT v) { return v < 0 ? v / 32768.0f : v / 32767.0f; };
        now.connected = true;
        now.buttons = st.Gamepad.wButtons;
        now.lx = axis(st.Gamepad.sThumbLX);
        now.ly = axis(st.Gamepad.sThumbLY);
        now.rx = axis(st.Gamepad.sThumbRX);
        now.ry = axis(st.Gamepad.sThumbRY);
        now.lt = st.Gamepad.bLeftTrigger / 255.0f;
        now.rt = st.Gamepad.bRightTrigger / 255.0f;
    }
    bool changed = now.connected != g_pad.connected || now.buttons != g_pad.buttons || std::fabs(now.lx - g_pad.lx) + std::fabs(now.ly - g_pad.ly) +
                   std::fabs(now.rx - g_pad.rx) + std::fabs(now.ry - g_pad.ry) + std::fabs(now.lt - g_pad.lt) + std::fabs(now.rt - g_pad.rt) > 0.004f;
    bool statusChanged = now.connected != g_pad.connected;
    g_pad = now;
    if (statusChanged || (changed && g_pages.size() > 4 && g_pages[g_page].title == L"Controller")) Redraw();

    WORD pressed = now.buttons & ~prevButtons;
    prevButtons = now.buttons;
    if (GetForegroundWindow() != g_hwnd || g_game) return;
    bool u = (now.buttons & XINPUT_GAMEPAD_DPAD_UP) || now.ly > 0.6f, d = (now.buttons & XINPUT_GAMEPAD_DPAD_DOWN) || now.ly < -0.6f;
    bool l = (now.buttons & XINPUT_GAMEPAD_DPAD_LEFT) || now.lx < -0.6f, r = (now.buttons & XINPUT_GAMEPAD_DPAD_RIGHT) || now.lx > 0.6f;
    Cmd cmds[9];
    int n = 0;
    if (up.Fire(u, tick)) cmds[n++] = C_UP;
    if (down.Fire(d, tick)) cmds[n++] = C_DOWN;
    if (left.Fire(l, tick)) cmds[n++] = C_LEFT;
    if (right.Fire(r, tick)) cmds[n++] = C_RIGHT;
    if (pressed & XINPUT_GAMEPAD_A) cmds[n++] = C_ACCEPT;
    if (pressed & XINPUT_GAMEPAD_B) cmds[n++] = C_BACK;
    if (pressed & XINPUT_GAMEPAD_LEFT_SHOULDER) cmds[n++] = C_PREV;
    if (pressed & XINPUT_GAMEPAD_RIGHT_SHOULDER) cmds[n++] = C_NEXT;
    if (pressed & XINPUT_GAMEPAD_START) cmds[n++] = C_PLAY;
    if (n && !g_padLast) {
        g_padLast = true;
        Redraw();
    }
    for (int i = 0; i < n; ++i) Command(cmds[i]);
}

// ---- the game ---------------------------------------------------------------------------------
void GameEnded() {
    DWORD code = 0;
    GetExitCodeProcess(g_game, &code);
    CloseHandle(g_game);
    g_game = nullptr;
    DWORD ran = GetTickCount() - g_gameStarted;
    Locate();
    Rebuild();
    ShowWindow(g_hwnd, SW_SHOW);
    SetForegroundWindow(g_hwnd);
    if (code != 0 || ran < 4000) {
        wchar_t buf[256];
        swprintf(buf, 256, L"The game closed %s (exit code %lu). If it keeps happening, choose the fallback renderer on the Graphics page and look at hardwar-reset.log in the game folder.",
                 ran < 4000 ? L"right after starting" : L"with an error", (unsigned long)code);
        Notify(buf);
    }
}

void Tick() {
    if (g_game && WaitForSingleObject(g_game, 0) == WAIT_OBJECT_0) GameEnded();
    PollPad();
    if (!g_notice.empty() && (LONG)(GetTickCount() - g_noticeUntil) >= 0) {
        g_notice.clear();
        Redraw();
    }
}

// ---- a picture of the launcher, for tests --------------------------------------------------------
// Draws the launcher as it is now into a picture file: for that one drawing a bitmap takes the
// window's place. (A window on a desktop that is not shown cannot be photographed from outside,
// and tests run on such a desktop.)
bool DrawToFile(const wchar_t* path, float scale) {
    UINT w = (UINT)std::lround(kW * scale), h = (UINT)std::lround(kH * scale);
    IWICImagingFactory* wic = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return false;
    IWICBitmap* bitmap = nullptr;
    bool ok = false;
    if (SUCCEEDED(wic->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap))) {
        DropTarget();
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96 * scale, 96 * scale);
        if (SUCCEEDED(g_d2d->CreateWicBitmapRenderTarget(bitmap, props, &g_target))) {
            g_target->CreateSolidColorBrush(Col(cText), &g_brush);
            g_target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
            Draw();
            DropTarget();   // the window gets a target of its own again when it is next drawn
            IWICBitmapLock* lock = nullptr;
            WICRect all = {0, 0, (INT)w, (INT)h};
            if (SUCCEEDED(bitmap->Lock(&all, WICBitmapLockRead, &lock))) {
                UINT stride = 0, size = 0;
                BYTE* pixels = nullptr;
                lock->GetStride(&stride);
                lock->GetDataPointer(&size, &pixels);
                ok = SavePngBGRA(path, (int)w, (int)h, pixels, (int)stride);
                lock->Release();
            }
        }
        bitmap->Release();
    }
    wic->Release();
    return ok;
}

// In a test run (one with its own settings file named in the environment) a test asks for such a
// picture with this message; the file's name comes as a global atom.
UINT g_shotMessage = 0;

// ---- window -----------------------------------------------------------------------------------
float ToDip(int px) { return px * 96.0f / g_dpi; }

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            BeginPaint(hwnd, &ps);
            Draw();
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_SIZE:
            if (g_windowTarget) g_windowTarget->Resize(D2D1::SizeU(LOWORD(lp), HIWORD(lp)));
            return 0;
        case WM_DPICHANGED: {
            g_dpi = (float)HIWORD(wp);
            const RECT* rc = (const RECT*)lp;
            SetWindowPos(hwnd, nullptr, rc->left, rc->top, rc->right - rc->left, rc->bottom - rc->top, SWP_NOZORDER | SWP_NOACTIVATE);
            if (g_target) g_target->SetDpi(g_dpi, g_dpi);   // the wordmark is remade for the new scaling when next drawn
            Redraw();
            return 0;
        }
        case WM_TIMER: Tick(); return 0;
        case WM_MOUSEMOVE: MouseMove(ToDip(GET_X_LPARAM(lp)), ToDip(GET_Y_LPARAM(lp))); return 0;
        case WM_LBUTTONDOWN: MouseDown(ToDip(GET_X_LPARAM(lp)), ToDip(GET_Y_LPARAM(lp))); return 0;
        case WM_LBUTTONUP:
            if (g_dragRow >= 0) {
                g_dragRow = -1;
                ReleaseCapture();
            }
            return 0;
        case WM_MOUSEWHEEL: Wheel(GET_WHEEL_DELTA_WPARAM(wp)); return 0;
        case WM_CHAR:
            if (g_editing) {
                wchar_t c = (wchar_t)wp;
                if (c == 8) {
                    if (!g_editText.empty()) g_editText.pop_back();
                } else if (c >= 32 && c < 127 && g_editText.size() < 40) {
                    g_editText.push_back(c);
                }
                Redraw();
            }
            return 0;
        case WM_KEYDOWN: {
            g_padLast = false;
            bool shift = GetKeyState(VK_SHIFT) < 0;
            switch (wp) {
                case VK_UP: Command(C_UP); break;
                case VK_DOWN: Command(C_DOWN); break;
                case VK_LEFT: if (!g_editing) Command(C_LEFT); break;
                case VK_RIGHT: if (!g_editing) Command(C_RIGHT); break;
                case VK_RETURN: Command(C_ACCEPT); break;
                case VK_SPACE: if (!g_editing) Command(C_ACCEPT); break;
                case VK_ESCAPE: Command(C_BACK); break;
                case VK_TAB: if (!g_editing) Command(shift ? C_PREV : C_NEXT); break;
                case VK_PRIOR: if (!g_editing) Command(C_PREV); break;
                case VK_NEXT: if (!g_editing) Command(C_NEXT); break;
                case VK_F5: if (!g_editing) Command(C_PLAY); break;
                default: break;
            }
            return 0;
        }
        case WM_ACTIVATE:
            if (LOWORD(wp) != WA_INACTIVE && !g_game) {
                Locate();   // displays and saves may have changed while away
                Rebuild();
            }
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    if (g_shotMessage && msg == g_shotMessage) {
        wchar_t path[MAX_PATH];
        bool ok = GlobalGetAtomNameW((ATOM)wp, path, MAX_PATH) > 0 && DrawToFile(path, g_dpi / 96.0f);
        InvalidateRect(hwnd, nullptr, FALSE);
        return ok ? 1 : 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

// ---- for pages.cpp ----------------------------------------------------------------------------
void Notify(const std::wstring& message) {
    g_notice = message;
    g_noticeUntil = GetTickCount() + 9000;
    Redraw();
}

bool ChooseFolder(const std::wstring& startIn, std::wstring& chosen) {
    IFileOpenDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return false;
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    dialog->SetTitle(L"Choose the folder Hardwar is installed in (the one with HardwarW.exe)");
    if (!startIn.empty()) {
        IShellItem* start = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(startIn.c_str(), nullptr, IID_PPV_ARGS(&start)))) {
            dialog->SetFolder(start);
            start->Release();
        }
    }
    bool ok = false;
    if (SUCCEEDED(dialog->Show(g_hwnd))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                chosen = path;
                CoTaskMemFree(path);
                ok = true;
            }
            item->Release();
        }
    }
    dialog->Release();
    return ok;
}

void GoToPage(int index) {
    if (index < 0 || index >= (int)g_pages.size()) return;
    g_page = index;
    g_popupRow = -1;
    g_sidebar = false;
    Layout();
    FocusFirst();
    Redraw();
}

void PlayGame(const std::wstring& arguments) {
    if (g_game) return;
    ApplyDisplay();
    std::wstring error;
    if (!StartGame(arguments, &g_game, error)) {
        g_game = nullptr;
        Notify(error);
        return;
    }
    g_gameStarted = GetTickCount();
    ShowWindow(g_hwnd, SW_HIDE);   // back when the game ends
}

// "--shot <file.png> [page] [row] [popup]": draws one page into a picture instead of opening the
// window. Used to check the interface without a person looking at it.
static int SavePicture(int argc, wchar_t** argv) {
    Rebuild();
    GoToPage(argc > 3 ? _wtoi(argv[3]) : 0);
    if (argc > 4) {
        int row = _wtoi(argv[4]);
        if (row >= 0 && row < (int)Cur().rows.size()) g_focus = row;
        EnsureVisible();
    }
    if (argc > 5 && g_focus >= 0 && Cur().rows[g_focus].kind == Row::Choice) OpenPopup(g_focus);
    wchar_t held[32];
    if (GetEnvironmentVariableW(L"HARDWAR_RESET_TEST_PAD", held, 32) > 0) {   // for tests: a controller with these buttons held (XInput bits, hex)
        g_pad.connected = true;
        g_pad.buttons = (WORD)wcstoul(held, nullptr, 16);
    }
    return DrawToFile(argv[2], 1.5f) ? 0 : 2;
}

int Run(HINSTANCE instance) {
    const wchar_t* kClass = L"HardwarResetWindow";
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int shotAt = -1;   // "--shot <file.png> ..." takes the rest of the command line
    for (int i = 1; argv && i + 1 < argc && shotAt < 0; ++i)
        if (wcscmp(argv[i], L"--shot") == 0) shotAt = i;
    bool picture = shotAt >= 0;
    // --game <folder>: where Hardwar is installed (remembered); --game auto: find it automatically again
    std::wstring gameError;
    for (int i = 1; argv && i + 1 < argc && (shotAt < 0 || i < shotAt); ++i)
        if (wcscmp(argv[i], L"--game") == 0) SetGameDir(_wcsicmp(argv[i + 1], L"auto") == 0 ? L"" : argv[i + 1], gameError);
    if (HWND other = picture ? nullptr : FindWindowW(kClass, nullptr)) {   // already open: bring that one forward
        ShowWindow(other, SW_RESTORE);
        SetForegroundWindow(other);
        return 0;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);   // the folder picker, and WIC when saving a picture
    Locate();
    AskGraphics();   // (the answer is wanted when the Graphics page is put together)
    LoadXInput();

    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &g_d2d)) ||
        FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&g_dw))) {
        MessageBoxW(nullptr, L"Direct2D is not available on this system.", L"Hardwar Reset", MB_ICONERROR);
        return 1;
    }
    g_fLogo = Font(L"Segoe UI", 30, DWRITE_FONT_WEIGHT_BLACK);
    g_fTitle = Font(L"Segoe UI", 24, DWRITE_FONT_WEIGHT_SEMI_LIGHT);
    g_fRow = Font(L"Segoe UI", 15, DWRITE_FONT_WEIGHT_NORMAL);
    g_fRowBold = Font(L"Segoe UI", 15, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    g_fSmall = Font(L"Segoe UI", 12, DWRITE_FONT_WEIGHT_NORMAL);
    g_fHead = Font(L"Segoe UI", 11.5f, DWRITE_FONT_WEIGHT_BOLD);
    g_fHelp = Font(L"Segoe UI", 13, DWRITE_FONT_WEIGHT_NORMAL, true);
    if (picture) return SavePicture(argc - (shotAt - 1), argv + (shotAt - 1));

    WNDCLASSEXW wc = {sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = kClass;
    // the program's own icon, in the sizes this system uses for the taskbar and the title bar
    wc.hIcon = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_SHARED);
    wc.hIconSm = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED);
    RegisterClassExW(&wc);

    // centred on the main screen, sized for that screen's scaling
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    POINT origin = {0, 0};
    HMONITOR mon = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = {sizeof(mi)};
    GetMonitorInfoW(mon, &mi);
    g_dpi = (float)GetDpiForSystem();
    RECT rc = {0, 0, (LONG)std::lround(kW * g_dpi / 96), (LONG)std::lround(kH * g_dpi / 96)};
    AdjustWindowRectExForDpi(&rc, style, FALSE, 0, (UINT)g_dpi);
    int ww = rc.right - rc.left, wh = rc.bottom - rc.top;
    g_hwnd = CreateWindowExW(0, kClass, L"Hardwar Reset", style, mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - ww) / 2,
                             mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - wh) / 2, ww, wh, nullptr, nullptr, instance, nullptr);
    if (!g_hwnd) return 1;
    UINT real = GetDpiForWindow(g_hwnd);
    if (real && real != (UINT)g_dpi) {   // the window landed on a screen with other scaling
        g_dpi = (float)real;
        RECT r2 = {0, 0, (LONG)std::lround(kW * g_dpi / 96), (LONG)std::lround(kH * g_dpi / 96)};
        AdjustWindowRectExForDpi(&r2, style, FALSE, 0, real);
        SetWindowPos(g_hwnd, nullptr, 0, 0, r2.right - r2.left, r2.bottom - r2.top, SWP_NOMOVE | SWP_NOZORDER);
    }

    if (GetEnvironmentVariableW(L"HARDWAR_RESET_TEST_INI", nullptr, 0) > 0) g_shotMessage = RegisterWindowMessageW(L"HardwarResetTestShot");
    Rebuild();
    FocusFirst();
    if (!gameError.empty()) Notify(gameError);
    SetTimer(g_hwnd, 1, 16, nullptr);
    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    DropTarget();
    return 0;
}

}  // namespace hw::launcher

namespace hw::launcher {
int Run(HINSTANCE instance);
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) { return hw::launcher::Run(instance); }
