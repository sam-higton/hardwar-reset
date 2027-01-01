// The launcher's pages: what each row shows and which setting it changes.
#include <windows.h>

#include <algorithm>
#include <cmath>

#include "common/padmap.h"
#include "launcher/app.h"
#include "launcher/model.h"

namespace hw::launcher {

using namespace hw::padmap;

namespace {

// ---- row builders ---------------------------------------------------------------------------
Row Header(const wchar_t* label) {
    Row r;
    r.kind = Row::Header;
    r.label = label;
    return r;
}
Row Info(const std::wstring& label, const std::wstring& value, int status = 0, const wchar_t* help = L"") {
    Row r;
    r.kind = Row::Info;
    r.label = label;
    r.value = value;
    r.status = status;
    r.help = help;
    return r;
}
Row Choice(const wchar_t* label, std::vector<std::wstring> options, std::function<int()> get, std::function<void(int)> set, const wchar_t* help) {
    Row r;
    r.kind = Row::Choice;
    r.label = label;
    r.options = std::move(options);
    r.get = std::move(get);
    r.set = std::move(set);
    r.help = help;
    return r;
}
Row Toggle(const wchar_t* label, std::function<int()> get, std::function<void(int)> set, const wchar_t* help) {
    Row r = Choice(label, {L"Off", L"On"}, std::move(get), std::move(set), help);
    r.kind = Row::Toggle;
    return r;
}
Row Slider(const wchar_t* label, float lo, float hi, float step, std::function<float()> get, std::function<void(float)> set,
           std::function<std::wstring(float)> format, const wchar_t* help) {
    Row r;
    r.kind = Row::Slider;
    r.label = label;
    r.lo = lo;
    r.hi = hi;
    r.step = step;
    r.getf = std::move(get);
    r.setf = std::move(set);
    r.format = std::move(format);
    r.help = help;
    return r;
}
Row Button(const std::wstring& label, std::function<void()> act, const wchar_t* help, const std::wstring& value = L"") {
    Row r;
    r.kind = Row::Button;
    r.label = label;
    r.act = std::move(act);
    r.help = help;
    r.value = value;
    return r;
}

std::wstring Percent(float v) { return std::to_wstring((int)std::lround(v * 100)) + L"%"; }
std::wstring OffOrPercent(float v) { return v < 0.005f ? std::wstring(L"Off") : Percent(v); }

// ---- settings shorthands ----------------------------------------------------------------------
Row IniToggle(const wchar_t* label, const wchar_t* section, const wchar_t* key, bool def, const wchar_t* help) {
    return Toggle(label, [=] { return g_m.ini.GetBool(section, key, def) ? 1 : 0; }, [=](int v) { g_m.ini.SetInt(section, key, v); }, help);
}
Row IniSlider(const wchar_t* label, const wchar_t* section, const wchar_t* key, float def, float lo, float hi, float step, const wchar_t* help,
              std::function<std::wstring(float)> format = Percent) {
    return Slider(label, lo, hi, step, [=] { return (float)g_m.ini.GetFloat(section, key, def); },
                  [=](float v) { g_m.ini.SetFloat(section, key, std::round(v * 1000) / 1000); }, std::move(format), help);
}
// one of a fixed set of integer values in the ini
Row IniPick(const wchar_t* label, const wchar_t* section, const wchar_t* key, int def, std::vector<int> values, std::vector<std::wstring> names,
            const wchar_t* help) {
    return Choice(label, std::move(names),
                  [=] {
                      int v = g_m.ini.GetInt(section, key, def), best = 0;
                      for (int i = 0; i < (int)values.size(); ++i)
                          if (std::abs(values[i] - v) < std::abs(values[best] - v)) best = i;
                      return best;
                  },
                  [=](int i) { g_m.ini.SetInt(section, key, values[i]); }, help);
}
Row RegToggle(const wchar_t* label, const wchar_t* name, int def, const wchar_t* help) {
    return Toggle(label, [=] { return gamereg::GetIntOr(name, def) ? 1 : 0; }, [=](int v) { gamereg::SetInt(name, v); }, help);
}
Row RegPick(const wchar_t* label, const wchar_t* name, int def, std::vector<std::wstring> names, const wchar_t* help) {
    int count = (int)names.size();
    return Choice(label, std::move(names), [=] { return std::clamp(gamereg::GetIntOr(name, def), 0, count - 1); },
                  [=](int v) { gamereg::SetInt(name, v); }, help);
}

std::wstring When(const FILETIME& ft) {
    FILETIME local;
    SYSTEMTIME st;
    if (!FileTimeToLocalFileTime(&ft, &local) || !FileTimeToSystemTime(&local, &st)) return L"";
    wchar_t date[64] = L"", time[64] = L"";
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &st, nullptr, date, 64, nullptr);
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &st, nullptr, time, 64);
    return std::wstring(date) + L"  " + time;
}

std::wstring ShapeName(int w, int h) {
    double r = (double)w / h;
    struct Known { double r; const wchar_t* name; };
    for (const Known& k : {Known{4.0 / 3, L"4:3"}, Known{1.25, L"5:4"}, Known{1.6, L"16:10"}, Known{16.0 / 9, L"16:9"}, Known{64.0 / 27, L"21:9"},
                           Known{43.0 / 18, L"21:9"}, Known{2.4, L"21:9"}, Known{32.0 / 9, L"32:9"}, Known{3.6, L"32:10"}})
        if (std::fabs(r - k.r) < 0.012) return k.name;
    wchar_t buf[32];
    swprintf(buf, 32, L"%.2f:1", r);
    return buf;
}

std::wstring SizeName(const Size& s) { return std::to_wstring(s.w) + L" \u00D7 " + std::to_wstring(s.h); }

