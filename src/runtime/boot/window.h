#pragma once
// The game's main window, subclassed by the runtime.
//
// The game reads the menu pointer from WM_MOUSEMOVE (client pixels, which it scales to its fixed
// 640x400 menu space) and the buttons from WM_LBUTTONDOWN and friends. Everything that needs to
// stand between Windows and the game for those messages lives here:
//   - synthetic pointer input (test scripts now, the controller's pointer mode later);
//   - while a test script runs, the real mouse is kept away from the game so a run does not
//     depend on where the user's cursor happens to be (the real cursor is never moved);
//   - with our renderer, the window's shape (borderless or a normal window) and the conversion of
//     mouse positions from window pixels to the game's own resolution.
#include <windows.h>

namespace hw::window {

// Subclasses the window the first time it is seen. Safe to call repeatedly and from any thread.
void Attach(HWND hwnd);

// Delivers a mouse message to the game as if it came from Windows. x and y are client pixels
// in the coordinate space the game expects (its own resolution).
void PostMouse(UINT msg, int x, int y);

// While set, real mouse messages are dropped before the game sees them.
void BlockRealMouse(bool block);

// Our renderer only. Shapes the window for a frame of the given size according to [display] mode:
// "borderless" covers the monitor the window is on, "window" is a normal resizable window.
void ApplyLayout(int frameW, int frameH);

// Our renderer only. Records where the frame (frameW x frameH game pixels) is shown inside the
// client area, so real mouse positions can be converted to the game's coordinates.
void SetFrameMapping(int frameW, int frameH, int x, int y, int w, int h);

// --- controller pointer ---------------------------------------------------------------------
// True while the game's window is the one the user is working in.
bool IsForeground();

// Width of the game's picture in window pixels (0 while nothing is shown).
int PictureWidth();

// Moves the Windows cursor by a number of window pixels, keeping it inside the game's picture.
bool NudgeCursor(int dx, int dy);

// Where the Windows cursor is, in the game's coordinates. False when it is outside the picture.
bool CursorGamePos(int& x, int& y);

// Puts the Windows cursor on a point given in the game's coordinates (test scripts).
bool SetCursorGame(int x, int y);

}  // namespace hw::window
