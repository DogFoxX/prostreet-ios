# ProStreet (iOS)

Native iOS build of the Xbox 360 release of Need for Speed ProStreet, run from your own US disc image. The repo ships no game code or assets.

## On the phone

Everything lives in the app's root folder, visible in **Files → On My iPhone → ProStreet**:

| Path | What |
| --- | --- |
| `*.iso` | The US Xbox 360 ISO (Title ID `45410822`, Media ID `23801945`, region NTSC-U). It's detected automatically; other ISOs are ignored and the reason is shown in **System**. **Choose ISO from Files** moves the file into this folder (copies it if moving isn't possible). |
| `DLC/` | Optional DLC packages (Xbox 360 `LIVE`/`PIRS`/`CON`). Any folder layout works; packages are found recursively and listed by their real name. **Choose DLC from Files** takes one or more `.zip` files, finds every DLC inside, and puts each in its own `DLC/<real name>/` folder. Zips must use Store or Deflate compression. |
| `save/` | A folder for each profile, with its alias and careers, and its `profile` file: name, xuid and a `played=<start unix seconds> <duration seconds>` line per session. Import/export as a `.zip` from **Profile Manager**. |
| `settings.json` | Launcher settings. |
| `log.txt` | App and game log, rewritten on every launch. After a crash, copy it before reopening the app. |

## Building

The IPA is built on Windows, without a Mac, from your own copy of the game: see
[docs/BUILD.md](docs/BUILD.md). In short, with the toolchains, the game and the mods set in
`toolchain.yml` (from `toolchain-example.yml`):

```powershell
python tools/build_ipa.py
```

The output is `builds/ProStreet-<version>.ipa` (unsigned; sign and install it with your
sideloading tool). The version comes from `version.yml`, or `--version`.

[docs/HOW_IT_WORKS.md](docs/HOW_IT_WORKS.md) explains how the game is recompiled and run.

## Layout

- `src/runtime/`: the stand-in for the console (memory, kernel, files, GPU commands, audio, mods, cheats)
- `src/gpu/`: the graphics, with Metal
- `src/app/`: the UIKit launcher and the game's screen (Objective-C++)
- `src/core/`: portable C++ (disc images, STFS packages, zip, profiles, saves, log)
- `recomp/`: the recompiler's settings for this game, and our XenonRecomp patch
- `tools/`: the build

## License

GPLv3: see [LICENSE](LICENSE). The game itself is not part of this project.