// ---- Play --------------------------------------------------------------------------------------
std::wstring g_newName;

Page PlayPage() {
    Page page;
    page.title = L"Play";
    std::vector<SaveFile> saves = ListSaves();
    std::wstring dir = SaveDir();

    page.rows.push_back(Header(L"Continue"));
    if (saves.empty()) page.rows.push_back(Info(L"No saved worlds yet", L""));
    for (size_t i = 0; i < saves.size(); ++i) {
        std::wstring path = saves[i].path;
        Row r = Button(saves[i].name, [path] { PlayGame(L"/t:load \"" + path + L"\""); },
                       L"Loads this world. The game saves to the same file when you save at a hangar's terminal.", When(saves[i].time));
        r.primary = i == 0;
        page.rows.push_back(r);
    }

    page.rows.push_back(Header(L"New world"));
    if (g_newName.empty() || GetFileAttributesW((dir + L"\\" + g_newName + L".sav").c_str()) != INVALID_FILE_ATTRIBUTES) g_newName = NextWorldName();
    {
        Row r;
        r.kind = Row::Text;
        r.label = L"Name";
        r.gets = [] { return g_newName; };
        r.sets = [](const std::wstring& s) {
            std::wstring clean = CleanWorldName(s);
            g_newName = clean.empty() ? NextWorldName() : clean;
        };
        r.help = L"The name of the save file for the new world. Press Enter to type a different one.";
        page.rows.push_back(r);
    }
    {
        Row r = Button(L"Start a new world", [dir] {
            std::wstring name = CleanWorldName(g_newName);
            if (name.empty()) return Notify(L"Give the world a name first.");
            std::wstring path = dir + L"\\" + name + L".sav";
            if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return Notify(L"A world called \"" + name + L"\" already exists. Choose another name.");
            PlayGame(L"/t:new \"" + path + L"\"");
        }, L"Starts a new game. You pick your pilot and career in the game itself.");
        r.primary = saves.empty();
        page.rows.push_back(r);
    }

    page.rows.push_back(Header(L"More"));
    page.rows.push_back(Button(L"Open the original manager", [] {
        std::wstring error;
        if (!StartManager(error)) Notify(error);
    }, L"The game's own settings program: multiplayer, moth skins and keyboard bindings. Display settings made there are replaced by the ones here when you start the game from this launcher.", L"multiplayer, skins, keys"));

    // where the game is, and whether everything it needs is in place there
    page.rows.push_back(Header(L"Game folder"));
    {
        static std::wstring help;
        const wchar_t* how = g_m.foundBy == 1 ? L"This is the folder you chose. " : g_m.foundBy == 2 ? L"Found beside this program. " : g_m.foundBy == 3 ? L"Found through the game's own settings. "
                           : g_m.foundBy == 4 ? L"Found in the usual Steam folder. " : L"";
        help = std::wstring(how) + L"Choose another folder if Hardwar is installed somewhere else: the game's own folder settings (data, videos, saved worlds) are then pointed at it too. "
               L"The same can be done when starting this program:  HardwarReset.exe --game \"folder\"";
        page.rows.push_back(Button(g_m.exeFound ? g_m.gameDir : L"Hardwar was not found", [] {
            std::wstring chosen, error;
            if (!ChooseFolder(g_m.exeFound ? g_m.gameDir : g_m.chosenDir, chosen)) return;
            if (!SetGameDir(chosen, error)) return Notify(error);
            Notify(g_m.runtimeInstalled ? L"Game folder set." : L"Game folder set. The Hardwar Reset files are not in it yet: see below.");
        }, help.c_str(), L"Change"));
    }
    if (g_m.chosenMissing) {
        static std::wstring help;
        help = L"The folder chosen earlier, " + g_m.chosenDir + L", has no HardwarW.exe in it any more. Choose the folder again, or let the game be found automatically.";
        page.rows.push_back(Info(L"Chosen folder", L"the game is not there", 3, help.c_str()));
    }
    if (!g_m.chosenDir.empty())
        page.rows.push_back(Button(L"Find the game automatically", [] {
            std::wstring error;
            SetGameDir(L"", error);
            Notify(g_m.exeFound ? L"Looking beside this program, in the game's own settings and in the usual Steam folder: found " + g_m.gameDir + L"." : L"Hardwar was not found automatically.");
        }, L"Forgets the chosen folder and looks for the game beside this program, where the game's own settings say it is, and in the usual Steam folder.", L"forget the choice"));

    if (!g_m.exeFound) {
        page.rows.push_back(Info(L"Game", L"not found", 3, L"HardwarW.exe was not found. Choose the folder Hardwar is installed in with the row above."));
    } else if (!g_m.exeKnown) {
        page.rows.push_back(Info(L"Game", L"a different version", 2,
                                 L"This HardwarW.exe is not the UIM.06 build Hardwar Reset was written for. The game will start as it always did, without the new renderer and patches."));
    } else {
        page.rows.push_back(Info(L"Game", L"Hardwar UIM.06", 1));
    }
    if (g_m.exeFound) {
        auto install = [] {
            std::wstring error;
            if (InstallRuntime(error)) Notify(L"The Hardwar Reset files are in the game folder now.");
            else Notify(error);
        };
        if (g_m.runtimeInstalled && g_m.runtimeCurrent) {
            page.rows.push_back(Info(L"Hardwar Reset files", L"in place, version " + g_m.runtimeVersion, 1));
        } else if (g_m.runtimeInstalled) {
            page.rows.push_back(Info(L"Hardwar Reset files", L"version " + g_m.runtimeVersion + L" (this program is " + OwnVersion() + L")", 2,
                                     L"dinput8.dll and dplayx.dll in the game folder are from another version of Hardwar Reset than this program. They work best as a matching set."));
            if (g_m.canInstall)
                page.rows.push_back(Button(L"Replace them with this program's version", install,
                                           L"Copies dinput8.dll, dplayx.dll and the render helper from this program's folder into the game folder, over the other version. Your settings are kept.", L"update"));
        } else {
            page.rows.push_back(Info(L"Hardwar Reset files", L"not in this folder", 3,
                                     L"dinput8.dll and dplayx.dll from Hardwar Reset have to be in the game folder: they are what gives the game its renderer and controller support. Without them the game starts as it always did."));
            if (g_m.canInstall)
                page.rows.push_back(Button(L"Put them in the game folder", install,
                                           L"Copies dinput8.dll, dplayx.dll and the render helper (HardwarResetRender.exe) from this program's folder into the game folder. Nothing that came with the game is replaced; a file of the same name from anything else stops the copy.", L"install"));
        }
        if (g_m.pathsMatch && !g_m.pathsOk)
            page.rows.push_back(Info(L"Game data", L"the DATA folder is missing", 3, L"This folder has HardwarW.exe but not the game's DATA folder beside it, so the game cannot start from here. Choose the folder of a complete install."));
        if (!g_m.pathsMatch) {
            static std::wstring help;
            help = g_m.pathsDir.empty() ? std::wstring(L"The game's own settings do not say where its data is.")
                                        : L"The game's own settings say its data, videos and saved worlds are in " + g_m.pathsDir + L", which is not this folder.";
            help += L" The row below points them at this folder.";
            page.rows.push_back(Info(L"Game's own folder settings", g_m.pathsDir.empty() ? L"not set" : L"point somewhere else", 2, help.c_str()));
            page.rows.push_back(Button(L"Point them at this folder", [] {
                std::wstring error;
                if (PointGameAtFolder(error)) Notify(L"The game now looks for its data, videos and saved worlds in " + g_m.gameDir + L".");
                else Notify(error);
            }, L"Writes this folder into the game's settings for its program, data, video and saved-world folders: the same settings its installer writes.", L"fix"));
        }
    }
    if (g_m.directPlay == 0)
        page.rows.push_back(Info(L"Multiplayer", L"needs DirectPlay", 2,
                                 L"Network play needs the Windows feature \"DirectPlay\" (under Legacy Components in \"Turn Windows features on or off\"). Playing on your own does not."));
    else if (g_m.directPlay == 1)
        page.rows.push_back(Info(L"Multiplayer", L"DirectPlay is installed", 1));
    return page;
}

