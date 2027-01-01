# Hardwar Reset

A launcher and runtime for Hardwar (the UIM.06 build sold on Steam and Zoom Platform) that makes
it run properly on current Windows:

- its own Direct3D 11 renderer in place of Windows' DirectDraw emulation: borderless or windowed,
  no display mode switches, drawn at the full resolution of the screen;
- any picture shape, including 16:9, 21:9 and 32:9, with the view's proportions corrected
  (wider screens show more to the sides, in flight and docked) and menu screens kept in their
  original 4:3 shape;
- Xbox controller support: analog steering, every button remappable, and the game's own menus
  worked with the D-pad and A;
- a launcher for all of it, usable with mouse, keyboard or the controller.

Unofficial. Nothing that came with the game is modified: Hardwar Reset is three files placed
beside the game, and its patches are applied in memory each time the game starts.

## Install

Download the newest zip from the [releases page](https://github.com/sam-higton/hardwar-reset/releases),
unzip it into the game folder (for Steam: `C:\Program Files (x86)\Steam\steamapps\common\Hardwar`)
and start `HardwarReset.exe`. You need your own copy of Hardwar; nothing of the game is included.

| File | What it is |
|---|---|
| `HardwarReset.exe` | the launcher |
| `dinput8.dll` | the runtime: renderer, controller support, patches |
| `dplayx.dll` | lets the game start when Windows' DirectPlay feature is not installed; passes through to it when it is |
| `hardwar-reset.ini` | settings (made when first needed; not in the zip, so a newer version unzipped over an older one keeps them) |

The zip can also be unzipped anywhere else: start `HardwarReset.exe` there, choose the game
folder on the Play page, and it offers to put the two DLLs into it.

To remove it again, delete those files and `hardwar-reset.log` from the game folder.

To make Steam's **Play** button open the launcher, set this as the game's launch option
(Library, right-click Hardwar, Properties, General, Launch Options):

    "C:\Program Files (x86)\Steam\steamapps\common\Hardwar\HardwarReset.exe" %command%

Or start `HardwarReset.exe` directly.

### Artwork for the Steam library

The `art` folder has pictures in the sizes Steam's library uses, for dressing up the game's
entry (or a "non-Steam game" entry for `HardwarReset.exe`):

| File | Size | Where Steam uses it |
|---|---|---|
| `art/cover-600x900.png` | 600 x 900 | the tall tile in the library's grids |
| `art/header-920x430.png` | 920 x 430 | the wide tile, as in Recent Games |
| `art/background-1920x620.png` | 1920 x 620 | the banner at the top of the game's page |
| `art/logo.png` | 1280 x 338, transparent | the name laid over that banner |
| `art/icon-256.png` | 256 x 256, transparent | the program's icon as a picture, for a shortcut's icon |

In Steam, right-click the picture you want to replace and choose Manage, Set custom artwork;
on the game's page, right-click the banner for Set custom background and Set custom logo.

The pictures are drawn by `tools/make-art.ps1` from shapes and numbers alone; it reads no
picture file and no font, and running it again gives the same files. It also writes
`src/launcher/app.ico`, the icon `HardwarReset.exe` is built with. The scene is this
project's own. The HARDWAR lettering and the icon's skull emblem are the game's, redrawn as
outlines from the picture in its manager program; they belong to the game's owners.

### From source

    powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1 -Install

builds everything and copies the files into the game folder (the Steam path above by default;
`-GameDir <path>` for another). `build.ps1 -Uninstall` removes them again. Both steps only touch
files that carry the "Hardwar Reset" product name, so a same-named file from anything else is
left alone. Files from when this was called Hardwar Runtime (`HardwarLauncher.exe`,
`hardwar-rt.ini`) are carried over or removed by the install.

### The game somewhere else

The launcher finds the game beside itself, then where the game's own settings say it is, then in
the usual Steam folder. To use another install, choose its folder under **Play, Game folder**
(or start the launcher as `HardwarReset.exe --game "<folder>"`; `--game auto` goes back to
finding it). Choosing a folder also points the game's own folder settings (program, data, videos,
saved worlds: the ones its installer writes) at it. If `dinput8.dll` and `dplayx.dll` are not in
that folder yet, the same page offers to copy them there from beside the launcher. The choice is
kept in the registry under `HKCU\Software\Hardwar Reset`.

## The launcher

- **Play**: continue a saved world (newest first), start a new one, or open the original
  manager (`Hardman.exe`) for multiplayer, skins and keyboard bindings. The launcher steps aside
  while the game runs and comes back when it ends. The game folder and its checks are here too.
- **Display**: screen, borderless or window, picture shape, game resolution, V-sync, field of
  view, the shape of menu screens, the view in hangars, HUD sharpness.
