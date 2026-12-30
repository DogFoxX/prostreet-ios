# Building the IPA

The IPA is built on Windows, without a Mac. The build recompiles the game from your own
copy of it, so it needs the game's disc image and Title Update 2 as well as the toolchains.
[HOW_IT_WORKS.md](HOW_IT_WORKS.md) explains what each step does.

## 1. Install the tools

| Tool                                                                                 | Notes                                                                                                                               |
| ------------------------------------------------------------------------------------ | ----------------------------------------------------------------------------------------------------------------------------------- |
| Windows 10 or 11, x64                                                                |                                                                                                                                     |
| [Python](https://www.python.org/) 3.10 or newer                                      | then `pip install pillow pyyaml`                                                                                                    |
| [LLVM](https://github.com/llvm/llvm-project/releases)                                | clang and lld; tested with 23.1                                                                                                     |
| [Visual Studio Build Tools](https://visualstudio.microsoft.com/downloads/) 2026 (18) | the "Desktop development with C++" workload, with CMake. It builds XenonRecomp and the two small tools that read the game's program |
| [Git for Windows](https://git-scm.com/)                                              | `git` on PATH; its `bash.exe` runs FFmpeg's configure                                                                               |
| [7-Zip](https://www.7-zip.org/)                                                      | opens the HD Liveries download if it's a .rar or .7z                                                                                |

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
- **A mods folder** with the downloads of these texture mods, as they come:
  - HD UI, from [nfsmods.xyz/mod/3651](https://nfsmods.xyz/mod/3651): its zip.
  - HD Liveries, from [nfsmods.xyz/mod/4498](https://nfsmods.xyz/mod/4498). That page's zip
    only holds a link to the real download. Put the archive the link gives (or the folder it
    unpacks to) in the mods folder. Its `2048` set is used.
  - PlayStation 3 Buttons, from [nfsmods.xyz/mod/2445](https://nfsmods.xyz/mod/2445): its zip.
    Its `COLOR` set is used for the button prompts of PlayStation controllers.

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

It must be one to three numbers separated by dots, with `-1`, `-2` ... after them for a test build (`0.1.3-1`). `--version` overrides it for one build.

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
6. `tools/build_ffmpeg.py`: FFmpeg's XMA decoder, from a changed copy of one of its files, so that
   each decoder takes 0.4 MiB instead of 3.9 (`SMALLER` in the script). Your clone isn't changed, but
   it must be FFmpeg n9.1: the build stops if it doesn't find the lines it changes
7. `tools/gen_textures.py`: the HD UI and HD Liveries packs, and `tools/gen_buttons.py`: the
   PlayStation button prompts, to `out/mods`
8. The app, linked and packed into the IPA, with the shader list `tools/pipeline_list.py` makes

The app builds the game's shaders before the game starts, from a list (`assets/pipelines.txt`). What
a phone met beyond that list is in `cache/pipelines.bin`, in the app's folder in the Files app. Put that
file at the project root and the next build adds it to the list and the IPA. The file has shaders of
the game in it, so git ignores it. The list has none: the build reads them from your disc image.

## 7. Install

The IPA is unsigned. Sign and install it with your sideloading tool of choice. Then put the
disc image (and DLC, if you have any) in the app's folder in the Files app: see the
[README](../README.md).
