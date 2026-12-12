# Setting up the game files and the recomp project

Everything here runs on the Linux x86-64 development machine. Paths assume the same layout as RePiGgle2:

```
~/Projects/peggle2-linux/sdk-install   ReXGlue SDK build shared with RePiGgle2
~/Projects/repiggle-linux/RePiGgle     this repository
~/Projects/repiggle-linux/game         extracted base game (not committed)
~/Projects/repiggle-linux/game-tu3     base game plus Title Update 3 (not committed)
```

## Game versions

A recompiled binary only runs the exact executable it was generated from, so there are two builds:

| Build | Game folder | Peggle Nights |
|---|---|---|
| `peggle/base` | `game/`: `default.xex` as shipped | No: this version has no Nights menus |
| `peggle/tu3` | `game-tu3/`: the same files plus Title Update 3 | Yes, if the DLC is installed |

**Peggle Nights needs Title Update 3.** The base executable loads the DLC package but has no menu to reach it. Without the DLC, the TU3 build is plain Peggle with the update. Each build checks its game folder at startup and stops with a message if it finds the wrong version.

Hook addresses and object offsets that differ between versions live in `peggle/src/variant.h`. A cheat or fix that overrides a guest function needs an entry for each version there.

## 1. Dump the game, the update and the DLC

From your own console or account you need these STFS packages:

- the *Peggle* XBLA title package (a `LIVE` or `PIRS` file named by a 40-hex-digit hash, under `Content/0000000000000000/58410889/000D0000/`);
- for Nights: Title Update 3 (content type `000B0000`, media ID `111272B2`);
- for Nights: the *Peggle Nights* DLC package (content type `00000002`).

Avatar award packages (content type `00009000`) aren't needed.

## 2. Extract them

```bash
python3 tools/stfs_extract.py <title package>
python3 tools/stfs_extract.py <title package> ../game
```

The first command only lists the files. `../game` must end up holding `default.xex` and the game's data.

