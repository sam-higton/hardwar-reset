#pragma once
// The controller's inputs, the game's actions and the two built-in layouts. Shared by the
// runtime (which applies them) and the launcher (which shows and edits them).
//
// hardwar-reset.ini:
//   [controller]         preset=modern|classic, plus the tuning values
//   [controller.flight]  <input>=<binding>      overrides one input of the layout
//                        <input>_tap=<binding>  for an input bound to "shift": a short press on its own
//   [controller.shift]   <input>=<binding>      the same while the shift input is held
// A binding is an action name from kActions, "key <DirectInput scancode>", "shift", "cycle view"
// or "none".

namespace hw::padmap {

enum Input {
    IN_A, IN_B, IN_X, IN_Y, IN_LB, IN_RB, IN_LT, IN_RT, IN_BACK, IN_START, IN_LS, IN_RS,
    IN_UP, IN_DOWN, IN_LEFT, IN_RIGHT,
    IN_LS_UP, IN_LS_DOWN, IN_LS_LEFT, IN_LS_RIGHT,
    IN_RS_UP, IN_RS_DOWN, IN_RS_LEFT, IN_RS_RIGHT,
    IN_COUNT
};

// names in hardwar-reset.ini
inline const wchar_t* const kInputNames[IN_COUNT] = {
    L"a", L"b", L"x", L"y", L"lb", L"rb", L"lt", L"rt", L"back", L"start", L"ls", L"rs",
    L"up", L"down", L"left", L"right",
    L"ls_up", L"ls_down", L"ls_left", L"ls_right",
    L"rs_up", L"rs_down", L"rs_left", L"rs_right",
};

// names shown to people
inline const wchar_t* const kInputLabels[IN_COUNT] = {
    L"A", L"B", L"X", L"Y", L"Left bumper (LB)", L"Right bumper (RB)", L"Left trigger (LT)", L"Right trigger (RT)",
    L"View button", L"Menu button", L"Left stick click", L"Right stick click",
    L"D-pad up", L"D-pad down", L"D-pad left", L"D-pad right",
    L"Left stick up", L"Left stick down", L"Left stick left", L"Left stick right",
    L"Right stick up", L"Right stick down", L"Right stick left", L"Right stick right",
};

// The game's actions: the name is the one in the game's key settings (registry value
// "Con <name>"), the scancode is the key the game gives it when nothing is stored.
struct ActionDef {
    const wchar_t* name;
    unsigned char scan;
    const wchar_t* label;   // shown to people
};
inline const ActionDef kActions[] = {
    {L"Fire", 57, L"Fire selected weapon"},
    {L"Target", 20, L"Target object in sights"},
    {L"Next Target", 21, L"Next radar target"},
    {L"Next Weapon", 17, L"Next weapon"},
    {L"Previous Weapon", 16, L"Previous weapon"},
    {L"Flare", 33, L"Launch flare"},
    {L"Chaff", 19, L"Launch chaff"},
    {L"Starshell", 31, L"Launch starshell"},
    {L"Drone", 32, L"Salvage drone"},
    {L"Jettison Cargo", 36, L"Jettison cargo"},
    {L"Accelerate", 45, L"More forward thrust"},
    {L"Brake", 44, L"More reverse thrust"},
    {L"Stop", 28, L"Stop"},
    {L"Ahead Max", 14, L"Ahead, maximum"},
    {L"Reverse Max", 54, L"Reverse, maximum"},
    {L"Up", 200, L"Rise (strafe up)"},
    {L"Down", 208, L"Descend (strafe down)"},
    {L"Left", 203, L"Strafe left"},
    {L"Right", 205, L"Strafe right"},
    {L"Jink/Strafe", 157, L"Jink / strafe modifier"},
    {L"Autopilot", 30, L"Autopilot"},
    {L"Navigation", 49, L"Navigation screen"},
    {L"Messages", 50, L"Messages"},
    {L"Console", 1, L"Console (Esc)"},
    {L"Nightscope", 23, L"Nightscope"},
    {L"HUD Function", 35, L"HUD function"},
    {L"Cockpit View", 59, L"Cockpit view"},
    {L"External View", 60, L"External view"},
    {L"Target View", 61, L"Target view"},
    {L"Chase View", 62, L"Chase view"},
    {L"InvTarget View", 63, L"Inverse target view"},
    {L"Padlock View", 64, L"Padlock view"},
    {L"View Special", 76, L"Centre the view"},
    {L"Pan View Up", 73, L"Look up"},
    {L"Pan View Down", 81, L"Look down"},
    {L"Pan View Left", 82, L"Look left"},
    {L"Pan View Right", 83, L"Look right"},
    {L"Zoom View In", 78, L"Zoom view in"},
    {L"Zoom View Out", 74, L"Zoom view out"},
    {L"Terminal", 24, L"Terminal"},
    {L"Chat", 46, L"Chat (network)"},
    {L"God Hangar", 34, L"God hangar"},
};
inline const int kActionCount = (int)(sizeof(kActions) / sizeof(kActions[0]));

struct Preset {
    const wchar_t* name;       // in the ini
    const wchar_t* label;
    bool steerLeft;            // which stick steers
    bool invertY;              // true: stick forward = nose down (flight stick); false: stick up = nose up
    const wchar_t* base[IN_COUNT];
    const wchar_t* shift[IN_COUNT];
    const wchar_t* backTap;    // short press of the View button on its own
};

// "Modern twin-stick": right stick aims, left stick moves.
inline const Preset kModern = {
    L"modern", L"Modern twin-stick", false, false,
    {L"Next Target", L"Flare", L"Next Weapon", L"Chaff", L"Down", L"Up", L"Target", L"Fire", L"shift", L"Console", L"Messages", L"cycle view",
     L"Ahead Max", L"Stop", L"Nightscope", L"Starshell",
     L"Accelerate", L"Brake", L"Left", L"Right",
     L"", L"", L"", L""},
    {L"Drone", L"Jettison Cargo", L"Previous Weapon", L"HUD Function", L"Target View", L"Padlock View", L"", L"", L"", L"", L"", L"View Special",
     L"Autopilot", L"Reverse Max", L"Zoom View Out", L"Zoom View In",
     L"", L"", L"", L"",
     L"Pan View Up", L"Pan View Down", L"Pan View Left", L"Pan View Right"},
    L"Navigation",
};

// "Classic flight stick": left stick flies, right stick jinks, thrust on the bumpers.
inline const Preset kClassic = {
    L"classic", L"Classic flight stick", true, true,
    {L"Next Target", L"Flare", L"Next Weapon", L"Chaff", L"Brake", L"Accelerate", L"Target", L"Fire", L"shift", L"Console", L"Messages", L"cycle view",
     L"Ahead Max", L"Stop", L"Nightscope", L"Starshell",
     L"", L"", L"", L"",
     L"Up", L"Down", L"Left", L"Right"},
    {L"Drone", L"Jettison Cargo", L"Previous Weapon", L"HUD Function", L"Target View", L"Padlock View", L"", L"", L"", L"", L"", L"View Special",
     L"Autopilot", L"Reverse Max", L"Zoom View Out", L"Zoom View In",
     L"Pan View Up", L"Pan View Down", L"Pan View Left", L"Pan View Right",
     L"", L"", L"", L""},
    L"Navigation",
};

inline const Preset& PresetByName(const wchar_t* name) { return _wcsicmp(name, L"classic") == 0 ? kClassic : kModern; }

inline bool IsSteerDirection(int input, bool steerLeft) {
    return steerLeft ? (input >= IN_LS_UP && input <= IN_LS_RIGHT) : (input >= IN_RS_UP && input <= IN_RS_RIGHT);
}

}  // namespace hw::padmap
