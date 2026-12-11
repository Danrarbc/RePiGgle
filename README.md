# RePiGgle

A native build of **Peggle** (Xbox 360 XBLA) with the **Peggle Nights** DLC, made by static recompilation with [ReXGlue](https://github.com/rexglue/rexglue-sdk), and aimed at a 2 GB Raspberry Pi 4 running Batocera. It is the Peggle 1 counterpart to [RePiGgle2](https://github.com/Danrarbc/RePiGgle2).

> **No game files are included.** You need your own legally dumped copy of *Peggle* (XBLA) and, for the Nights adventure, your own *Peggle Nights* DLC package.

## Status

Phase 0: repository setup. Nothing builds yet: the recomp project is generated from the game's XEX, which has to be dumped first. See [docs/PLAN.md](docs/PLAN.md) and [docs/SETUP.md](docs/SETUP.md).

| Target | State |
|---|---|
| Linux x86-64 (development and testing) | Not started |
| Raspberry Pi 4 (Batocera, ARM64) | Not started |

## Layout

| Path | What it holds |
|---|---|
| `peggle/` | The ReXGlue project (created by `rexglue init`, see SETUP) |
| `tools/stfs_extract.py` | Lists or extracts XBLA and DLC (STFS LIVE/PIRS/CON) packages |
| `docs/` | Plan and setup notes |

## Credits and license

- [ReXGlue](https://github.com/rexglue/rexglue-sdk) by Tom Clay, and the [Xenia](https://xenia.jp) project by Ben Vanik and contributors.
- [Peggle 2 Recomp](https://github.com/Goaisim/Peggle-2-Recomp) by Goaisim, whose app code RePiGgle2 builds on.
- Released under the [MIT License](LICENSE). Code from GPL projects (for example Unleashed Recompiled) must not be copied in.