For the TU3 build, make `game-tu3/` from hard links to `game/` (no extra space; symlinks don't work, because the SDK refuses files that resolve outside the game folder), then add the update's two files, `default.xexp` and `nightstu.pak`:

```bash
mkdir ../game-tu3
ln ../game/* ../game-tu3/
python3 tools/stfs_extract.py <title update package> ../game-tu3
```

The SDK applies `default.xexp` to `default.xex` when it loads it, both in codegen and at run time.

The DLC is not code, so it is not recompiled: the game opens it at run time through the XAM content API. Put the DLC package file, unchanged, in a `dlc` folder inside the game folder:

```bash
mkdir ../game-tu3/dlc
cp <DLC package> ../game-tu3/dlc/
```

On the next start, RePiGgle extracts each package there that isn't installed yet into the app's user data folder, `~/.local/share/repiggle` (or `$XDG_DATA_HOME/repiggle`), at `0000000000000000/58410889/00000002/<package file name>/`, and logs `[content] installed to ...`. It uses the SDK's own STFS reader for this. The package can then be removed from `dlc/`. Extracting it there by hand with `tools/stfs_extract.py` works too.

`peggle/src/content.cpp` answers the game's content listing from the installed folders, because the SDK's own listing returns a corrupt record. It also writes the licence header the SDK reads (`.../58410889/Headers/00000002/<package>.header`) if one is missing or grants nothing; without it the game counts the DLC as not bought.

## 3. The recomp projects

Each build directory holds its own `peggle_manifest.toml` and `peggle_functions.toml` (the codegen fixes for that executable). The shared CMake setup is `peggle/peggle.cmake` and the shared code is `peggle/src`. The build runs codegen itself; to run it by hand:

```bash
cd peggle/tu3 && ~/Projects/peggle2-linux/sdk-install/bin/rexglue codegen peggle_manifest.toml
python3 ../../tools/find_cross_gotos.py generated/default
```

`generated/default/` holds code translated from the XEX and is git-ignored. The second command reports any function with gotos into another function, which won't compile.

## 4. Build and run

```bash
cmake -S peggle/tu3 -B ../build-tu3 -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_PREFIX_PATH=$HOME/Projects/peggle2-linux/sdk-install
ninja -C ../build-tu3
./repiggle --game_data_root=$HOME/Projects/repiggle-linux/game-tu3
```

For the base game, configure and build `peggle/base` into `../build-base` the same way. You only need the build for the game folder you have.

`./repiggle` starts the build that matches the game folder: `../build-tu3/peggle` if it has `default.xexp`, otherwise `../build-base/peggle`. It passes every argument through. `REPIGGLE_GAME` sets the game folder when `--game_data_root` isn't given, and `REPIGGLE_TU3` / `REPIGGLE_BASE` point it at builds somewhere else. Running a build directly works too; it checks the game folder itself.

## 5. The F1 menu, cheats, save tools and logs

F1 or the controller's Select button opens the settings menu, the same one RePiGgle2 has. Keyboard: Up/Down to select, Left/Right or Enter to change, Esc to go back or close. Controller: D-pad, A to change, B to go back. Rows and the `<` `>` buttons can also be clicked. While the menu is open the game gets no controller input. Select always goes to the menu, never to the game. F1 can be rebound as `bind_peggle_menu` in the SDK's F4 settings.

The settings, saved in `~/.local/share/repiggle/settings.ini`, are: Target FPS / Hz, VSync, FPS limiter mode, resolution scale, upscaler / filter, telemetry HUD, audio buffer sync, EDRAM mode and FSR sharpness. RePiGgle2's mouse/touch rows (Peggle 2 only) and Graphics API row (Windows only) are left out.

The telemetry HUD in the top-left corner is Visible (the full RePiGgle2 readout: boot stage, guest CPU/GPU, host present and rendered frame rate with p99/max frame time, guest logic speed, per-second rates, render settings, audio), Minimal (five condensed lines) or Hidden.

**Cheats (Beta) >** opens the cheats page. Cheats always start off and are never saved. `[CHEATS]` shows in the top-right corner while any is on, with a line of status under it after a one-shot cheat.

- **Infinite balls** (both builds): the ball count doesn't go down after a shot. Free balls still add to it.
- **Beat level instantly** (base game only so far): lights every orange peg left on the board, as if the ball had hit them all. The game counts the level as cleared at your next shot. It works once a level is under way (after its first shot); before that it says "Enter a level first".
- **Reset All Cheats** turns the on/off cheats off.

Cheats can also be switched on from the command line:

- `--infinite_balls=true` (both builds).

`tools/peggle_save.py` shows or sets Adventure progress in the profile save, for example `python3 tools/peggle_save.py goto 11 5` to make Stage 11 level 5 the next level. Run it with the game closed; it backs up the save first.

Environment variables for debugging, all printing to stderr:

- `REPIGGLE_GAME_LOG=1`: the game's own debug messages (`[game]`), which the shipped build discards;
- `REPIGGLE_LOG_FILES=1`: every file the game opens (`[file]`);
- `REPIGGLE_MENU_SCRIPT="20,toggle,down,right"`: runs the steps in order, for testing without a keyboard or controller. A number waits that many seconds. `toggle`, `up`, `down`, `left`, `right` and `back` are menu actions, each followed by 2 s. `pad:a`, `pad:b`, `pad:x`, `pad:y`, `pad:up`, `pad:down`, `pad:left`, `pad:right`, `pad:start` and `pad:back` press that controller button for the game, each followed by 1 s. For example, `"20,pad:start,4,pad:a"` gets past the title screen;
- `REPIGGLE_LOGIC_DUMP=<folder>`: at each shot, saves the first 4 KiB of the board logic object to `<folder>/shotNN.bin` (`[cheats]`).

DLC calls are always logged (`[content]`).
