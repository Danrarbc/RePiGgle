# RePiGgle plan

Goal: Peggle (XBLA) with the Peggle Nights DLC playable at 60 fps on a 2 GB Raspberry Pi 4 under Batocera.

Approach: the same as RePiGgle2. Recompile the XEX with ReXGlue, get it running on the SDK's Xenos GPU emulation on Linux x86-64, then replace that emulation with a small native Vulkan renderer that fits the Pi's V3DV limits. Peggle 1 and Peggle 2 are different engines, so RePiGgle2's renderer is a template, not a drop-in: every function address and state offset has to be found again.

## Phase 0: repo setup (done)

- Repository skeleton, STFS extractor, setup notes.

## Phase 1: recomp boots on x86-64

- `rexglue init` from `default.xex`; fix codegen problems (manual function boundaries in a `*_functions.toml`, as Peggle 2 needed).
- App code (`main.cpp`, window, settings, input) adapted from RePiGgle2 where it isn't Peggle 2 specific: game locator, mouse and keyboard input, input recording and replay, separate save folder (`~/.local/share/repiggle`).
- Base game playable from start to the end of the Adventure.
- Nights DLC: confirm the game finds the extracted package (content root, `.header` file, license mask), and that the Nights adventure and its extra levels load.

Done when: both adventures, Quick Play, Challenges and Duel run at 60 fps with the SDK GPU path.

**Status: boots and plays.** The base game (title `58410889`, XEX dated 2009-02-17) recompiles with SDK 0.10.0 and plays a level with mouse input on Linux x86-64 (RX 6600 XT). Codegen fixes so far, all in `peggle/peggle_functions.toml`:

- 114 tail-call (`b`) targets analysis didn't find as functions.
- 21 jump thunks (`lis r11` / `addi` / `mtctr` / `bctr`) whose addresses are built in code and passed as function pointers (the first one crashed in an array-constructor helper). Found by scanning a dump of the loaded image for `lis`/`addi` pairs that point at unregistered thunks. The image holds about 137,000 more unregistered thunks; they look unreferenced, so they're only added when something calls one.
- `sub_827BCC18`'s byte jump table has no bounds check; analysis read 46 entries, the real table has 44 (the last two landed inside the next function and broke compilation).

The project also stubs the Xbox Live Vision camera imports (`XUsbcam*`, `peggle/src/usbcam_stubs.cpp`) to report no camera, since the SDK doesn't implement them.

The SDK's `license_mask` defaults to 0, which runs the game as the XBLA trial ("Unlock Full Game" in the menu, and no DLC). The app now sets it to 1 unless it's set to something else, so the full game starts and the menu offers Download Content.

Xbox Live calls are stubbed in `peggle/src/live_stubs.cpp`, since this build can never be online. Beating a level crashed during Extreme Fever: the game reads its leaderboard (`XUserReadStats`), the SDK reports success without filling in the results, and the game followed leftover memory as a row pointer. The override hands back zero views, and `XamUserCreateStatsEnumerator` now fails instead of returning its first argument.

Still to check: whether progress is saved (no save file has appeared yet); the Nights adventure itself (the DLC is in the content folder, see SETUP, and the game now runs as the full version); the `music\` and `LevelEditor` paths the game probes and doesn't find (probably dev-only); about 217 more code-built pointers to addresses that aren't functions, which may need entries if one turns up in a crash.

## Phase 2: scoping and shadow hooks

- Runtime trace of the game's Direct3D calls to find the draw, state, texture, render-target, resolve and present functions.
- Shadow hooks that log each call's arguments and pass through, like RePiGgle2 Phase 1.
- Record the shaders, vertex formats and texture formats actually used.

## Phase 3: native renderer

- Port RePiGgle2's native renderer (mirror mode, then present mode) to Peggle 1's functions and formats.
- DXT decoding on the GPU; ETC2 transcode cache for the Pi.

## Phase 4: Pi packaging and tuning

- ARM64 cross-compile and a Batocera ports package, as for RePiGgle2.
- Measure and fix frame time and memory on the Pi.

## Rules for this repo

- Never commit retail game files or code generated from them.
- Don't copy code from GPL projects.
- Shared fixes go to RePiGgle2 too, where they apply.