- **Graphics**: renderer, anti-aliasing, texture filtering, the picture enhancements (below),
  and the game's own detail options.
- **Audio**: the game's sound and music options.
- **Controller** and **Buttons**: layout, feel, and what every button does in both layers. The
  picture at the top of the Controller page is a live test of the connected controller and a
  reference: each control is labelled with what it does in flight, and holding the second-layer
  button (View) on the controller switches the labels to that layer.

Keyboard: arrows, Enter, Esc, Tab for the next page, F5 to play. Controller: D-pad or left
stick, A, B, LB/RB for pages, Menu to play.

The Hardwar wordmark at the top left is read from the game's own `Hardman.exe` when the launcher
starts; nothing of the game's artwork is part of this project.

The game's own settings go to the registry key the original manager uses
(`HKCU\Software\Refinery\hardman\Config`); Hardwar Reset's go to `hardwar-reset.ini`.

### Game resolution

The game lays out its HUD and text for the "game resolution" and cannot go wider than 2048. The
3D view is drawn at the full resolution of the screen or window regardless, and the HUD is
enlarged to match. So this setting is really the HUD size: a lower resolution gives a larger HUD.

### Picture enhancements

On the Graphics page, all off until you switch them on. They work on what the game draws, not
on its files, and on the 3D view only: the HUD and the menus are laid over the result untouched.
With all of them off the frame is drawn exactly as it is without them.

- **Supersampling** (1.5× or 2×): the 3D view is drawn larger than it is shown and scaled down.
  Steadies fine detail, distant textures and thin lines such as cables. It multiplies the work
  for the graphics card: 2× is four times the pixels.
- **Smooth texture enlargement**: textures seen close up are enlarged along smooth curves
  (bicubic) instead of straight blends, so they look less blocky.
- **Debanding**: takes the visible steps out of gradual colour changes such as the sky and the
  haze. The view is drawn in finer colour steps, smoothed where it is nearly flat, and finished
  with a grain of noise too fine to see.
- **Sharpening**: brings out detail without putting halos around edges that are already hard.
- **Glow**: a soft glow around lights, shots, flames and explosions. What glows is what is
  clearly brighter than the sky, so by day only the brightest things do and at night every lamp.
  It is laid over like light, so a lamp keeps its shape inside its halo however strong the glow.
- **Ambient occlusion**: soft shading where surfaces meet and in crevices, worked out from the
  depth of the picture. It fades out with distance, into the haze.
- **Brightness**, **Contrast**, **Colour**: 100% is as the game draws it.

The same settings are in `hardwar-reset.ini` under `[graphics]`.

## Controller

Any XInput controller. The default layout is **Modern twin-stick**:

| Control | In flight |
|---|---|
| Right stick | Steer: nose up/down, turn |
| Left stick | Left/right strafe; up/down more forward / reverse thrust |
| RB / LB | Rise / descend |
| RT / LT | Fire selected weapon / target object in sights |
| A / X | Next radar target / next weapon |
| B / Y | Flare / chaff |
| D-pad | Up ahead max, down stop, left nightscope, right starshell |
| Stick clicks | Left: messages. Right: cycle camera views |
| View | Tap: navigation. Hold: second layer |
| Menu | Pause menu (Esc) |
| View + A / B / X / Y | Salvage drone / jettison cargo / previous weapon / HUD function |
| View + LB / RB | Target view / padlock view |
| View + D-pad | Up autopilot, down reverse max, left/right zoom view |
| View + right stick | Look around; click to centre |

**Classic flight stick** puts steering on the left stick (push forward to dive), jink/strafe on
the right stick and thrust on the bumpers.

**Sticky throttle** (Controller page; `[controller] sticky_throttle`). On, the default, thrust
stays where it is set and the thrust controls add to it or take from it, as the keys do. Off,
thrust follows the stick: fully forward is full ahead, half way is half, letting go is none, and
pulling back is reverse in the same way. This uses the game's own analog throttle, so the thrust
is set exactly, not approximated with key presses. Off, anything bound to "more forward/reverse
thrust" works this way (a trigger by how far it is pulled, a button all or nothing), "Ahead,
maximum" and "Reverse, maximum" hold only while pressed, and "Stop" has nothing to do.

In the game's menus (start screens, hangar, terminals, messages, navigation, pause menu):

| Control | In menus |
|---|---|
| D-pad, left stick | Move the highlight between the menu's entries and list rows |
| A | Choose the highlighted entry |
| B | The menu's own Exit or Cancel (Continue on the pause menu); where there is none, the pause menu |
| Left / right, LB / RB | Previous / next item on screens with arrow buttons (browsing stock) |
| Menu | Pause menu |
| Right stick | Moves the pointer, for anything that is not a menu entry; A then clicks, X right-clicks |
| Y | Enter |