// ---- Display -----------------------------------------------------------------------------------
Page DisplayPage() {
    Page page;
    page.title = L"Display";
    page.rows.push_back(Header(L"Screen"));

    std::vector<std::wstring> screens;
    for (size_t i = 0; i < g_m.displays.size(); ++i) {
        const Display& d = g_m.displays[i];
        screens.push_back(std::to_wstring(i + 1) + L":  " + std::to_wstring(d.w) + L" \u00D7 " + std::to_wstring(d.h) + (d.primary ? L"  (main)" : L""));
    }
    {
        Row r = Choice(L"Screen", screens,
                       [] {
                           const Display* chosen = &ChosenDisplay();
                           return (int)(chosen - g_m.displays.data());
                       },
                       [](int i) {
                           const Display& d = g_m.displays[i];
                           g_m.ini.SetStr(L"display", L"monitor", d.primary ? L"" : d.device);
                           ApplyDisplay();
                       },
                       L"The screen the game opens on.");
        r.enabled = g_m.displays.size() > 1;
        page.rows.push_back(r);
    }
    page.rows.push_back(Choice(L"Mode", {L"Borderless full screen", L"Window"},
                               [] { return g_m.ini.GetStr(L"display", L"mode", L"borderless") == L"window" ? 1 : 0; },
                               [](int i) {
                                   g_m.ini.SetStr(L"display", L"mode", i ? L"window" : L"borderless");
                                   ApplyDisplay();
                               },
                               L"Borderless fills the screen without changing its resolution, so switching to other programs is instant. The window can be resized freely."));

    const Display& d = ChosenDisplay();
    static const wchar_t* const kShapes[] = {L"auto", L"4:3", L"16:10", L"16:9", L"21:9", L"32:9"};
    page.rows.push_back(Choice(L"Picture shape", {L"Same as the screen  (" + ShapeName(d.w, d.h) + L")", L"4:3", L"16:10", L"16:9", L"21:9", L"32:9"},
                               [] {
                                   std::wstring s = ShapeSetting();
                                   for (int i = 0; i < 6; ++i)
                                       if (s == kShapes[i]) return i;
                                   return 0;
                               },
                               [](int i) {
                                   g_m.ini.SetStr(L"launcher", L"shape", kShapes[i]);
                                   ApplyDisplay();
                               },
                               L"The shape of the game's picture. On a screen of another shape the picture is centred with black bars. Wider shapes show more to the sides; up and down stays the same."));

    int p, q;
    PictureShape(p, q);
    std::vector<Size> game = GameSizes(p, q);
    std::vector<std::wstring> gameNames;
    for (size_t i = 0; i < game.size(); ++i) {
        std::wstring name = SizeName(game[i]);
        if (game.size() > 1 && i == 0) name += L"   (largest HUD)";
        if (game.size() > 1 && i + 1 == game.size()) name += L"   (smallest HUD)";
        gameNames.push_back(name);
    }
    page.rows.push_back(Choice(L"Game resolution", gameNames, [game] { return NearestByHeight(game, g_m.ini.GetInt(L"launcher", L"game_height", 720)); },
                               [game](int i) {
                                   g_m.ini.SetInt(L"launcher", L"game_height", game[i].h);
                                   ApplyDisplay();
                               },
                               L"Sets the size of the HUD and text: a lower resolution gives a larger HUD. The 3D view is drawn at the full resolution of the screen or window whatever is chosen here. The game itself cannot go beyond 2048 across."));

    std::vector<Size> wins = WindowSizes(p, q);
    std::vector<std::wstring> winNames;
    for (const Size& s : wins) winNames.push_back(SizeName(s));
    {
        Row r = Choice(L"Window size", winNames, [wins] { return NearestByHeight(wins, g_m.ini.GetInt(L"launcher", L"window_height", 720)); },
                       [wins](int i) {
                           g_m.ini.SetInt(L"launcher", L"window_height", wins[i].h);
                           ApplyDisplay();
                       },
                       L"The size the window opens at. It can be resized while playing.");
        r.enabled = g_m.ini.GetStr(L"display", L"mode", L"borderless") == L"window";
        page.rows.push_back(r);
    }
    page.rows.push_back(IniToggle(L"V-sync", L"display", L"vsync", true, L"Waits for the screen's refresh so the picture never tears."));

    page.rows.push_back(Header(L"View"));
    page.rows.push_back(IniToggle(L"Wide-screen correction", L"display", L"widescreen_fix", true,
                                  L"Keeps the view's proportions right on wide pictures. Off, the game stretches its 4:3 view across the whole width, as it originally did."));
    page.rows.push_back(IniSlider(L"Field of view", L"display", L"fov", 1.0f, 0.7f, 1.5f, 0.05f,
                                  L"100% is the game's own view. Higher shows more of the world, with more distortion towards the edges."));
    page.rows.push_back(Choice(L"Menu screens", {L"Original shape (4:3)", L"16:10", L"Fill the picture"},
                               [] {
                                   std::wstring s = g_m.ini.GetStr(L"display", L"menu_aspect", L"4:3");
                                   return s == L"stretch" ? 2 : s == L"16:10" ? 1 : 0;
                               },
                               [](int i) { g_m.ini.SetStr(L"display", L"menu_aspect", i == 2 ? L"stretch" : i == 1 ? L"16:10" : L"4:3"); },
                               L"The start menu, videos, messages and navigation screens were drawn for a 4:3 monitor. This sets the shape they are shown in."));
    page.rows.push_back(Choice(L"View in hangars", {L"Full width", L"Same shape as the menus"},
                               [] { return _wcsicmp(g_m.ini.GetStr(L"display", L"docked_view", L"full").c_str(), L"box") == 0 ? 1 : 0; },
                               [](int i) { g_m.ini.SetStr(L"display", L"docked_view", i ? L"box" : L"full"); },
                               L"Docked, the game shows its menu over a 3D view of the hangar. Full width: the view fills the picture and the menu sits in the middle in its own shape. Same shape as the menus: the view is kept to the menu's shape too, with bars beside it."));
    page.rows.push_back(IniSlider(L"HUD sharpness", L"display", L"hud_sharpness", 1.0f, 0.0f, 1.0f, 0.1f,
                                  L"How the HUD and text are enlarged to the screen's resolution: 100% keeps hard pixel edges, 0% smooths them."));
    return page;
}

