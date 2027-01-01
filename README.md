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
- optional picture enhancements (supersampling, glow, ambient occlusion and more), and, on a
  graphics card that can trace rays, an optional new lighting of the whole world: a sun with
  real shadows, bounced light, reflections, clouds with depth and haze that catches light;
- a launcher for all of it, usable with mouse, keyboard or the controller.

Unofficial. Nothing that came with the game is modified: Hardwar Reset is four files placed
beside the game, and its patches are applied in memory each time the game starts.

## Install

Download the newest zip from the [releases page](https://github.com/sam-higton/hardwar-reset/releases),
unzip it into the game folder (for Steam: `C:\Program Files (x86)\Steam\steamapps\common\Hardwar`)
and start `HardwarReset.exe`. You need your own copy of Hardwar; nothing of the game is included.

| File | What it is |
|---|---|
| `HardwarReset.exe` | the launcher |
| `dinput8.dll` | the runtime: renderer, controller support, patches |
| `HardwarResetRender.exe` | the render helper with the Vulkan renderer (below); the game runs without it |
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
- **Graphics**: renderer (and the render helper, below), lighting (classic or ray traced, below),
  clouds and haze (below), anti-aliasing, texture filtering, the picture enhancements (below),
  and the game's own detail options. The **Ray tracing** row says whether this computer can do
  it, with which graphics card, and if not, why not.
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

### Ray-traced lighting

**Lighting: Ray traced** on the Graphics page (`[graphics] lighting=raytraced`) throws away the
shading the game gives its world and lights it anew. It is new work, and its look is still
being tuned.

- **A sun.** The game has none (its daylight is a lamp over each crater). This one rises at
  about four and sets at about ten in the evening by the game's clock, through haze, so its
  shadows are soft at the edges. Everything casts a shadow, and things behind you or too far
  for the game to draw still do.
- **Light from the sky**, in the colour of the game's haze, which is what keeps Titan orange.
  Less of it reaches under things and into corners.
- **Lamps, signs, lit windows and displays** light what is around them and cast shadows; so do
  the lamps the game itself puts in tunnels, and its lightning.
- **Bounced light.** Light that reaches a surface by way of another: a sunlit wall lights the
  ground in its shadow, in its own colour; a lit sign lights the floor under it.
- **Reflections** on what is smooth or metal: a hangar's steel deck shows its signs and the
  craft standing on it, hulls show the sky and the ground.
- **Indoors** (hangars) there is no sky: a soft light stands in for what a room's lamps leave
  everywhere, darker in corners and under craft.
- **Your cockpit** is lit by what comes in through its windows: bright over the craters, dim in
  a tunnel or an airlock.
- **Exposure** follows how bright the view is, a step at a time, like an eye coming out of a
  tunnel. Night stays dark.
- Surfaces are shaded per pixel by the direction they face, with highlights that go with what
  they are made of. The game's data does not say what that is; a table does, which you can
  change: copy `config/hardwar-reset-materials.ini` beside `HardwarResetRender.exe` and edit it.

- **Clouds with depth** (Clouds: Volumetric, `[graphics] clouds=volumetric`). The game's cloud
  layer is a flat sheet with a picture of clouds on it. In its place, at the same height, is a
  layer of real clouds: lit by the sun on one side and in shade on the other, thinning at their
  edges, drifting the way the game's sheet drifts and as fast, fading into the haze with
  distance. They cast soft shadows that move over the crater floor and walls. At night they
  show faintly. Clouds: "The game's own" keeps the flat sheet, "Off" has none. Until you choose,
  the game's own Clouds option decides (it starts off, as in the original game), and where it
  is on, ray traced lighting makes the clouds volumetric.
- **Haze that catches light** (Haze: Lit, `[graphics] haze=volumetric`). The game's haze stays
  as it is, a colour laid over things by their distance; on top of it the air itself is lit. A
  lamp some way off has a glow round it in the air, brightest at night; so do shots and
  explosions. By day the air is brighter toward the sun and darker where a crater wall or a
  cloud keeps the sun off it.

It switches the renderer to Vulkan in the render helper and needs a graphics card and driver
that can trace rays (Vulkan ray queries): the launcher's **Ray tracing** row says whether yours
can. Where that is missing the game starts with its own lighting, its own flat clouds and its
own haze, and the log says so. The game's glass, smoke,
shots, explosions and the HUD are still drawn by the game, over the new picture. The
nightscope and the small target view keep the game's lighting.

**Lighting quality** (`[graphics] lighting_quality`) says how much of that is traced:

| Level | What is traced | 1280×720 | 3840×2160 view | the same with 2× supersampling |
|---|---|---|---|---|
| Low | direct light (sun, sky, lamps) and its shadows | 0.6 | 3.5 | 11 |
| Medium | also bounced light and reflections, at half the screen's resolution | 0.9 | 6 | 16 |
| High (default) | the same at full resolution | 1.2 | 9 | 20 |
| Ultra | more rays for everything: two through each pixel, smoother shadows | 2 | 16 | 24 |
| of which clouds and lit haze | more samples through the air at the higher levels | under 0.3 | 0.6 to 2 | 0.6 to 2 |

The numbers are what a ray-traced frame takes on the graphics card, in thousandths of a second,
measured on a GeForce RTX 5080 (the 3840×2160 view is the 3D part of a 5120×2160 screen; the
last column also has 8× anti-aliasing and the picture enhancements on). The game draws at most
about 27 frames a second, which leaves 37 for each: every level fits with room to spare, and
the game keeps its frame rate at all of them. The rays a level asks for are for a pixel of the
screen: with supersampling the view has four pixels to each of the screen's, and each sends
its share, so the light costs little more while edges get the full benefit. Bounced light and
reflections are traced at the screen's resolution, not the supersampled one; clouds and lit
haze at half the screen's. Anti-aliasing (MSAA) smooths only what the game still draws itself.
Graphics built into a processor can trace rays too, but too slowly to keep the game's frame
rate: the Radeon tried here needs about 42 for Low and about 118 for High at 1280×720.

Not there yet: glass and smoke lit by the new lights, the light of your own shots and of
explosions on what is around them, and light that has bounced more than once (a small share of
the sky's light stands in for it). Reflections show the world's solid things: not glass, smoke,
shots or clouds. The cloud layer is one layer, where the game has four sheets one above the
other (only the lowest is ever near enough to show through the haze); its clouds do not change
shape as they drift, and rain and lightning know nothing of them. The sun itself is not drawn
in the sky.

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

### The render helper

Hardwar is a 32-bit program, and graphics drivers keep some things for 64-bit programs: ray
tracing above all. `HardwarResetRender.exe` is a 64-bit program that the runtime can hand the
game's picture to: it is told everything the game draws and draws it into the game's own
window. It starts and ends with the game and has no window of its own.

The helper has two renderers:

- **Renderer: Vulkan in the render helper** on the Graphics page, or `[runtime] renderer=vulkan`,
  draws the game with Vulkan. It shows the same picture as the Direct3D 11 renderer, with the
  same display and graphics options, and is checked against it picture by picture. It needs a
  graphics driver with Vulkan 1.3, and where a computer has two graphics cards it takes the
  separate one before the one built into the processor. Ray-traced lighting (above) runs here.
- **Renderer: Direct3D 11 in the render helper (trial)**, or `renderer=d3d11-helper`, runs the
  runtime's own renderer there instead.

If the helper is missing, if it or Vulkan cannot start, or if it ends or stops answering while
the game runs, the renderer inside the runtime takes over and the game carries on; the log says
so. (A helper that stops answering is given twenty seconds first, during which the picture
stands still.) The helper never outlives the game: it ends when the game does, whatever it is
doing.

What happens on which computer:

| Computer | Renderer: Vulkan | Lighting: Ray traced |
|---|---|---|
| Graphics card that can trace rays | Vulkan | ray traced, with the new clouds and haze |
| Vulkan 1.3, but no ray tracing | Vulkan | the game's own lighting, clouds and haze |
| No Vulkan 1.3, or the helper is missing | Direct3D 11 inside the runtime | the game's own |

## If something goes wrong

- Graphics page, **Renderer: Windows' own DirectDraw (fallback)** runs the game as it did
  before Hardwar Reset was installed.
- `hardwar-reset.log` in the game folder says what happened (`[runtime] log=3` for more); the
  render helper writes `hardwar-reset-render.log` beside it.
- Graphics page, **Renderer: Direct3D 11** and **Lighting: Classic** are the picture as it was
  before the Vulkan renderer and ray tracing: the place to go back to if the new ones misbehave.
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
- Ray-traced lighting: see "Not there yet" in its section above. Also: bounced light and
  reflections take a moment to settle on what has just come into view, and trail a little
  behind a craft that moves across the picture; a surface whose texture
  the game has not drawn before shows plain grey for its first frame; the fine grain the game
  lays over crater walls and hangar floors stands still instead of drifting; and the ambient
  occlusion option is left out of ray-traced frames, whose own light already does that.

## Building

Needs the Visual Studio 2022 Build Tools (C++ x86 and x64 tools, CMake, Ninja) and a Windows
10/11 SDK. `build.ps1` finds them and builds twice from the one `CMakeLists.txt`: 32-bit for
what goes into the game and the launcher (`build\`), 64-bit for the render helper
(`build\x64\`). Output goes to `dist\`. `build.ps1 -Test` builds into `local\build` and
`local\dist` instead, for test runs while a launcher from `build\` or `dist\` is open.

The helper's Vulkan renderer needs no Vulkan SDK: the headers are in `third_party\vulkan`, and
the program looks for Windows' own `vulkan-1.dll` when it runs. Its shaders are the same HLSL
files as Direct3D's, compiled to SPIR-V by Microsoft's DirectX Shader Compiler. That has to be
the build from [its releases](https://github.com/microsoft/DirectXShaderCompiler/releases),
since the `dxc.exe` in the Windows SDK cannot write SPIR-V: put the files of `bin\x64` from
`dxc_2026_11_26.zip` (release v1.10.2611, the one releases are built with) into
`local\tools\dxc`, or name another with `-DHWRT_DXC=<dxc.exe>`. Without it the helper is built
without its Vulkan renderer, with a warning, and `renderer=vulkan` then falls back to
Direct3D 11; `build.ps1 -RequireVulkan` stops instead.

    src/common/     settings, logging, PNG writer, the controller layouts, reader of the game's data files
    src/runtime/    dinput8.dll
      boot/         start-up, window handling, crash report
      ddraw/        DirectDraw objects and the frame
      d3d/          Direct3D 6 device, viewports, textures
      gfx/          the Direct3D 11 backend and the shaders of both renderers; what the two
                    share (picture_shared.h); the command stream to the render helper
                    (render_stream.h, remote_backend.cpp) and its recorder
      input/        DirectInput wrapper, controller, scripted input
      patches/      in-memory patches (view proportions, controller as flight stick, menus by controller)
    src/dplaystub/  dplayx.dll
    src/launcher/   HardwarReset.exe
    src/render/     HardwarResetRender.exe (64-bit): carries out the command stream, live or from a recording
      vk/           the Vulkan renderer
    third_party/    Khronos's Vulkan headers
    tools/          run-game.ps1 (scripted test runs), replay.ps1, launcher-test.ps1, image helpers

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

Renderer work is tested without the game at all. `[debug] record=<file>` writes everything the
renderer is told to draw into a file (about 50 KB a frame; `record_frames` limits it), and
`tools/replay.ps1` plays such a recording back through the render helper: no window, no sound,
hundreds of frames a second. Wherever the game's script took a picture, the replay saves the
same frame under the same name, and `-Compare <folder>` compares the two sets picture by
picture, so one recorded flight checks a renderer change, another renderer (`-Backend vulkan`),
other picture options (`-Options glow=0,msaa=8`), or another window (`-Window 1920x1200`, and
`-Resize 1000:2560x1080` to change its size at a frame). A recording replayed with the renderer
and options it was made with gives the pictures the game captured, to within the last bit of a
few hundred pixels; Vulkan and Direct3D 11 agree as closely on the same card.

Settings in the environment are for testing the Vulkan renderer:
`HWRT_VK_DEVICE=<part of a graphics card's name>` has it use that card;
`HWRT_VK_WINDOW_SHOT=<path and start of a file name>` with `HWRT_VK_WINDOW_SHOT_FRAMES=<n,n,...>`
saves what it sends to the window itself at those frames, which a frame capture does not show;
and `HWRT_VK_TIMES=1` has the graphics card's clock read between the steps of every frame, and
what each step took on average written to the log at the end (the numbers in the table of
lighting levels are these).

The fallbacks are tested the same way, since this computer has everything: `HWRT_VK_NONE=1`
stands for a computer without Vulkan, `HWRT_VK_NO_RAYS=1` for a graphics card that cannot
trace rays, `HWRT_TEST_END_AT=<n>` has the helper end without a word as frame n is to be
shown, and `HWRT_TEST_STUCK_AT=<n>` has it stop answering there. `HardwarResetRender.exe
--probe` prints what the launcher's Ray tracing row is made from: whether Vulkan can be used,
the graphics card it would draw with, whether that card can trace rays, and the reason for a no.

The helper also reads the game's own data, for the lighting work to come: the `.res` archives
and the models (`.SHP`) in them, laid out in `src/common/gamedata.h`.
`HardwarResetRender.exe --check-data <game folder>\DATA\Hardwar.res` says how much of an archive
it understands (201 of the 217 models so far; the rest are older versions of the layout). For
looking into the running game, the test script has `dump <address> <bytes> <name>`, which writes
a piece of the game's memory to a file beside the captures, and `poke <address> <value>`, which
changes a value in the running game (the clock, to test at night).

### Scene capture

The game hands the renderer finished triangles: lit, clipped and flattened to the screen. For
the lighting work the renderer needs what they were before that, and `[debug] scene_capture=1`
has the runtime read it out of the running game (`src/runtime/scene`, in-memory hooks on the
game's own 3D routines, which still run as they were) and send it along the render stream
beside the triangles (`src/runtime/gfx/scene_records.h`):

- the camera and its projection, with the clock, daylight, haze colour and distance and the
  heights of the cloud layers;
- every model the game draws, as the game holds it (corners, triangles, surface directions,
  texture coordinates, material), sent once and again when the game changes it;
- where each model stands, every time it is drawn;
- the world's fixed things (terrain, buildings, tunnels, rails: 2,827 in the game's world) around
  the eye, whether the game draws them or not, with their models;
- which of the game's own triangles belong to which model and face, which are its flat shadows
  and which its cloud layers.

The helper keeps this (`src/render/scene_view.cpp`) and checks it against the game on every run,
saying so in its log when the run ends: each captured model, put where its placement says and
projected with the captured camera, against the screen positions the game itself worked out for
the same corners (with `[debug] scene_check=1`, the default while capturing), the same by way of
the world's list, and the depth of the game's vertices against the depth worked out here. A
recording made with capture on can be replayed as a debug picture of the captured scene:
`tools/replay.ps1 -SceneView clay` draws the captured models with the helper's own transform
under one test light in place of the game's triangles, `-SceneView outside` shows the captured
world from above and behind the eye, with the game's view as a yellow frame and what the game
did not draw in blue. `HardwarResetRender.exe --scene-list <file>` writes the world's list as
text. `[debug] scene_radius` (4) is how many cells of the world's grid around the eye are
listed, and `[debug] scene_probe=1` is the research tool the capture was found with: it logs
which of the game's routines transform points and make polygons, and how often.

For the lighting the capture also sends:

- the lights the game sets up for its own shading (`kLight`), with the place in the game's code
  that added each: a lamp over each crater for daylight (not used: the sun and sky stand in for
  it), a lamp under each piece of tunnel roof, lightning;
- where each of the game's textures lies in the sheet the game packs it into (`kSkin`), and
  with each run of triangles the number of the texture its face wears. The game's models give
  texture coordinates over a texture of their own; Direct3D is handed a place in a sheet.

Not captured: what the game draws without a model (light discs and glows, shots, sprites: about
a seventh of its triangles, which stay the game's own).

### Ray-traced lighting, inside

With `lighting=raytraced` the runtime turns the capture on by itself, and the helper
(`src/render/scene_relight.cpp`) draws the captured scene in place of the game's triangles of
it. Per frame: every model the game placed becomes an instance in a ray tracing structure, seen
by the eye and in the way of light; the world's fixed things the game did not place are added
as being in the way of light only; materials that shine become lights (grouped per model, in
the average colour of their texture); the game's own lights are added. One fragment shader
(`src/render/vk/shaders/relight_ps.hlsl`, Vulkan ray queries) then works out every pixel of the
3D view: a ray from the eye by the game's own projection, the surface and its texture there,
and rays toward the sun, into the sky and toward each light near enough. What a point sees of
the sun and the sky is carried from frame to frame (found again by where the point was in the
picture before), so soft shadows settle over a dozen frames instead of showing as grain.

From the quality level "medium" up, that shader also writes what each pixel shows (distance,
direction, colour, roughness, metal), and four more steps follow. `relight_bounce_ps.hlsl`
sends, from each pixel's surface, a ray in a random direction for bounced light and, where the
surface is smooth or metal, one in the direction it mirrors (spread by its roughness); what
such a ray meets is lit there by the sun, the sky and one lamp picked by chance, each with a
shadow ray. `relight_settle_ps.hlsl` averages the answers over up to two dozen frames, again
by where each point was before, and holds back the lone ray that met a small lamp (a spark
otherwise); `relight_smooth_ps.hlsl` smooths them across the picture three times, with wider
steps each time, never across an edge or onto a surface that faces another way; and
`relight_join_ps.hlsl` puts them on the surfaces' colours, in the full picture. A ray's
direction is two numbers picked by chance, and the two come from different places
(`relight_frame.hlsli`): the first from a pattern that spreads its values evenly over
neighbouring pixels, the second from a scrambling of the pixel's number, because two numbers
of the first kind for one pixel always differ by the same amount, and rays drawn from them
would only ever go along one spiral line of directions. Lamps are
lights already, so a bounced ray that meets one does not count it again; in reflections a lamp
shows only on surfaces smooth enough to show its shape, and is a highlight on the others. The
cockpit's extra light follows the brightness the exposure step measured the frame before.

A further step measures the picture's brightness and sets the exposure; the last brings the light
into the range of a screen, lays the game's haze over it and writes it into the 3D view with a
depth, so that what the game draws afterwards (glass, clouds, smoke, shots) falls in front of
and behind it as it should. The game's triangles of captured models are left out, all passes
of them; glass is recognised (by the material's clearness, or by how the game blends it) and
left to the game.

**Clouds and haze.** The game draws its clouds as four flat sheets (its routine at 00406DA0:
seven by seven tiles of one texture each, 976000 units to a tile, centred on the eye), slid
along x and z alike, one tile for every 40 seconds of the game's clock. The capture marks
those triangles, and sends that clock. With volumetric clouds the helper leaves the sheets out
and `relight_air_ps.hlsl` walks each pixel's ray through a layer that starts at the lowest
sheet's height: how much cloud there is at a point comes from a pattern in a small 3D texture,
made when the helper starts (`cloud_pattern.cpp`: billows, grain and a slow change in cover, all
of which repeat at their edges; nothing is loaded from a file), which repeats once a tile and
drifts by the same clock. From each sample that finds cloud a few more go toward the sun, to
see how much cloud the light came through. The clouds' colours are worked out as the screen
shows them, in the measure of the game's haze colour, which is the colour of its sky: so they
sit in that sky whatever the exposure is, and fade into the haze exactly as everything else
does. The sun's light on the ground, and on what a bounced ray meets, is dimmed by the cloud
between that point and the sun (`SunThroughClouds` in `relight_common.hlsli`).

The same step walks the ray a second time for the light the air catches. For the sun it asks,
at a dozen places along the ray, whether the sun reaches that bit of air (past walls and
through cloud), and compares that with air in full sun seen from the side, which is what the
game's haze colour already stands for: so haze in the open and side-on is unchanged, toward the
sun it is brighter, and in shadow darker. For lamps the light along each stretch of the ray is
worked out exactly for each lamp near it (no samples needed), with one ray to see whether the
lamp is hidden; a lamp's glow reaches a few of its own sizes, and a lamp close to the eye has
none (the air near the eye is clear, as the game's haze has it; lit, it would be a coloured fog
over the whole picture): the glow comes with distance. Indoors it is fainter. Clouds and lit haze
are worked out in a picture half the screen's size each way, averaged over eight frames (a bit
of cloud is looked up where it was the frame before: it drifts, and the eye moves under it),
and put over the finished picture by the last step, which also draws the sky where either
shows.

The game's own switch for its clouds is read by that routine's first instruction; with
`[graphics] clouds` set, the runtime replaces that instruction in memory (off: no sheets;
otherwise: sheets, which the helper then shows or replaces), so the setting holds whatever the
game's own option says. A settings file from before the choice existed says nothing, and then
the game's own option stays in charge.

Things found on the way that the code relies on: the game paints crater walls, crater floors
and hangar and tunnel floors in three passes (two layers of fine grain, then the surface's own
texture multiplied into them and doubled), which the shader repeats in one; and depth. The game
hands Direct3D the square root of the distance at each corner, which is right at the corners
and well off inside a large triangle, so in a ray-traced frame everything, the game's later
triangles included, uses 1 - near / distance instead, which is exact across a flat triangle.

To look inside: `[debug] lighting_view` (or `--opt lighting_view=n` on a replay) shows one layer
in place of the picture: 1 the surfaces' own colours, 2 the directions they face, 3 where the
sun reaches, 4 how much of the sky each point sees, 5 the light of lamps alone, 6 all the light
on a world of one grey, 7 the same plain shading as `-SceneView clay`, 8 bounced light alone,
9 reflections alone, 10 and 11 those two as the rays found them (before settling and
smoothing), 12 what the rays see (every surface a perfect mirror), 13 the cloud volume alone,
14 the light the air catches alone (over grey: lighter is light in the air, darker is air in
shadow). Replays take
`--opt lighting=1`, `lighting_quality` (0 to 3), `lighting_rays`, `shadow_rays`, `sky_rays`,
`bounce_rays`, `mirror_rays`, `bounce_divide`, `smooth_passes` and `exposure` (a fixed one in
place of the adapted), `clouds` (0 the game's own, 1 volumetric, 2 off), `haze` (0 or 1),
`cloud_steps`, `haze_steps` and `view_pitch` (tilts the eye up by so many degrees, to look at
the sky in a recording made looking ahead), and `--materials <file>` for a table of materials'
properties. The
helper's log ends with what the lighting did: frames traced, models and lights in an average
frame, which materials were taken for glass, and how many of the game's draws were left out.

Checked on a second maker's card as well (the Radeon graphics built into the processor, which
can trace rays too, slowly): the same picture. Two things learned there are written into the
code: a texture picked from the array by a number that differs from pixel to pixel must not
sit behind an early way out of its function, or that driver reads some other texture; and a
descriptor pool must be sized for every binding, which that driver holds it to and the other
does not.

## Licence

MIT; see `LICENSE`. Hardwar itself belongs to its owners and is not part of this project. The
Vulkan headers in `third_party\vulkan` are the Khronos Group's, under the licences beside them.
The Hardwar name, logo and skull emblem, which the artwork and the icon follow, are theirs
too and are not covered by this licence.