The pause menu opens with Continue highlighted. Moving the mouse or the pointer stick gives the
highlight back to the pointer.

Docked in a hangar, the 3D view fills the whole picture and the menu sits in the middle in its
own shape. Display, **View in hangars** (`[display] docked_view=box`) keeps the view to the
menu's shape as well, which is how the game would show it on a 4:3 monitor.

How it works: steering reaches the game as a virtual analog joystick (and so does thrust when
sticky throttle is off); everything else in flight is sent as the key the game has bound to that
action, so the buttons follow any key rebinding.
While the controller is being used the game treats it as its flight stick whatever the original
manager's "flight control" setting says; ten seconds after you let go of it the game is back on
that setting, so the keyboard flies as usual with a controller merely plugged in. In menus the
controller works the game's own menu code: the highlight is the one the mouse gives, and
choosing an entry reports it exactly as a click would.

## If something goes wrong

- Graphics page, **Renderer: Windows' own DirectDraw (fallback)** runs the game as it did
  before Hardwar Reset was installed.
- `hardwar-reset.log` in the game folder says what happened (`[runtime] log=3` for more).
- With a different build of `HardwarW.exe` the runtime switches itself off and the game starts
  unchanged.

## Known limits

- The game runs its world at about 27 frames a second by its own timer; that is not changed.
- The game's force-feedback effects need a component that no longer exists on Windows; rumble
  is a short pulse when firing.
- List screens (messages) always offer fifteen rows to the highlight, as they do to the mouse,
  whether or not every row has something in it.
- Multiplayer needs the Windows feature DirectPlay (Legacy Components) and is otherwise untouched.
- Ambient occlusion shades what is behind a see-through thing (smoke, a shot, a light's flare)
  as if that thing were not there, since the game draws those without depth.

## Building

Needs the Visual Studio 2022 Build Tools (C++ x86 tools, CMake, Ninja) and a Windows 10/11 SDK.
`build.ps1` finds them; output goes to `dist\`. `build.ps1 -Test` builds into `local\build` and
`local\dist` instead, for test runs while a launcher from `build\` or `dist\` is open.

    src/common/     settings, logging, PNG writer, the controller layouts
    src/runtime/    dinput8.dll
      boot/         start-up, window handling, crash report
      ddraw/        DirectDraw objects and the frame
      d3d/          Direct3D 6 device, viewports, textures
      gfx/          the Direct3D 11 backend and its shaders
      input/        DirectInput wrapper, controller, scripted input
      patches/      in-memory patches (view proportions, controller as flight stick, menus by controller)
    src/dplaystub/  dplayx.dll
    src/launcher/   HardwarReset.exe
    tools/          run-game.ps1 (scripted test runs), launcher-test.ps1, image helpers

Every push to `main` is built by GitHub Actions (`.github/workflows/release.yml`) and published
as a release tagged `v<version>-build.<run number>`; the version is the one in `CMakeLists.txt`.

Testing without hands on the game: `tools/run-game.ps1` starts it with a script of timed input
(`[debug] script`, commands in `src/runtime/input/script.cpp`, including a scripted controller
and frame captures); `HardwarReset.exe --shot <file.png> [page]` draws a launcher page into a
picture; `tools/launcher-test.ps1` presses keys and clicks in the launcher's real window, can
start the game from it, and has the launcher save a picture of itself. Test runs stay out of the
way of whoever is using the computer:

- they run on a Windows desktop of their own that is never shown (`-Hidden 0` to watch one), so
  no window appears and they take neither keyboard nor mouse. A launcher test works while the
  real launcher is open;
- they are silent: the game's sound system is not started (`[debug] mute`; `-Mute 0` to hear a
  game run);
- they use a settings file of their own in `local\test`, named to the runtime and the launcher
  through the `HARDWAR_RESET_TEST_INI` environment variable, and with `[testreg] enabled=1` that
  file also stands in for the registry: the game's settings are read from and written to its
  `[testreg]` (numbers) and `[testreg.text]` (folders) sections, by the launcher and, for the
  game, by the runtime, which answers the game's registry reads and swallows its writes. The
  registry is not touched at all;
- a game test starts a copy of the game's program in `local\testgame` with the runtime from
  `dist` (or `-Runtime`), so the installed runtime in the game folder is neither needed nor
  replaced. A game started by a launcher test is the installed one, and keeps its saved worlds
  in `local\saves`.

## Licence

MIT; see `LICENSE`. Hardwar itself belongs to its owners and is not part of this project.
The Hardwar name, logo and skull emblem, which the artwork and the icon follow, are theirs
too and are not covered by this licence.