// ---- Graphics ----------------------------------------------------------------------------------
Page GraphicsPage() {
    Page page;
    page.title = L"Graphics";
    page.rows.push_back(Header(L"Renderer"));
    page.rows.push_back(Choice(L"Renderer", {L"Direct3D 11  (Hardwar Reset)", L"Vulkan in the render helper  (new)", L"Direct3D 11 in the render helper  (trial)", L"Windows' own DirectDraw  (fallback)"},
                               [] {
                                   std::wstring r = g_m.ini.GetStr(L"runtime", L"renderer", L"d3d11");
                                   if (_wcsicmp(r.c_str(), L"system") == 0) return 3;
                                   if (_wcsicmp(r.c_str(), L"d3d11-helper") == 0) return 2;
                                   return _wcsicmp(r.c_str(), L"vulkan") == 0 ? 1 : 0;
                               },
                               [](int i) {
                                   g_m.ini.SetStr(L"runtime", L"renderer", i == 3 ? L"system" : i == 2 ? L"d3d11-helper" : i == 1 ? L"vulkan" : L"d3d11");
                                   if (i != 1) g_m.ini.SetStr(L"graphics", L"lighting", L"classic");   // only the Vulkan renderer traces rays
                                   ApplyDisplay();
                               },
                               L"The first three draw the same picture. The render helper is a 64-bit program outside the game; ray traced lighting lives there. If it or Vulkan cannot start, or stops, the first choice takes over. The last is Windows' own DirectDraw, which ignores the options here."));
    page.rows.push_back(Choice(L"Lighting", {L"Classic  (the game's own)", L"Ray traced  (new)"},
                               [] { return _wcsicmp(g_m.ini.GetStr(L"graphics", L"lighting", L"classic").c_str(), L"raytraced") == 0 ? 1 : 0; },
                               [](int i) {
                                   g_m.ini.SetStr(L"graphics", L"lighting", i == 1 ? L"raytraced" : L"classic");
                                   if (i == 1) g_m.ini.SetStr(L"runtime", L"renderer", L"vulkan");
                                   ApplyDisplay();
                               },
                               L"Ray traced lights the world anew: a sun that crosses the sky with the game's clock, light from the sky, lamps and signs that light what is around them, and real shadows. It switches the renderer to Vulkan and needs a graphics card that can trace rays; on any other the lighting stays the game's own."));
    {
        // whether this computer can do it, as the render helper finds it
        const GraphicsAnswered& g = GraphicsAnswer();
        std::wstring why = g.why;
        if (!why.empty()) why[0] = (wchar_t)towupper(why[0]);
        if (g.state == 3) {
            page.rows.push_back(Info(L"Ray tracing", L"the render helper is missing", 2,
                                     L"HardwarResetRender.exe is neither beside this program nor in the game folder. Without it the Vulkan renderer and ray traced lighting cannot be used, and the game is drawn with Direct3D 11."));
        } else if (g.state != 2) {
            page.rows.push_back(Info(L"Ray tracing", L"could not be checked", 0,
                                     L"The render helper did not say whether this computer can trace rays. Where it cannot, the lighting, clouds and haze stay the game's own."));
        } else if (!g.vulkan) {
            const std::wstring help = why + L". With the Vulkan renderer chosen the game is drawn with Direct3D 11 instead, and the lighting, clouds and haze stay the game's own.";
            page.rows.push_back(Info(L"Ray tracing", L"not on this computer", 2, help.c_str()));
        } else if (!g.rays) {
            const std::wstring help = g.card + L": " + g.why + L". The Vulkan renderer works here, but ray traced lighting, volumetric clouds and lit haze need a graphics card that can trace rays: they stay the game's own.";
            page.rows.push_back(Info(L"Ray tracing", L"not with this graphics card", 2, help.c_str()));
        } else {
            const std::wstring help = g.card + L" can trace rays: ray traced lighting, volumetric clouds and lit haze can be used on this computer.";
            page.rows.push_back(Info(L"Ray tracing", L"ready  (" + g.card + L")", 1, help.c_str()));
        }
    }
    page.rows.push_back(Choice(L"Lighting quality", {L"Low", L"Medium", L"High", L"Ultra"},
                               [] {
                                   const std::wstring q = g_m.ini.GetStr(L"graphics", L"lighting_quality", L"high");
                                   return !_wcsicmp(q.c_str(), L"low") ? 0 : !_wcsicmp(q.c_str(), L"medium") ? 1 : !_wcsicmp(q.c_str(), L"ultra") ? 3 : 2;
                               },
                               [](int i) {
                                   static const wchar_t* const kLevels[4] = {L"low", L"medium", L"high", L"ultra"};
                                   g_m.ini.SetStr(L"graphics", L"lighting_quality", kLevels[std::clamp(i, 0, 3)]);
                               },
                               L"For ray traced lighting. Low: direct light and its shadows. Medium adds light bounced off other surfaces, and reflections, traced at half resolution; High traces them at full resolution; Ultra uses more rays for everything."));
    page.rows.push_back(Choice(L"Clouds", {L"Off", L"The game's own  (flat layers)", L"Volumetric  (new)"},
                               [] {
                                   // (settings from before this choice say nothing: then the game's own option, and volumetric where it is on)
                                   const std::wstring c = g_m.ini.GetStr(L"graphics", L"clouds", L"");
                                   if (c.empty()) return gamereg::GetIntOr(L"Clouds", 0) ? 2 : 0;
                                   return !_wcsicmp(c.c_str(), L"off") ? 0 : !_wcsicmp(c.c_str(), L"volumetric") ? 2 : 1;
                               },
                               [](int i) {
                                   static const wchar_t* const kClouds[3] = {L"off", L"game", L"volumetric"};
                                   g_m.ini.SetStr(L"graphics", L"clouds", kClouds[std::clamp(i, 0, 2)]);
                                   gamereg::SetInt(L"Clouds", i == 0 ? 0 : 1);   // the game's own option, kept in step
                               },
                               L"Volumetric turns the game's flat cloud layer into clouds with depth: lit by the sun, drifting as the game's layer drifts, with their shadows on the ground. It needs ray traced lighting; without it the game's own layers are drawn."));
    page.rows.push_back(Choice(L"Haze", {L"The game's own", L"Lit  (new)"},
                               [] { return _wcsicmp(g_m.ini.GetStr(L"graphics", L"haze", L"volumetric").c_str(), L"volumetric") == 0 ? 1 : 0; },
                               [](int i) { g_m.ini.SetStr(L"graphics", L"haze", i == 1 ? L"volumetric" : L"game"); },
                               L"Lit: the haze catches light. A glow in the air round lamps, brighter air toward the sun, darker air in the shadow of crater walls and clouds. It needs ray traced lighting; without it the haze is the game's own."));
    page.rows.push_back(IniPick(L"Anti-aliasing", L"graphics", L"msaa", 1, {1, 2, 4, 8}, {L"Off", L"2\u00D7", L"4\u00D7", L"8\u00D7"},
                                L"Smooths the edges of buildings and craft."));
    page.rows.push_back(IniPick(L"Texture filtering", L"graphics", L"anisotropy", 1, {1, 2, 4, 8, 16},
                                {L"Bilinear (original)", L"Anisotropic 2\u00D7", L"Anisotropic 4\u00D7", L"Anisotropic 8\u00D7", L"Anisotropic 16\u00D7"},
                                L"Keeps ground and wall textures sharp when seen at a shallow angle."));
    page.rows.push_back(IniToggle(L"Mipmaps", L"graphics", L"mipmaps", false, L"Reduces shimmer on distant textures. The original game drew without them."));
    page.rows.push_back(IniToggle(L"Draw at full screen resolution", L"graphics", L"native_resolution", true,
                                  L"On: the 3D view is drawn at the resolution of the screen or window. Off: it is drawn at the game resolution and enlarged."));

    // Off as shipped; each acts on the 3D view only (gfx/d3d11_backend.cpp, FinishScene).
    page.rows.push_back(Header(L"Picture enhancements"));
    page.rows.push_back(Choice(L"Supersampling", {L"Off", L"1.5\u00D7", L"2\u00D7"},
                               [] {
                                   double v = g_m.ini.GetFloat(L"graphics", L"supersampling", 1.0);
                                   return v >= 1.75 ? 2 : v >= 1.25 ? 1 : 0;
                               },
                               [](int i) { g_m.ini.SetStr(L"graphics", L"supersampling", i == 2 ? L"2" : i == 1 ? L"1.5" : L"1"); },
                               L"Draws the 3D view larger than it is shown and scales it down, which steadies fine detail, distant textures and thin lines. Costly at high resolutions: 2\u00D7 is four times the pixels."));
    page.rows.push_back(IniToggle(L"Smooth texture enlargement", L"graphics", L"smooth_textures", false,
                                  L"Textures seen close up are enlarged along smooth curves, so their pixels blur into each other with fewer blocky and diamond shapes."));
    page.rows.push_back(IniToggle(L"Debanding", L"graphics", L"deband", false,
                                  L"Takes the visible steps out of gradual colour changes, such as the sky and the haze."));
    page.rows.push_back(IniSlider(L"Sharpening", L"graphics", L"sharpen", 0.0f, 0.0f, 1.0f, 0.05f,
                                  L"Brings out fine detail in the 3D view without putting halos around edges that are already hard.", OffOrPercent));
    page.rows.push_back(IniSlider(L"Glow", L"graphics", L"glow", 0.0f, 0.0f, 1.0f, 0.05f,
                                  L"A soft glow around lights, engine flames, weapon fire and other bright things.", OffOrPercent));
    page.rows.push_back(IniSlider(L"Ambient occlusion", L"graphics", L"ambient_occlusion", 0.0f, 0.0f, 1.0f, 0.05f,
                                  L"Soft shading where surfaces meet and in crevices, which gives buildings and craft more depth.", OffOrPercent));
    page.rows.push_back(IniSlider(L"Brightness", L"graphics", L"brightness", 1.0f, 0.5f, 2.0f, 0.05f,
                                  L"Lifts or lowers the darker parts of the 3D view; black and white stay where they are. 100% is as the game draws it."));
    page.rows.push_back(IniSlider(L"Contrast", L"graphics", L"contrast", 1.0f, 0.5f, 1.5f, 0.05f, L"The difference between the dark and bright parts of the 3D view. 100% is as the game draws it."));
    page.rows.push_back(IniSlider(L"Colour", L"graphics", L"saturation", 1.0f, 0.0f, 2.0f, 0.05f, L"How strong the colours of the 3D view are: 0% is grey, 100% is as the game draws it."));

    page.rows.push_back(Header(L"Game detail"));
    page.rows.push_back(RegPick(L"Fog depth", L"Foglevel", 1, {L"Far", L"Near"}, L"How far you can see before the crater's haze closes in."));
    page.rows.push_back(RegToggle(L"Lens flare", L"LensFlare", 1, L"Flare around bright lights."));
    page.rows.push_back(RegToggle(L"Embossed texture detail", L"Emboss", 0, L"The game's extra surface detail on textures."));
    page.rows.push_back(RegToggle(L"New explosions", L"NewExplosions", 0, L"The later style of explosion effects instead of the original ones."));
    page.rows.push_back(RegToggle(L"Building smoke", L"BuildingSmoke", 0, L"Smoke from chimneys and damaged buildings."));
    page.rows.push_back(RegToggle(L"32-bit textures", L"32Bit", 0, L"Textures in full colour instead of 16-bit."));
    page.rows.push_back(RegToggle(L"Skip all videos", L"SkipAllVideo", 0, L"Skips the logos, the introduction and the story videos."));
    return page;
}

