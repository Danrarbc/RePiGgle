# RePiGgle plan

Goal: Peggle (XBLA) with the Peggle Nights DLC playable at 60 fps on a 2 GB Raspberry Pi 4 under Batocera.

Approach: the same as RePiGgle2. Recompile the XEX with ReXGlue, get it running on the SDK's Xenos GPU emulation on Linux x86-64, then replace that emulation with a small native Vulkan renderer that fits the Pi's V3DV limits. Peggle 1 and Peggle 2 are different engines, so RePiGgle2's renderer is a template, not a drop-in: every function address and state offset has to be found again.

## Phase 0: repo setup (in progress)

- Repository skeleton, STFS extractor, setup notes.
- Waiting on: the dumped title package and Peggle Nights DLC package.

## Phase 1: recomp boots on x86-64

- `rexglue init` from `default.xex`; fix codegen problems (manual function boundaries in a `*_functions.toml`, as Peggle 2 needed).
- App code (`main.cpp`, window, settings, input) adapted from RePiGgle2 where it isn't Peggle 2 specific: game locator, mouse and keyboard input, input recording and replay, separate save folder (`~/.local/share/repiggle`).
- Base game playable from start to the end of the Adventure.
- Nights DLC: confirm the game finds the extracted package (content root, `.header` file, license mask), and that the Nights adventure and its extra levels load.

Done when: both adventures, Quick Play, Challenges and Duel run at 60 fps with the SDK GPU path.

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
