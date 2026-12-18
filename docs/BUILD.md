# Building the IPA

The IPA is built on Windows, without a Mac. The build recompiles the game from your own
copy of it, so it needs the game's disc image and Title Update 2 as well as the toolchains.
[HOW_IT_WORKS.md](HOW_IT_WORKS.md) explains what each step does.

## 1. Install the tools

| Tool | Notes |
| --- | --- |
| Windows 10 or 11, x64 | |
| [Python](https://www.python.org/) 3.10 or newer | then `pip install pillow pyyaml` |
| [LLVM](https://github.com/llvm/llvm-project/releases) | clang and lld; tested with 23.1 |
| [Visual Studio Build Tools](https://visualstudio.microsoft.com/downloads/) 2026 (18) | the "Desktop development with C++" workload, with CMake. It builds XenonRecomp and the two small tools that read the game's program |
| [Git for Windows](https://git-scm.com/) | `git` on PATH; its `bash.exe` runs FFmpeg's configure |
| [7-Zip](https://www.7-zip.org/) | opens the HD Liveries download if it's a .rar or .7z |

## 2. Get the toolchains

Put them anywhere; `toolchain/` in the project folder is ignored by git, so it is a good
place.

**XenonRecomp**, at the commit this project's patch is for, with its submodules. The build
applies `recomp/xenonrecomp.patch` to it and builds it.

```powershell
git clone --recursive https://github.com/hedge-dev/XenonRecomp.git toolchain/XenonRecomp
```

```powershell
git -C toolchain/XenonRecomp checkout ddd128b
```

```powershell
git -C toolchain/XenonRecomp submodule update --init --recursive
```

**FFmpeg** n9.1. Only its XMA decoder is built.

```powershell
git clone --depth 1 --branch n9.1 https://github.com/FFmpeg/FFmpeg.git toolchain/ffmpeg
```

**The iPhoneOS SDK** (27.2), from Xcode. Download `Xcode_27.2.xip` from
[Apple's developer downloads](https://developer.apple.com/download/all/) (an Apple account
is enough), then take the SDK out of it:

```powershell
python tools/extract_sdk.py Xcode_27.2.xip toolchain/sdk
```

That makes `toolchain/sdk/iPhoneOS27.2.sdk`.

## 3. The game and the mods

- **The disc image**: the US Xbox 360 disc of Need for Speed ProStreet as an `.iso` (Title ID
  `45410822`, Media ID `23801945`), dumped from your own disc.
- **Title Update 2**: `TU2.zip` with the title-update packages, or just the package for the
  US disc.
- **A mods folder** with the downloads of the two HD texture mods, as they come:
  - HD UI, from [nfsmods.xyz/mod/3651](https://nfsmods.xyz/mod/3651): its zip.
  - HD Liveries, from [nfsmods.xyz/mod/4498](https://nfsmods.xyz/mod/4498). That page's zip
    only holds a link to the real download. Put the archive the link gives (or the folder it
    unpacks to) in the mods folder. Its `2048` set is used.

  The build finds them by what's inside, so their file names don't matter. Other files in
  the folder are left alone.

## 4. toolchain.yml

Copy `toolchain-example.yml` to `toolchain.yml` at the project root and set where each of
the above is. Relative paths are relative to the file itself. `toolchain.yml` isn't
committed. A toolchain file kept elsewhere is passed with `--toolchains <file>`.

## 5. version.yml

The app's version is in `version.yml` at the project root:

```yaml
version: 0.1.0
```

It must be one to three numbers separated by dots. `--version` overrides it for one build.

## 6. Build

```powershell
python tools/build_ipa.py
```

Or, with a toolchain file elsewhere and another version:

```powershell
python tools/build_ipa.py --toolchains D:/ProStreet/toolchain.yml --version 0.1.1
```

The IPA is `builds/ProStreet-<version>.ipa`. The first build takes a while: it builds
XenonRecomp, recompiles the game and compiles about 500 files of generated code. After
that, a step only runs again when what it reads has changed. Build output is in `out/`;
deleting it starts over.

The steps, in order:

1. XenonRecomp: applies `recomp/xenonrecomp.patch` to the clone, builds it
2. `out/xexdump.exe` and `out/xexpatch.exe` (from `tools/xexdump/`)
3. `tools/tu2.py`: the game's program, with Title Update 2 applied, to `out/private/tu2`
4. `tools/recomp.py`: the program recompiled to C++, in `out/recomp/ppc`
5. `tools/build_guest.py`: that code compiled for arm64
6. `tools/build_ffmpeg.py`: FFmpeg's XMA decoder
7. `tools/gen_textures.py`: the HD UI and HD Liveries packs, to `out/mods`
8. The app, linked and packed into the IPA

## 7. Install

The IPA is unsigned. Sign and install it with your sideloading tool of choice. Then put the
disc image (and DLC, if you have any) in the app's folder in the Files app: see the
[README](../README.md).

## Building with GitHub Actions

`.github/workflows/build-ipa.yml` builds the IPA and makes a draft release of it. GitHub's
own machines can't build it: they don't have the game, the iOS SDK or your toolchains.
So the workflow runs on a **self-hosted runner**, GitHub's runner program on your own
Windows PC, where `toolchain.yml` points to all of those.

### Setting up the runner

1. On GitHub, in the repo: **Settings → Actions → Runners → New self-hosted runner**,
   Windows, x64. Follow its commands to download and configure the runner, in a folder of
   its own (for example `C:\actions-runner`). Keep the default labels (`self-hosted`,
   `Windows`, `X64`).
2. Run it as yourself, so that it finds your Python, Git and the rest on PATH: start
   `run.cmd` when you want builds to run. As a service it runs under another account,
   unless you give it yours.
3. Because the repo is public: under **Settings → Actions → General**, set "Fork pull request
   workflows from outside collaborators" to **Require approval for all outside
   collaborators**. The workflow only starts by hand and only people with write access can
   start it, but this keeps other workflows that someone adds in a pull request off your PC.

The runner keeps its checkout, `out/` included, between runs, so later builds only redo what
changed.

### Making a release

1. Set the new version in `version.yml`, commit and push.
2. Start the workflow: **Actions → build-ipa → Run workflow** on GitHub, or in VS Code's
   GitHub Actions extension, **Run workflow** on `build-ipa`. It asks for the path of
   `toolchain.yml` on the runner's machine, for example
   `C:\Users\you\Projects\prostreet-ios\toolchain.yml`. The build runs in the runner's own
   checkout, but the paths in the file are relative to the file, so the one in your project
   folder works as it is.
3. The workflow stops at once if that version already has a release or tag. Otherwise it
   builds the IPA and makes a **draft** release: tag and title are the version (no `v`),
   the notes are empty and `ProStreet-<version>.ipa` is attached.
4. On GitHub, under **Releases**, edit the draft: write the notes and publish it. The tag is
   made then, on the commit that was built.