// ---- Audio -------------------------------------------------------------------------------------
Page AudioPage() {
    Page page;
    page.title = L"Audio";
    page.rows.push_back(Header(L"Sound"));
    page.rows.push_back(RegToggle(L"Sound effects", L"SoundEnabled", 1, L"All of the game's sound effects."));
    page.rows.push_back(RegPick(L"Sound quality", L"SampleRate", 1, {L"11 kHz", L"22 kHz"}, L"The sample rate of sound effects."));
    page.rows.push_back(RegToggle(L"Stereo", L"Stereo", 1, L"Stereo sound."));
    page.rows.push_back(RegToggle(L"3D audio", L"Sound3DAudio", 1, L"Positions sounds around you."));
    page.rows.push_back(RegToggle(L"Hangar sounds", L"HangarSounds", 1, L"Background sounds inside hangars."));
    page.rows.push_back(RegToggle(L"Computer voice", L"SoundCompVoice", 1, L"The moth's spoken warnings and announcements."));
    page.rows.push_back(Header(L"Music"));
    page.rows.push_back(RegToggle(L"Music", L"Music", 1, L"The soundtrack."));
    page.rows.push_back(RegPick(L"Music quality", L"MusicRate", 1, {L"22 kHz", L"44 kHz"}, L"The sample rate of the music."));
    return page;
}

