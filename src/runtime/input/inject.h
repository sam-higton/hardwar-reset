#pragma once
// Synthetic keyboard and mouse input that the DirectInput wrapper merges into what the game reads.
// Sources: the debug script (input/script.cpp) and, later, the controller mapping.
#include <windows.h>
#include <deque>

namespace hw::inject {

struct KeyEvent {
    BYTE scan;   // DIK_ code
    bool down;
};

struct MouseEvent {
    int ofs;     // DIMOFS_X, DIMOFS_Y, DIMOFS_Z or DIMOFS_BUTTON0..7
    LONG data;   // delta, or 0x80 / 0 for buttons
};

// --- producers ---
void KeySet(BYTE scan, bool down);      // level + edge event
void MouseMove(int dx, int dy);
void MouseButton(int button, bool down);
bool Active();                           // a test script is driving the game: device errors are covered up (the window
                                         // need not be in front). The controller does not set this.
void SetActive();

// --- consumers (called by the device wrappers) ---
void MergeKeyState(BYTE* state256);
bool PopKeyEvent(KeyEvent& ev);
void TakeMouseDelta(LONG& dx, LONG& dy);  // for state readers; clears the accumulators
BYTE MouseButtons();                      // bit n = button n held
bool PopMouseEvent(MouseEvent& ev);
void MouseUsesEvents(bool events);        // which path the game reads the mouse through

}  // namespace hw::inject
