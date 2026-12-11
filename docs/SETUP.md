# Setting up the game files and the recomp project

Everything here runs on the Linux x86-64 development machine. Paths assume the same layout as RePiGgle2:

```
~/Projects/peggle2-linux/sdk-install   ReXGlue SDK build shared with RePiGgle2
~/Projects/repiggle-linux/RePiGgle     this repository
~/Projects/repiggle-linux/game         extracted base game (not committed)
~/Projects/repiggle-linux/content      extracted DLC (not committed)
```

## 1. Dump the game and the DLC

From your own console or account you need two STFS packages:

- the *Peggle* XBLA title package (a `LIVE` or `PIRS` file named by a 40-hex-digit hash, under `Content/0000000000000000/<title id>/000D0000/`);
- the *Peggle Nights* DLC package (same folder pattern, content type `00000002`).

Write down the title id folder name: the DLC must sit under the same one.

## 2. Extract them

```bash
python3 tools/stfs_extract.py <title package>
python3 tools/stfs_extract.py <title package> ../game
```

The first command only lists the files. `../game` must end up holding `default.xex` and the game's data.

The DLC is not code, so it is not recompiled: the game opens it at run time through the XAM content API. The SDK looks for extracted marketplace content at

```
<content root>/0000000000000000/<title id>/00000002/<package file name>/
```

so extract it there, using the package's own file name as the folder name:

```bash
python3 tools/stfs_extract.py <DLC package> ../content/0000000000000000/<title id>/00000002/<DLC package file name>
```

Which content root the app uses, and whether the SDK also needs the package's `.header` file under `Headers/00000002/`, is checked in Phase 1 (see PLAN).

## 3. Generate the recomp project

```bash
~/Projects/peggle2-linux/sdk-install/bin/rexglue init --project-name peggle --xex-path ../game/default.xex --game-root ../game --project-root peggle
```

This writes `peggle/peggle_manifest.toml`, the CMake files and `peggle/generated/`. `generated/default/` holds code translated from the XEX and is git-ignored; everything else is committed.