// ---- Controller --------------------------------------------------------------------------------
const Preset& CurrentPreset() { return PresetByName(g_m.ini.GetStr(L"controller", L"preset", L"modern").c_str()); }

void ClearSection(const wchar_t* section) { WritePrivateProfileStringW(section, nullptr, nullptr, g_m.ini.Path().c_str()); }
void ClearKey(const wchar_t* section, const wchar_t* key) { WritePrivateProfileStringW(section, key, nullptr, g_m.ini.Path().c_str()); }

// What a binding is called beside the controller picture ("" = nothing).
std::wstring BindingText(const std::wstring& value, bool stickyThrottle) {
    const wchar_t* v = value.c_str();
    if (value.empty() || _wcsicmp(v, L"none") == 0) return L"";
    if (_wcsicmp(v, L"shift") == 0) return L"Second layer (hold)";
    if (_wcsicmp(v, L"cycle view") == 0) return L"Cycle camera views";
    if (!stickyThrottle) {   // thrust by position: these set the thrust instead of adding to it
        if (_wcsicmp(v, L"Accelerate") == 0) return L"Forward thrust";
        if (_wcsicmp(v, L"Brake") == 0) return L"Reverse thrust";
        if (_wcsicmp(v, L"Ahead Max") == 0) return L"Full ahead (while held)";
        if (_wcsicmp(v, L"Reverse Max") == 0) return L"Full reverse (while held)";
    }
    for (const ActionDef& a : kActions)
        if (_wcsicmp(a.name, v) == 0) return a.label;
    if (_wcsnicmp(v, L"key ", 4) == 0) return L"Key " + value.substr(4);
    return L"";
}

