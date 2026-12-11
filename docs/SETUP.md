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

The content root is the app's user data folder, `~/.local/share/repiggle` (or `$XDG_DATA_HOME/repiggle`). The SDK lists each package folder and doesn't need the package's `.header` file. For the Peggle Nights package (`6AE5772224F8D86683B03E3A1B7509A48D1D4AAE58`):

```bash
python3 tools/stfs_extract.py <DLC package> ~/.local/share/repiggle/0000000000000000/58410889/00000002/6AE5772224F8D86683B03E3A1B7509A48D1D4AAE58
```

Avatar award packages (content type `00009000`) aren't needed.

## 3. Generate the recomp project

```bash
~/Projects/peggle2-linux/sdk-install/bin/rexglue init --project-name peggle --xex-path ../game/default.xex --game-root ../game --project-root peggle
```

`rexglue init` resolves these paths from the current directory and records them relative to the project. It has already been run: the manifest and app code are committed, with `peggle_manifest.toml` including the codegen fixes in `peggle_functions.toml`. Regenerate the code with:

```bash
cd peggle && ~/Projects/peggle2-linux/sdk-install/bin/rexglue codegen peggle_manifest.toml
python3 ../tools/find_cross_gotos.py generated/default
```

`generated/default/` holds code translated from the XEX and is git-ignored. The second command reports any function with gotos into another function, which won't compile.

## 4. Build and run

```bash
cmake -S peggle -B ../build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_PREFIX_PATH=$HOME/Projects/peggle2-linux/sdk-install
ninja -C ../build
LD_LIBRARY_PATH=$HOME/Projects/peggle2-linux/sdk-install/lib ../build/peggle --game_data_root=$HOME/Projects/repiggle-linux/game
```

## 5. Cheats and save tools

Start with `--infinite_balls=true` to keep the ball count from going down after a shot. Free balls still add to it.

`tools/peggle_save.py` shows or sets Adventure progress in the profile save, for example `python3 tools/peggle_save.py goto 11 5` to make Stage 11 level 5 the next level. Run it with the game closed; it backs up the save first.
