#pragma once
// What the launcher knows and changes: where the game is, the state of the install, the saved
// worlds, the displays, and the settings (the game's own in the registry, the runtime's in
// hardwar-reset.ini).
#include <windows.h>

#include <string>
#include <vector>

#include "common/config.h"

namespace hw::launcher {

struct SaveFile {
    std::wstring path, name;
    FILETIME time;
};

struct Display {
    std::wstring device;   // as Windows names it: \\.\DISPLAY1
    int w = 0, h = 0;
    bool primary = false;
};

struct Size {
    int w, h;
};

struct Model {
    std::wstring gameDir;          // folder with HardwarW.exe; empty when it was not found
    Ini ini;                       // hardwar-reset.ini in that folder
    int foundBy = 0;               // 0 not found, 1 the folder the player chose, 2 beside this program, 3 the game's own settings, 4 the usual Steam folder
    std::wstring chosenDir;        // the player's choice (kept in the registry); empty = find the game automatically
    bool chosenMissing = false;    // a folder is chosen but HardwarW.exe is not in it
    bool exeFound = false;
    bool exeKnown = false;         // the UIM.06 build the runtime was written for
    bool runtimeInstalled = false;
    std::wstring runtimeVersion;
    bool runtimeCurrent = false;   // ...and the same version as this program
    bool canInstall = false;       // the runtime files are beside this program, ready to be copied into the game folder
    bool pathsMatch = false;       // the game's own folder settings point at gameDir
    std::wstring pathsDir;         // where they point
    bool pathsOk = false;          // the game's own registry paths point at existing folders
    int directPlay = -1;           // 1 installed, 0 not installed, -1 could not tell
    std::vector<Display> displays;
};
extern Model g_m;

void Locate();   // finds the game and fills in the checks; safe to call again

// The game folder. Choosing one stores the choice and points the game's own folder settings
// (data, videos, saved worlds) at it; an empty path goes back to finding the game automatically.
bool SetGameDir(const std::wstring& dir, std::wstring& error);
bool PointGameAtFolder(std::wstring& error);          // the game's own folder settings -> gameDir
bool InstallRuntime(std::wstring& error);             // copies dinput8.dll, dplayx.dll and the render helper into gameDir, and default settings if there are none
std::wstring OwnVersion();

// What this computer's graphics can do, as the render helper finds it (the launcher is a 32-bit
// program, and graphics drivers tell only 64-bit ones about ray tracing). The helper is asked
// once, in the background: AskGraphics starts it and returns at once, GraphicsAnswer waits a
// moment for the answer if it is still out.
struct GraphicsAnswered {
    int state = 0;                  // 0 not asked, 1 being asked, 2 answered, 3 no render helper to ask, 4 it gave no answer
    bool vulkan = false, rays = false;
    std::wstring card, why;         // the graphics card the Vulkan renderer would draw with; the reason for a no
};
void AskGraphics();
const GraphicsAnswered& GraphicsAnswer();

// The Hardwar wordmark from the game's own manager program (Hardman.exe): coverage of the
// letters and of the orange bracket, each 0..255, w x h. False when it is not there.
struct Wordmark {
    int w = 0, h = 0;
    std::vector<BYTE> letters, bracket;
};
bool LoadWordmark(Wordmark& out);

// saved worlds, newest first
std::wstring SaveDir();
std::vector<SaveFile> ListSaves();
std::wstring NextWorldName();
std::wstring CleanWorldName(const std::wstring& typed);   // what can be used as a file name; empty if nothing is left

// starting things; false with a reason on failure
bool StartGame(const std::wstring& arguments, HANDLE* process, std::wstring& error);
bool StartManager(std::wstring& error);

// display choices
const Display& ChosenDisplay();
void PictureShape(int& p, int& q);                 // width : height of the picture, reduced
std::vector<Size> GameSizes(int p, int q);         // resolutions the game can lay its HUD out for, in that shape
std::vector<Size> WindowSizes(int p, int q);
int NearestByHeight(const std::vector<Size>& sizes, int height);
// Writes the resolution, window size and mode that follow from the display choices.
void ApplyDisplay();

// ini helpers with the launcher's own section
std::wstring ShapeSetting();   // auto, 4:3, 16:10, 16:9, 21:9, 32:9

}  // namespace hw::launcher