Page ControllerPage() {
    Page page;
    page.title = L"Controller";
    const Preset& preset = CurrentPreset();
    {
        // the picture: a test of the connected controller, labelled with what everything does in flight
        Row r;
        r.kind = Row::PadView;
        r.label = L"Test";
        bool sticky = g_m.ini.GetBool(L"controller", L"sticky_throttle", true);
        r.padSteerLeft = _wcsicmp(g_m.ini.GetStr(L"controller", L"steer_stick", preset.steerLeft ? L"left" : L"right").c_str(), L"left") == 0;
        r.padBase.resize(IN_COUNT);
        r.padShift.resize(IN_COUNT);
        for (int i = 0; i < IN_COUNT; ++i) {
            std::wstring base = g_m.ini.GetStr(L"controller.flight", kInputNames[i], preset.base[i]);
            if (r.padShiftInput < 0 && _wcsicmp(base.c_str(), L"shift") == 0) r.padShiftInput = i;
            r.padBase[i] = BindingText(base, sticky);
            r.padShift[i] = BindingText(g_m.ini.GetStr(L"controller.shift", kInputNames[i], preset.shift[i]), sticky);
        }
        if (r.padShiftInput >= 0) {
            r.padShift[r.padShiftInput].clear();
            r.padShiftTap = BindingText(g_m.ini.GetStr(L"controller.flight", (std::wstring(kInputNames[r.padShiftInput]) + L"_tap").c_str(),
                                                       r.padShiftInput == IN_BACK ? preset.backTap : L""), sticky);
        }
        page.rows.push_back(r);
    }
    page.rows.push_back(Header(L"Xbox controller"));
    page.rows.push_back(IniToggle(L"Controller support", L"controller", L"enabled", true,
                                  L"Off, the runtime ignores controllers completely and the game sees them as it always did."));
    page.rows.push_back(Choice(L"Layout", {kModern.label, kClassic.label}, [] { return &CurrentPreset() == &kClassic ? 1 : 0; },
                               [](int i) {
                                   g_m.ini.SetStr(L"controller", L"preset", i ? kClassic.name : kModern.name);
                                   ClearKey(L"controller", L"steer_stick");
                                   ClearKey(L"controller", L"invert_y");
                                   ClearSection(L"controller.flight");
                                   ClearSection(L"controller.shift");
                               },
                               L"Modern twin-stick: right stick aims, left stick moves. Classic flight stick: left stick flies, right stick jinks, thrust on the bumpers. Choosing a layout resets the buttons to it."));
    page.rows.push_back(Choice(L"Steering stick", {L"Right stick", L"Left stick"},
                               [&preset] { return _wcsicmp(g_m.ini.GetStr(L"controller", L"steer_stick", preset.steerLeft ? L"left" : L"right").c_str(), L"left") == 0 ? 1 : 0; },
                               [](int i) { g_m.ini.SetStr(L"controller", L"steer_stick", i ? L"left" : L"right"); },
                               L"The stick that points the nose. The other stick's directions are buttons like any other (see the Buttons page)."));
    page.rows.push_back(Toggle(L"Push forward to dive", [&preset] { return g_m.ini.GetBool(L"controller", L"invert_y", preset.invertY) ? 1 : 0; },
                               [](int v) { g_m.ini.SetInt(L"controller", L"invert_y", v); },
                               L"On: the stick works like a flight stick (forward is nose down). Off: pushing the stick up raises the nose."));
    page.rows.push_back(IniToggle(L"Sticky throttle", L"controller", L"sticky_throttle", true,
                                  L"On: thrust stays where you set it, and the thrust controls add to it or take from it, as the keys do. Off: thrust follows the stick. Fully forward is full ahead, half way is half, letting go is none, and pulling back is reverse the same way. "
                                  L"Off, \"Ahead, maximum\" and \"Reverse, maximum\" work only while held, and \"Stop\" has nothing to do."));
    page.rows.push_back(Header(L"Feel"));
    page.rows.push_back(IniSlider(L"Steering sensitivity", L"controller", L"sensitivity", 1.0f, 0.5f, 2.0f, 0.05f, L"How far the game's stick moves for a given push of yours."));
    page.rows.push_back(IniSlider(L"Steering curve", L"controller", L"curve", 1.6f, 1.0f, 3.0f, 0.1f,
                                  L"1.0 is a straight response. Higher gives finer control near the centre and the same full deflection at the edge.",
                                  [](float v) {
                                      wchar_t buf[16];
                                      swprintf(buf, 16, L"%.1f", v);
                                      return std::wstring(buf);
                                  }));
    page.rows.push_back(IniSlider(L"Steering dead zone", L"controller", L"deadzone_steer", 0.12f, 0.0f, 0.4f, 0.01f, L"Stick movement near the centre that is ignored. Raise it if the craft drifts with the stick released."));
    page.rows.push_back(IniSlider(L"Movement dead zone", L"controller", L"deadzone_move", 0.20f, 0.05f, 0.5f, 0.01f, L"The same for the stick that strafes and sets thrust, and for the pointer stick in menus."));
    page.rows.push_back(IniSlider(L"Pointer speed", L"controller", L"pointer_speed", 1.0f, 0.3f, 3.0f, 0.1f, L"How fast the right stick moves the pointer in menus, the hangar, messages and navigation."));
    page.rows.push_back(IniToggle(L"Rumble when firing", L"controller", L"rumble", true, L"A short pulse each time you pull the trigger."));
    return page;
}

