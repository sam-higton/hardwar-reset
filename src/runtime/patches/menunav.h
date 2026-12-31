#pragma once
// Controller navigation of the game's own menus.
//
// The game builds every menu (start screens, hangar terminals, the console) with one small
// module: a list of up to 10 options, up to 15 rectangular hotspots and four arrow buttons, and
// one routine that each frame reads the mouse (or, for one kind of menu, the arrow keys) and
// reports what was chosen. That routine's callers are redirected here: after the game has looked
// at the mouse, steps from the controller move a highlight between the same entries and
// "accept" reports the highlighted one exactly as a click would.

namespace hw::menunav {

enum Event { EV_UP, EV_DOWN, EV_LEFT, EV_RIGHT, EV_ACCEPT, EV_BACK, EV_PREV, EV_NEXT, EV_COUNT };

// From the controller code.
void Push(Event e);
bool Active();          // the game is showing a menu (it asked for menu input a moment ago)
bool AcceptsA();        // A selects the highlighted entry; otherwise A is a mouse click at the pointer
bool HasBack();         // the menu on screen has a way out of its own ("Exit", "Cancel"; "Continue" on the pause menu)
void PointerMoved();    // the controller moved the pointer: the highlight follows the pointer again

// From the hook: `result` is what the game's routine returned, `out` its second result.
int AfterMenuInput(int* out, int result);

}  // namespace hw::menunav
