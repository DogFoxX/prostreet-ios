<p align="center">
  <img src="assets/hero.png" alt="ProStreet for iOS" width="640">
</p>

<h3 align="center">NFS ProStreet Xbox 360 recompiled to run natively on iOS</h3>

<div align="center">

[![Static Badge](https://img.shields.io/badge/Listed_on-PortLibrary-black?labelColor=%23c8f76a)](https://portlibrary.com/port/nfs-prostreet-ios/)
[![Static Badge](https://img.shields.io/badge/Listed_on-PlayPorted-black?labelColor=%23d0275a)](https://playported.com/ports/4279-need-for-speed-prostreet/)

</div>

> [!NOTE]
> This project was built with the help of [Claude Code](https://claude.com/claude-code).

> [!IMPORTANT]
> **Bring your own files.** This project does not redistribute any game files: no ISO, no title
> updates and no DLC. You provide them yourself, from your own copy of the game.

## About

<p align="center">
  <img src="screenshots/Race-Touch-Controls.png" alt="A race with the touch controls" width="49%">
  <img src="screenshots/Drag-Touch-Controls.png" alt="A drag race with the touch controls" width="49%">
</p>

<p align="center">
  <img src="screenshots/Race-120FPS.gif" alt="A race at 120 FPS on an iPhone in a controller" width="98.5%">
</p>

This project uses [XenonRecomp](https://github.com/hedge-dev/XenonRecomp) to recompile the
game's Xbox 360 code into C++, ahead of time. Everything that runs that code on iOS is the
project's own custom runtime: the stand-in for the console's operating system, the Metal
renderer for its graphics chip, the audio, and the iOS app around it.
[docs/HOW_IT_WORKS.md](docs/HOW_IT_WORKS.md) explains how it fits together.

## Running the game

You need an iPhone or iPad on iOS 18 or newer, and your own US Xbox 360 copy of Need for Speed
ProStreet as an `.iso`, with Title Update 2.

1. **Download the IPA.** Get `ProStreet-<version>.ipa` from the
   [Releases](https://github.com/DogFoxX/prostreet-ios/releases) page.
2. **Sideload it.** The IPA is unsigned: install it with the signing app of your choice. It also runs
   from [LiveContainer](https://github.com/LiveContainer/LiveContainer), but the frame rate was less
   steady there at 60 fps than with the app installed by itself.
3. **Create a profile.** Open the app and tap **New Profile** on the home screen, or **Import**
   to bring in profiles exported from the app before. Each profile is its own player, with its own
   alias and careers, like a profile on the console.
4. **Add the game files.** Either way works:
   - **In the Files app:** open **On My iPhone → ProStreet** and put the files there: the
     `.iso`, `TU2.zip` (or the US disc's title-update package) and, if you have any, DLC in a
     `DLC` folder. They are found when the app opens.
   - **From the launcher:** open **Settings → System** and use **Choose ISO from Files**,
     **Choose TU2 from Files** and **Choose DLC from Files** (DLC as `.zip` files).

   The ISO must be the US disc (Title ID `45410822`, Media ID `23801945`). Title Update 2 is
   required. Six DLC packs are supported: Energizer Lithium, Collector's Edition, Bugatti
   Veyron, McLaren F1, and Car Bundles 1 and 2.
5. **Play.** The System tab shows what was found. Tap **Play** on the home screen.

## Tested devices

Only one device has ever been tested with this project:

| Device | Chip | RAM | iOS |
| --- | --- | --- | --- |
| iPhone 17 | A19 | 8 GB | 27.2.1 |

It can hold every Frame Rate Limit, even 120 fps, but higher frame rates heat it up very quickly:
this iPhone has no vapor chamber. For longer sessions, use a lower limit and play off the charger.
The project is constantly looking at optimizations.

## Features

**Graphics**
- Render Scale from 25% to 200% of the console's 1280x720
- Aspect Ratio: the game's 16:9, or your screen's shape
- Anti-Aliasing: FXAA, SMAA, TAA, MSAA 2x (the game's) or 4x, Bilinear, or off
- MetalFX Upscaling, with five upscaling targets
- Anisotropic Filtering and Extended Mipmaps
- Reflection Quality
- Shadow Quality, from off to Ultra
- Motion Blur on or off
- Frame Rate Limit of 30, 48, 60, 80 or 120 fps (48, 80 and 120 need a 120 Hz screen), with Match
  Screen Refresh Rate, Triple Buffer and Hold frames when late
- An FPS counter and a performance overlay
- An in-game menu that changes most of these while you play

**Performance**: Optimized, Balanced or High Performance presets, or Custom: the GPU thread on the
power-saving cores, the reflections' update rate, 30 fps in menus, and frame rate limits when the
phone is warm or the battery is low.

**Mods**, built in and off by default, each with its own options (see [Credits](#credits)):
- Handling: Noob's Handling Overhaul, Sharp Driving
- Career: Economy Overhaul, Hardcore Kings, Multi Unlocker
- Misc: Steering Input Fix, Centered Hood Cam, HD UI, HD Liveries (HD textures need an A17 Pro
  or newer)

**Cheats**, from the launcher or the in-game menu: Set Cash, Infinite Cash, Infinite Nitrous,
Nitrous Instant Refill, No Damage, Never Blow Engine, Infinite Repair Markers, Always Max Grip
(drag races), Unlock All Cars, Unlock Everything and Unlock Secret Code Rewards.

**Controls**
- Controllers, with rumble, stick deadzones and remappable driving controls. The launcher can be
  used with a controller too, and shows Xbox or PlayStation icons to match it.
- Touch driving controls, with their own speedometer: steering as buttons or analogue, adjustable
  opacity, phone vibration and launch control for drag races.
- Gyro steering: steer by turning the phone, with an adjustable maximum rotation and deadzone, and
  an overlay that shows how far you steer. The camera can roll with the phone (Camera Roll), and the
  hood cameras can turn into the corner (Look Into Corners).
- Touch on the game's own menus, with an iOS keyboard for its text fields, and in the garage: paint,
  vinyls and decals, parts, Autosculpt, tuning, blueprints, and custom race days.

Touch driving controls and remapped controls need the game's own controls set to Configuration 1.

**Also:** skip the startup videos, the Start screen and the career videos, profiles with play
history that can be exported and imported, saves and game, control and cheat settings kept per
profile, and a log with levels.

## Building your own IPA

The IPA is built on Windows, without a Mac, from your own copy of the game. Follow the build guide
in [docs/BUILD.md](docs/BUILD.md). [docs/HOW_IT_WORKS.md](docs/HOW_IT_WORKS.md) explains how the
game is recompiled and run.

## Credits

The built-in mods are the work of their authors, from [nfsmods.xyz](https://nfsmods.xyz):

| Mod | Author |
| --- | --- |
| [Noob's Handling Overhaul](https://nfsmods.xyz/mod/6557) | NoobSolid26 |
| [Sharp Driving](https://nfsmods.xyz/mod/2175) | Silver Racer |
| [Economy Overhaul](https://nfsmods.xyz/mod/3104) | Zyphir |
| [Hardcore Kings](https://nfsmods.xyz/mod/2657) | hypeeerspeed |
| [Multi Unlocker](https://nfsmods.xyz/mod/1285) | Lexal |
| [Steering Input Fix](https://nfsmods.xyz/mod/7420) | Jammygamer |
| [Centered Hood Cam](https://nfsmods.xyz/mod/1127) | ArdaCsknn |
| [HD UI](https://nfsmods.xyz/mod/3651) | Madevi |
| [HD Liveries](https://nfsmods.xyz/mod/4498) | ProgAbaddon |

The PlayStation button prompts, shown while a PlayStation controller is in use, are from
[PlayStation 3 Buttons](https://nfsmods.xyz/mod/2445) by Aero_, based on EA Black Box's original
design and art. A few that it doesn't have (d-pad directions, right stick up and down) are made
from its own.

None of the mods' files are in this repository, and their files were not changed. The changes
the mods make to the game are applied by the app's own code. The HD UI and HD Liveries
textures are packed at build time from your own downloads of those mods, used as they are.

The app also credits each mod's author and links to its page in the launcher.

Thanks to [XenonRecomp](https://github.com/hedge-dev/XenonRecomp), which recompiles the game's
code, and to [FFmpeg](https://ffmpeg.org/), whose XMA decoder plays its audio.

## License

GPLv3: see [LICENSE](LICENSE). Need for Speed ProStreet is a trademark of Electronic Arts. This
project is not affiliated with or endorsed by Electronic Arts.
