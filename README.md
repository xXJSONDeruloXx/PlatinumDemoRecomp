# Platinum Demo Recomp

An unofficial Windows port of **Platinum Demo: Final Fantasy XV** (PlayStation 4, CUSA04568), the free 2016 demo that
can no longer be downloaded. It plays from the first dream to the end of the fight with the Iron Giant.

![The Citadel in ultrawide](docs/images/hero.jpg)

> **No game files are included.** You need your own copy of the demo. This project is not affiliated with or endorsed
> by Square Enix, Sony Interactive Entertainment, NVIDIA or AMD.

## What it adds

- **Any resolution and shape**, ultrawide included, with a render scale from 25 % to 200 %
- **An interface that fits ultrawide**: in the corners of the screen, or centred as on a 16:9 one
- **DLSS and FSR** in place of the game's own antialiasing, or that one if you prefer it
- **Ray tracing**, if you like, each part with levels of its own: shadows of the sun and of lamps that get softer with
  distance, water and wet streets that mirror what is not on the screen, light that bounces off what the sun shines on,
  and corners that darken by what is really there. F9 switches between the game's look and rays while you play
- **Path tracing** for very fast graphics cards: light is followed from the sun, the sky and the lamps, off one thing onto
  the next. With **DLSS Ray Reconstruction** for sharp reflections without noise. [How it all works](docs/ray-tracing.md)
- **Frame rates up to 360 FPS**, with the game at its normal speed
- **Mouse and keyboard**: the mouse turns the camera directly instead of pretending to be a stick, all keys can be
  changed, and names can be typed
- **Controllers**: Xbox, PlayStation and others, plugged in at any time
- **Prompts for what you play with**: the game shows your keys, Xbox buttons or PlayStation buttons, and changes them as
  you switch
- **Settings inside the game** with F1, or View and Menu on a controller. Most changes show at once.
- **Shaders translated before the game starts**, so that things don't stutter when they first appear
- **A field of view** from 80 % to 150 % for the camera behind the player
- **Skipping the logos**, and the opening scenes too if you like
- Anisotropic filtering, borderless fullscreen, VSync

![The interface in the corners of an ultrawide picture](docs/images/hud-ultrawide.jpg)