// A binding row's choices: nothing, the two special ones, then the game's actions.
std::vector<std::wstring> BindingNames(bool shiftLayer, const std::wstring& current) {
    std::vector<std::wstring> names = {shiftLayer ? L"No change" : L"Nothing", L"Second layer (hold)", L"Cycle camera views"};
    for (const ActionDef& a : kActions) names.push_back(a.label);
    if (_wcsnicmp(current.c_str(), L"key ", 4) == 0) names.push_back(L"Key " + current.substr(4) + L" (set by hand)");
    return names;
}
int BindingIndex(const std::wstring& value) {
    if (value.empty() || _wcsicmp(value.c_str(), L"none") == 0) return 0;
    if (_wcsicmp(value.c_str(), L"shift") == 0) return 1;
    if (_wcsicmp(value.c_str(), L"cycle view") == 0) return 2;
    for (int i = 0; i < kActionCount; ++i)
        if (_wcsicmp(kActions[i].name, value.c_str()) == 0) return 3 + i;
    if (_wcsnicmp(value.c_str(), L"key ", 4) == 0) return 3 + kActionCount;
    return 0;
}
std::wstring BindingValue(int index, const std::wstring& current) {
    if (index <= 0) return L"none";
    if (index == 1) return L"shift";
    if (index == 2) return L"cycle view";
    if (index - 3 < kActionCount) return kActions[index - 3].name;
    return current;
}

Row BindingRow(const std::wstring& label, const wchar_t* section, const std::wstring& key, const wchar_t* presetValue, bool shiftLayer, const wchar_t* help) {
    std::wstring current = g_m.ini.GetStr(section, key.c_str(), presetValue);
    std::wstring sec = section;
    Row r;
    r.kind = Row::Choice;
    r.label = label;
    r.options = BindingNames(shiftLayer, current);
    r.get = [current] { return BindingIndex(current); };
    r.set = [sec, key, current](int i) { g_m.ini.SetStr(sec.c_str(), key.c_str(), BindingValue(i, current)); };
    r.help = help;
    return r;
}

Page ButtonsPage() {
    Page page;
    page.title = L"Buttons";
    const Preset& preset = CurrentPreset();
    bool steerLeft = _wcsicmp(g_m.ini.GetStr(L"controller", L"steer_stick", preset.steerLeft ? L"left" : L"right").c_str(), L"left") == 0;

    page.rows.push_back(Header(L"In flight"));
    int shiftInput = -1;
    for (int i = 0; i < IN_COUNT; ++i) {
        if (IsSteerDirection(i, steerLeft)) continue;   // that stick steers
        page.rows.push_back(BindingRow(kInputLabels[i], L"controller.flight", kInputNames[i], preset.base[i], false,
                                       L"What this does while flying. Actions follow the game's own key settings, so they keep working if you rebind keys in the original manager."));
        if (shiftInput < 0 && _wcsicmp(g_m.ini.GetStr(L"controller.flight", kInputNames[i], preset.base[i]).c_str(), L"shift") == 0) shiftInput = i;
    }
    if (shiftInput >= 0) {
        page.rows.push_back(Header(L"Second layer"));
        page.rows.push_back(BindingRow(std::wstring(kInputLabels[shiftInput]) + L", short press", L"controller.flight", std::wstring(kInputNames[shiftInput]) + L"_tap",
                                       shiftInput == IN_BACK ? preset.backTap : L"", false,
                                       L"What a quick press of the second-layer button does when nothing else is pressed with it."));
        for (int i = 0; i < IN_COUNT; ++i) {
            if (i == shiftInput) continue;
            page.rows.push_back(BindingRow(std::wstring(kInputLabels[shiftInput]) + L" + " + kInputLabels[i], L"controller.shift", kInputNames[i], preset.shift[i], true,
                                           L"What this does while the second-layer button is held. \"No change\" keeps its normal action. Giving the steering stick's directions an action here turns steering into that action while the button is held."));
        }
    }
    page.rows.push_back(Header(L"Reset"));
    page.rows.push_back(Button(L"Put all buttons back to the layout's own", [] {
        ClearSection(L"controller.flight");
        ClearSection(L"controller.shift");
        Notify(L"Buttons reset.");
    }, L"Removes every change made on this page."));

    page.rows.push_back(Header(L"In the game's menus"));
    page.rows.push_back(Info(L"D-pad, left stick", L"move the highlight"));
    page.rows.push_back(Info(L"A", L"choose the highlighted entry"));
    page.rows.push_back(Info(L"B", L"the menu's Exit or Cancel; otherwise the pause menu"));
    page.rows.push_back(Info(L"Left / right, LB / RB", L"previous / next item where a screen has arrows"));
    page.rows.push_back(Info(L"Menu button", L"pause menu (Esc)"));
    page.rows.push_back(Info(L"Right stick", L"moves the pointer; A then clicks, X right-clicks"));
    page.rows.push_back(Info(L"Y", L"Enter"));
    return page;
}

}  // namespace

void BuildPages(std::vector<Page>& pages) {
    pages.clear();
    pages.push_back(PlayPage());
    pages.push_back(DisplayPage());
    pages.push_back(GraphicsPage());
    pages.push_back(AudioPage());
    pages.push_back(ControllerPage());
    pages.push_back(ButtonsPage());
}

}  // namespace hw::launcher
