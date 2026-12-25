# Star Wars Episode I: Racer for PS Vita

An unofficial PS Vita port of the Windows PC version of *Star Wars Episode I: Racer* (1999).
It runs the original game executable from your own copy, with full widescreen at 960 × 544, the full draw distance of
the PC version and a target of 30 fps in races.

> **Status: beta (0.9.0-beta.1).** The game is fully playable, but some screens are still slow and a few graphics bugs
> are known (see [Known issues](#known-issues)). Bug reports are welcome.

> **Made with AI.** The code, the tools and this README were written with AI coding assistants: first OpenAI Codex,
> then Claude by Anthropic. The maintainer directed the work, decided what goes in and tested it on real PS Vita
> hardware throughout.

**No game files are included, and there is no ready-made VPK.** You build the VPK yourself from your own copy of the game
(GOG version). A script does all of it in one command, see [Building the VPK](#building-the-vpk).

## Contents

- [Requirements](#requirements)
- [Building the VPK](#building-the-vpk)
- [Installation on the Vita](#installation-on-the-vita)
- [Controls](#controls)
- [Saves and logs](#saves-and-logs)
- [Performance](#performance)
- [Known issues](#known-issues)
- [What's next](#whats-next)
- [Reporting bugs](#reporting-bugs)
- [How it works](#how-it-works)
- [Credits](#credits)
- [License](#license)

## Requirements

**On the Vita:**
- **A PS Vita with custom firmware:** HENkaku/Ensō and VitaShell. Tested on PS Vita 1000 (OLED) and PS Vita 2000 (Slim).
  PS TV is not tested yet.
- **`libshacccg.suprx` in `ur0:data/`:** the shader compiler that most 3D homebrew needs. Without it the game shows a
  message and ends. [ShaRKBR33D](https://github.com/Rinnegatamante/ShaRKBR33D) extracts it on the Vita.
- **About 550 MB free on `ux0:`.**
- **Recommended plugins:**
  - [**PSVshell**](https://github.com/Electry/PSVshell), set to the maximum clocks for this game: 500 MHz CPU, 222 MHz
    GPU, 222 MHz bus and 166 MHz XBAR. Without it the game runs at 444 MHz and noticeably slower. Set the clocks in the
    PSVshell menu and save a profile, or copy the included profile `release/psvshell/BYTS00001` to
    `ur0:data/PSVshell/profiles/`. Higher clocks drain the battery faster.
  - **CapUnlocker.** It lets the game use the fourth CPU core for a helper thread. Without it the helper shares a core
    with the renderer and the game runs a little slower.

**Your own copy of the game:** *STAR WARS Episode I Racer* from GOG in its current version: build 51219387389185305,
offline installer *1.0 hotfix3 (20791)*. Older GOG builds (for example 51175905610599688) and other releases are not
supported. The build number is in `goggame-1288119483.info` in the game folder. If yours is older, update the game in
GOG Galaxy or install the current offline installer from your GOG library. The tools check your copy.

**On your PC, to build the VPK:**
- [Docker](https://docs.docker.com/get-docker/) with about 8 GB of memory for containers (less works with fewer
  parallel jobs, see below).
- git and Python 3.9 or newer.
- About 6 GB of free disk space and an internet connection for the first build.

## Building the VPK

The port contains code that is translated from the game's executable, and LiveArea images made from the game's artwork.
They are not part of this repository. The build script creates them from your own installation on your PC and then builds
the VPK in the official VitaSDK Docker image. Nothing from your game leaves your PC.

The build script has been tested on macOS (Apple Silicon) and on Windows 10 with WSL 2 (Ubuntu 22.04). Linux should
work the same way; please report problems.

### 1. Install the tools

**Windows 10 or 11** (the build runs in Ubuntu under WSL 2):
1. Open PowerShell as administrator and run `wsl --install -d Ubuntu`. Restart the PC when asked. Then open *Ubuntu*
   from the Start menu and choose a user name and password. All following commands run in this Ubuntu terminal.
2. Install the tools and Docker in Ubuntu:
   ```sh
   sudo apt update && sudo apt install docker.io git python3 python3-venv python3-pip
   sudo usermod -aG docker $USER
   ```
   Then close Ubuntu, run `wsl --shutdown` in PowerShell and open Ubuntu again, so that you are in the `docker` group.
   Docker needs systemd in WSL, which current Ubuntu images turn on (`systemd=true` under `[boot]` in `/etc/wsl.conf`).
   Docker Desktop works too: enable Ubuntu in its *Settings → Resources → WSL integration* instead of installing
   `docker.io`.
3. WSL gives Linux half of the PC's memory. With 16 GB or more that is enough. With less, build with `JOBS=2` (see
   below), or raise the limit in `%UserProfile%\.wslconfig` (`memory=8GB` under `[wsl2]`).
4. Keep the source in your Ubuntu home folder, as the commands below do, not under `/mnt/c`: it builds much faster there.
5. Your GOG installation is reachable from Ubuntu as `/mnt/c/GOG Games/STAR WARS Racer` (offline installer) or
   `/mnt/c/Program Files (x86)/GOG Galaxy/Games/STAR WARS Racer` (GOG Galaxy). Adjust it to where you installed the game.
6. The finished VPK is in the Ubuntu file system. The build script prints its Windows path
   (`\\wsl.localhost\Ubuntu\home\...`), or open the folder with `explorer.exe build/vpk` in Ubuntu.

**macOS:**
1. Install [Docker Desktop](https://docs.docker.com/desktop/setup/install/mac-install/). In *Settings → Resources*, give
   it at least 8 GB of memory.
2. Install git with `xcode-select --install` (or Homebrew). Python 3 comes with it.

**Linux:** install Docker, git, Python 3 and the venv module with your package manager
(for example `sudo apt install docker.io git python3 python3-venv python3-pip`), and add yourself to the `docker` group.

**Without a Windows PC:** the game is made for Windows only, but you do not need to run it. Download the offline
installer *1.0 hotfix3 (20791)* from your GOG library and extract it with [innoextract](https://constexpr.org/innoextract/)
(`brew install innoextract` or `sudo apt install innoextract`):

```sh
innoextract -g -d "$PWD/STAR WARS Racer" "setup_star_warstm_episode_i_-_racertm_1.0_hotfix3_(20791).exe"
```

Give the target folder as a full path, as above: innoextract 1.8 (Ubuntu 22.04) fails with a relative one. Then pass the
folder that contains `SWEP1RCR.EXE` to the tools below. They also find the icon and the default settings
where innoextract puts them.

### 2. Get the source and the Python packages

```sh
git clone https://github.com/bytesilence/sw-racer-vita.git
cd sw-racer-vita
python3 -m venv .venv
. .venv/bin/activate
python3 -m pip install -r release/requirements.txt
```

The packages are capstone 5.0.7 and unicorn 2.1.4 in exactly these versions (the generated code depends on them), and
Pillow for the LiveArea images.

### 3. Build

```sh
release/build_vpk.sh "/path/to/STAR WARS Racer"
```

The script:
1. checks your tools and your game (the English GOG executable),
2. downloads the pinned dependencies (pcrecomp, SW_RACER_RE, Unicorn) into `build/vpk/deps`,
3. translates the game code from your `SWEP1RCR.EXE` and reads the film decoder tables from your `Smush.dll`,
4. makes the bubble icon and LiveArea images from your game's artwork,
5. builds Unicorn and the port in the VitaSDK Docker image (30–90 minutes; the first run also downloads the image).
   For example about 30 minutes on an Apple M-series Mac with `JOBS=8`, and 80 minutes on an 8-core Windows laptop
   with the default 4 jobs. With 16 GB of memory or more for Docker, `JOBS=8` is about twice as fast.

The compiler prints many warnings about the generated code (for example "infinite recursion detected" or "may be used
uninitialized"). They are expected and do not stop the build.

The result is `build/vpk/SW-Racer-Vita-0.9.0-beta.1.vpk`. Later builds reuse the downloads.

**If something goes wrong:**
- *Docker runs out of memory* (the build stops with "Killed" or exit code 137): give Docker more memory, or build with
  fewer parallel jobs: `JOBS=2 release/build_vpk.sh "/path/to/STAR WARS Racer"`.
- *"not the game build this port supports"*: your copy is another GOG build or release. Update the game in GOG Galaxy,
  or install or extract the current offline installer *1.0 hotfix3 (20791)* from your GOG library.
- *"no LiveArea images"*: the message above it names the missing file. The VPK works without the images, but has no
  icon and background on the Vita.
- *"Python needs capstone 5.0.7 and unicorn 2.1.4"*: activate the virtual environment (`. .venv/bin/activate`) and
  install the packages again.

**The VPK contains code and images made from your copy of the game. It is for your own use: do not share it.**

## Installation on the Vita

1. **Prepare the game data on your PC.** No extra packages are needed:

   ```sh
   python3 release/prepare_game_data.py "/path/to/STAR WARS Racer"
   ```

   The tool checks your installation against GOG's own checksum list. Then it creates a folder `SW_RACER` with
   everything the port needs. Your installation is not changed.
   - GOG's starting pilot ANAKIN and the default records come along, as in a fresh installation. Add `--with-saves`
     to take your own PC pilots and progress along too.
   - Add `--output FOLDER` to choose where `SW_RACER` is created. On Windows, run the tool in Ubuntu with, for example,
     `--output /mnt/c/Users/YOUR_NAME/Desktop` to get the folder on your desktop.
2. **Copy `SW_RACER` to `ux0:data/` on the Vita.** USB in VitaShell is much faster than FTP, the folder holds about
   2,600 files. Afterwards these must exist: `ux0:data/SW_RACER/SWEP1RCR.EXE` and `ux0:data/SW_RACER/data/`.
3. **Copy the VPK to the Vita and install it with VitaShell.** VitaShell warns about extended permissions. That is
   expected.
4. **Optional:** set PSVshell to the maximum clocks for the game, or copy the included profile
   `release/psvshell/BYTS00001` to `ur0:data/PSVshell/profiles/` (see [Requirements](#requirements)).

If game files or `libshacccg.suprx` are missing, or the `SWEP1RCR.EXE` is not the supported version, the game says so at
start.

Starting takes about half a minute until the intro videos. The first start takes a few seconds longer, because the
game prepares its shaders once.

To update, install the new VPK over the old one. Game data and saves stay where they are.

## Controls

| Race | |
|---|---|
| R | Accelerate |
| L | Brake |
| Left stick | Steer (analog) |
| Right stick (left/right) | Tilt |
| Cross | Boost |
| Square | Slide |
| Triangle | Repair |
| Select | Camera |
| Start or Circle | Pause |

**Menus:**
- The left stick and the D-pad both move between items, one item per press.
- Cross confirms, Circle goes back.
- Creating a pilot opens the Vita keyboard.

## Saves and logs

The game saves on its own to `ux0:data/SW_RACER/save/`:
- `data/player/`: pilots (`NAME.sav`) and records (`tgfd.dat`)
- `data/config/`: settings

To back up your progress, copy this folder while the game is closed. Copying a new `SW_RACER` folder from your PC
over the old one keeps it.

Each start writes a log to `ux0:data/SW_RACER/logs/`. The newest 20 logs are kept.

## Performance

Races run at about 30–40 fps on a Vita at 500 MHz with the recommended plugins, depending on the track and the number of
opponents nearby. For example, Boonta Training Course runs at about 40 fps, and Spice Mine Run at about 30 fps on
average, with drops to about 20–25 fps in the open mine section.

- The graphics settings are tuned for the Vita. Changing them in the game's options menu may cost performance.
- Some screens outside the race run slower than the race: the vehicle selection runs at about 23 fps, and switching
  screens in Watto's shop takes about 3 seconds.

## Known issues

- At the start of a race, the energy binder between the engines can show parts of the scenery behind it for a moment.
- The first time the hangar opens, a small broken model can appear in the background. It is gone after leaving the screen.
- In the hangar, the large creature behind the pod can have a wrong texture on its head and a missing neck.
- After most scene changes, including the start of a race, parts of the 3D scene are missing for a second or two until
  everything is loaded.
- A 3D frame can flash briefly just before the intro videos.
- At the end of a race, the track can disappear for a moment before the menu appears.
- The winner ceremony cannot be skipped, and it pauses for a while before the menu appears.
- The shadows of pods have shown wrong shapes in some test versions. Please report it if you see it.
- Multiplayer is not supported.

## What's next

The game is playable from start to finish. Work goes on to make it faster and fix the remaining graphics bugs, roughly
in this order and without dates:

- **Speed in races:** translate more of the game code to native ARM code, so that the heavier tracks also hold 30 fps,
  and in the end replace the Unicorn emulator completely.
- **Screens outside races:** a faster vehicle selection, Watto's shop and results screen.
- **Loading:** shorter loading times, for example by loading the race while the planet video plays.
- **Graphics:** the known issues above, models with small missing parts in the hangar, and scenes that take a second to
  build up after a change.

## Reporting bugs

Please [open an issue](https://github.com/bytesilence/sw-racer-vita/issues) and attach the newest log from
`ux0:data/SW_RACER/logs/`. Say what you did, on which track and with which vehicle, and which Vita model and plugins
you use. A photo or screenshot helps for graphics bugs.

For a detailed log, create an empty file `ux0:data/SW_RACER/log-full.txt` before starting the game. It applies to the
next start only (the game deletes the file).

## How it works

This is not a source port. The port runs the unmodified x86 executable of the PC version on the Vita's ARM CPU in
three ways:
- **Static recompilation:** most of the game code runs as ARM code, translated ahead of time from the x86 instructions.
  This covers the race logic, 3D scene, HUD and menus. The translated code still mimics the x86 CPU: registers, flags and
  memory accesses.
- **Emulation:** everything that is not translated runs in an x86 emulator (Unicorn). That is mainly start-up, loading,
  parts of the menus and rare code paths.
- **Rewritten hot paths:** the most expensive work is rewritten natively for the Vita. This covers transforms, lighting,
  clipping, collision and drawing of pods and track. Each path was compared with the original on the Vita and falls back
  to it on any difference.

Around that:
- **Windows, DirectDraw, Direct3D and DirectSound:** reimplemented for the Vita, with rendering through vitaGL.
- **Widescreen:** a wider field of view for the 16:9 screen, with the HUD moved to the screen edges.
- **CPU cores:** game logic, 3D scene, rendering and helper work run on separate cores.

## Credits

- [SW_RACER_RE](https://github.com/tim-tim707/SW_RACER_RE): reverse engineering of the game, used as the reference for
  names and addresses.
- [pcrecomp](https://github.com/sp00nznet/pcrecomp): the x86 lifter that the static recompilation is built on.
- [VitaSDK](https://vitasdk.org): toolchain and libraries for the PS Vita, including zlib.
- [vitaGL](https://github.com/Rinnegatamante/vitaGL), [vitaShaRK](https://github.com/Rinnegatamante/vitaShaRK) and
  math-neon: OpenGL, runtime shader compilation and math for the Vita.
- [Unicorn Engine](https://www.unicorn-engine.org): CPU emulator for the parts of the game code that are not translated.
- PSVshell, CapUnlocker and the Vita homebrew community.
- Written with the AI coding assistants OpenAI Codex and Claude (Anthropic), see the note at the top.

## License

The port's own code is licensed under the **GNU General Public License, version 2 or (at your option) any later
version** (GPL-2.0-or-later). See [LICENSE](LICENSE).

- The patch to Unicorn (`vita/unicorn-test/unicorn-vita.patch`) belongs to Unicorn and is under its license (GPL-2.0).
- The icon and pictures in `release/artwork/` are original artwork of this project, drawn in code without any game or
  Star Wars material, and are under the same license as the code.
- The libraries the VPK uses have their own licenses, see [THIRD_PARTY.md](THIRD_PARTY.md).
- The code, tables and images that the build script creates from your copy of the game are not covered by this license.
  They stay on your PC and in your VPK. Do not distribute them.

*Star Wars* and *Star Wars Episode I: Racer* are trademarks of Lucasfilm Ltd. This project is not affiliated with or
endorsed by Lucasfilm, Disney, LucasArts, Aspyr or GOG. It contains no game data. You need your own legally purchased
copy of the game.