| Shadows of the game | Ray traced |
|:---:|:---:|
| ![The game's own shadows](docs/images/rays-off.jpg) | ![Ray traced shadows](docs/images/rays-on.jpg) |
| **Reflections of the game** | **Ray traced** |
| ![The water mirrors only what is on the screen](docs/images/reflections-off.jpg) | ![The water mirrors the cliff above the screen as well](docs/images/reflections-on.jpg) |
| **Light of the game** | **Path traced** |
| ![The gate is dark and gray in the shade](docs/images/paths-off.jpg) | ![Sunlight from the square brightens the gate](docs/images/paths-on.jpg) |

![The fight with the Iron Giant](docs/images/boss.webp)

![Stepping on a plate that turns dusk into night](docs/images/time.webp)

| | |
|:---:|:---:|
| ![The settings](docs/images/menu.jpg) | ![The toy truck](docs/images/truck.webp) |
| ![The city at night](docs/images/city-night.jpg) | ![The city at noon](docs/images/city-noon.jpg) |
| ![Playing as a creature](docs/images/creature.jpg) | ![The Iron Giant](docs/images/iron-giant.jpg) |

![Fireworks on the dining table](docs/images/fireworks.webp)

![A cutscene in ultrawide](docs/images/cutscene.webp)

## How to play

1. Download the newest version from [Releases](https://github.com/xXJSONDeruloXx/PlatinumDemoRecomp/releases) and
   extract it into a folder of its own.
2. Have your own copy of the demo as a folder that holds `eboot.bin` and `sce_sys`. A `.pkg` has to be extracted and
   decrypted first. This project can't do that.
3. Start `PlatinumDemoRecomp.exe` and choose that folder. It is asked for only once.

The first start takes a little longer, because all graphics are prepared then. The same happens after an update of the
port or of the graphics driver.

You need 64-bit Windows 10 or 11, a processor with AVX2, 16 GB of memory, and a graphics card with Vulkan 1.3 and an
up-to-date driver. Large scenes, like the city, take a fast processor.

**DLSS** and its Ray Reconstruction need a GeForce RTX card and a file each from NVIDIA, whose license doesn't allow this
project to include them. The settings offer to download them from NVIDIA. Until then FSR is used.

### Controls

| | Keyboard and mouse | Xbox | PlayStation |
|---|---|---|---|
| Move, steer | W A S D | Left stick | Left stick |
| Look around | Mouse | Right stick | Right stick |
| Jump, confirm | Space, Enter | A | Cross |
| Attack, back | Left button, Backspace | B | Circle |
| Dodge, defend | Right button | X | Square |
| Warp | F | Y | Triangle |
| Lock on | Middle button | Press right stick | R3 |
| Sprint | Shift | Press left stick | L3 |
| Choose a weapon | 1 2 3 4, arrows | D-pad | D-pad |
| Armiger | Q and R together | LB and RB | L1 and R1 |
| Accelerate, brake | W, S | RT, LT | R2, L2 |
| Pause | Esc | Menu | Options |
| Touchpad button | Tab | View | Touchpad |
| Settings of the port | F1 | View and Menu | Share and Options |
| Ray tracing on or off | F9 | | |

## How it works

The PlayStation 4 has an x86-64 processor, so the demo's own code runs directly on yours. It isn't interpreted or
recompiled. What it calls on the console is provided anew: the system libraries, and a translator from the console's
graphics commands and shaders to Vulkan.

**That runtime is [shadPS4](https://github.com/shadps4-emu/shadPS4).** This project is a version of it that is made for
one game, and wouldn't exist without the work of its authors. On top of it come:

- changes to the game's code while it loads: resolution, aspect ratio, interface, frame rate, camera, vehicles, and
  fixes for faults of the demo itself: a black screen when a logo was skipped, and plants that were missing or in the
  wrong place for a single frame, the more often the higher the frame rate
- a fix for the glow of bright skies and lights. The widest part of it was rounded away, or became colored rings in 4K
- DLSS and FSR, fed with the game's own motion and depth. The game shifts its picture by parts of a pixel for its own
  antialiasing, in a pattern of 8 frames. The port makes that up to 128, as large scales need it
- fixes to the runtime for wrong pictures, flicker and crashes that this game showed
- the settings menu, button prompts, mouse input and key bindings
- ray tracing and path tracing, against the triangles that the game draws into its shadow maps and its picture
- a translation of the shaders ahead of time. The port brings a list of the graphics states that whole playthroughs went
  through, finds the shaders for them in your copy of the game, and keeps the result. What the list lacks is translated
  when it is first used

The changes are in [`runtime/src/port`](runtime/src/port) and in the history of `runtime`. Replacing more of the engine
with native code is the next goal.

## Known faults

- The city and the Citadel run at about 50 to 75 FPS on a Ryzen 7 7800X3D, and fall to 30 in a few scenes, because the
  processor holds them back. Other places are much faster.
- With "Game's own" antialiasing, edges look rougher than with DLSS or FSR, as they did on the console.
- Rays guess the color of what hasn't been on the screen yet.
- The store at the end of the demo is reported as closed. There is nothing left to order there.

Found another one? [Open an issue](https://github.com/xXJSONDeruloXx/PlatinumDemoRecomp/issues) with your graphics card
and the newest file from the `user/log` folder next to the program.

## Build it

You need Visual Studio 2022 with the C++ tools, LLVM, CMake, Git and Python. Then:

```bat
git clone --recursive https://github.com/xXJSONDeruloXx/PlatinumDemoRecomp
cd PlatinumDemoRecomp
python tools/fetch_upscalers.py
build.bat
```

The third step downloads AMD's FSR library and NVIDIA's DLSS SDK, which has
[a license of its own](https://github.com/NVIDIA/DLSS/blob/v310.9.16/LICENSE.txt). Skip it to build without them.

`tools/harness` is how the port is tested: `playthrough.py` starts the game, plays it from beginning to end by itself and
takes pictures on the way. `agent.py` is for scripts and coding agents: it starts the game, brings it to a chapter, walks,
takes pictures, changes settings and measures the frame rate, one command for each. All of this runs with `--headless`:
no window, no sound, and no real controllers, so the computer stays free for other work. Add `--window` to watch.
`profile_cpu.py` shows where the processor spends its time. `tools/re` has what was used to study the game's code and files.

`runtime/src/port/pipelines.bin` lists the graphics states for the translation ahead of time. To renew it, set
`PLATINUM_RECORD_PIPELINES` to the path of a new file, play, and run `python tools/pack_pipelines.py FILE`. It adds what
the list doesn't have yet. No code of the game gets into it.

`build.bat release` makes the optimised build that the releases have, in `build-release`. It takes much longer and runs
about a quarter faster where the processor is the limit, because the compiler knows from
`runtime/src/port/hot_code.profdata` which code matters. To renew that file, build with `build.bat record`, play with
`LLVM_PROFILE_FILE` set to the path of a new file, and run
`llvm-profdata merge -sparse -o runtime/src/port/hot_code.profdata FILE`.

## Credits and licenses

- [shadPS4](https://github.com/shadps4-emu/shadPS4) by its contributors, the runtime. GPL-2.0-or-later
- [AMD FidelityFX Super Resolution](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK), MIT
- NVIDIA DLSS. © NVIDIA Corporation. Not included, see above
- Final Fantasy XV and Platinum Demo are works and trademarks of Square Enix

The port is licensed under GPL-2.0-or-later, like shadPS4. See [LICENSE](LICENSE).
