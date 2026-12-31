#include "input/inject.h"

#include <dinput.h>
#include <mutex>

namespace hw::inject {

static std::mutex s_mutex;
static bool s_active = false;
static BYTE s_keys[256];
static std::deque<KeyEvent> s_keyEvents;
static LONG s_accX = 0, s_accY = 0;
static BYTE s_buttons = 0;
static std::deque<MouseEvent> s_mouseEvents;
static bool s_mouseEventsMode = false;

bool Active() { return s_active; }
void SetActive() { s_active = true; }

void KeySet(BYTE scan, bool down) {
    std::lock_guard<std::mutex> lock(s_mutex);
    if ((s_keys[scan] != 0) == down) return;
    s_keys[scan] = down ? 0x80 : 0;
    s_keyEvents.push_back({scan, down});
    if (s_keyEvents.size() > 512) s_keyEvents.pop_front();
}

void MouseMove(int dx, int dy) {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_mouseEventsMode) {
        if (dx) s_mouseEvents.push_back({(int)DIMOFS_X, dx});
        if (dy) s_mouseEvents.push_back({(int)DIMOFS_Y, dy});
        while (s_mouseEvents.size() > 512) s_mouseEvents.pop_front();
    } else {
        s_accX += dx;
        s_accY += dy;
    }
}

void MouseButton(int button, bool down) {
    std::lock_guard<std::mutex> lock(s_mutex);
    BYTE bit = (BYTE)(1u << button);
    if (((s_buttons & bit) != 0) == down) return;
    if (down) s_buttons |= bit; else s_buttons &= (BYTE)~bit;
    s_mouseEvents.push_back({(int)DIMOFS_BUTTON0 + button, down ? 0x80 : 0});
    while (s_mouseEvents.size() > 512) s_mouseEvents.pop_front();
}

void MergeKeyState(BYTE* state256) {
    std::lock_guard<std::mutex> lock(s_mutex);
    for (int i = 0; i < 256; ++i) state256[i] |= s_keys[i];
}

bool PopKeyEvent(KeyEvent& ev) {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_keyEvents.empty()) return false;
    ev = s_keyEvents.front();
    s_keyEvents.pop_front();
    return true;
}

void TakeMouseDelta(LONG& dx, LONG& dy) {
    std::lock_guard<std::mutex> lock(s_mutex);
    dx = s_accX;
    dy = s_accY;
    s_accX = s_accY = 0;
}

BYTE MouseButtons() { return s_buttons; }

bool PopMouseEvent(MouseEvent& ev) {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_mouseEvents.empty()) return false;
    ev = s_mouseEvents.front();
    s_mouseEvents.pop_front();
    return true;
}

void MouseUsesEvents(bool events) {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_mouseEventsMode == events) return;
    s_mouseEventsMode = events;
    if (events) {
        // carry over motion gathered for the state path
        if (s_accX) s_mouseEvents.push_back({(int)DIMOFS_X, s_accX});
        if (s_accY) s_mouseEvents.push_back({(int)DIMOFS_Y, s_accY});
        s_accX = s_accY = 0;
    } else {
        // button edges are irrelevant to a state reader; drop queued motion into the accumulators
        for (auto& e : s_mouseEvents) {
            if (e.ofs == (int)DIMOFS_X) s_accX += e.data;
            if (e.ofs == (int)DIMOFS_Y) s_accY += e.data;
        }
        s_mouseEvents.clear();
    }
}

}  // namespace hw::inject
