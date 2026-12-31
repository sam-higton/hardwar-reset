#pragma once
// Xbox controller support.
//
// The controller is read through XInput and reaches the game three ways:
//   - steering: a virtual DirectInput joystick that the game picks up as its flight stick, so
//     pitch and turn are analog;
//   - everything else in flight: key presses, looked up from the game's own key bindings
//     (registry values "Con <Action>"), so they follow whatever the keys are bound to;
//   - in the game's menus (start screens, hangar, terminals, pause menu): the D-pad and left
//     stick move the menu's own highlight and A chooses (patches/menunav.cpp); the right stick
//     moves the Windows cursor inside the game's picture, and A then clicks.
// Which of the two modes applies follows the game's own "a screen with a pointer is up" state.
#include <windows.h>
#include <dinput.h>

namespace hw::pad {

void Init();        // reads [controller] from hardwar-reset.ini; safe to call more than once
bool Enabled();
bool Connected();   // a controller (or the scripted one) answered at the last poll
bool InUse();       // ...and something on it was touched in the last few seconds
bool AnalogThrottle();   // [controller] sticky_throttle=0: thrust follows the position of its input (the virtual joystick's Z axis)

// Once or more per frame: reads the controller and updates keys, pointer and steering.
void Frame();

// The virtual joystick.
extern const GUID kVirtualInstanceGuid;
void FillInstance(DIDEVICEINSTANCEA* inst);
IDirectInputDevice8A* CreateVirtualDevice();

// True for DirectInput devices that are really XInput controllers (hidden from the game so the
// same controller is not seen twice).
bool IsXInputProduct(const GUID& productGuid);

// Test hook (input script): a controller state that replaces the real one. buttons uses the
// XInput bit layout; sticks are -1..1 (up and right positive), triggers 0..1.
void SetScripted(bool on, unsigned buttons, float lx, float ly, float rx, float ry, float lt, float rt);

}  // namespace hw::pad
