# Star Wars Episode I: Racer for PS Vita

An unofficial PS Vita port of the Windows version of *Star Wars Episode I: Racer* (1999). It runs the original game from
your own copy, in full widescreen (960 × 544), with the full draw distance of the PC version. Races usually run at
48–58 fps.

> **Beta (0.9.0-beta.4).** All tracks and tournaments can be played in single player. Some menu screens are still
> slow and a few graphics bugs are known. Bug reports are welcome.

> **Made with AI.** The code, the tools and this README were written with AI coding assistants: first OpenAI Codex,
> then Claude by Anthropic. The maintainer directed the work, decided what goes in and tested it on real PS Vita
> hardware throughout.

**No game files and no ready-made VPK are included.** One command builds the VPK from your own copy of the game (GOG
version).

[What's new](#whats-new-in-090-beta4) · [Requirements](#requirements) · [Building](#building-the-vpk) ·
[Installation](#installation-on-the-vita) · [Updating](#updating) · [Controls](#controls) ·
[Known issues](#known-issues) · [Milestones](#milestones) · [Reporting bugs](#reporting-bugs) ·
[How it works](#how-it-works) · [License](#license)

## What's new in 0.9.0-beta.4

- **Much faster races.** Sky, moving parts of the tracks, engine flames, smoke and the checks against ground and walls now
  run as native code. On all 25 tracks, 95 % of the frames are at 39 fps or better:

  | PS Vita 1000 at 500 MHz, one lap | beta.2 average | beta.4 average | beta.4, 95 % of the frames at least |
  |---|---|---|---|
  | Boonta Training Course | 42 fps | 58 fps | 51 fps |
  | Spice Mine Run | 35 fps | 51 fps | 39 fps |
  | Dethro's Revenge | not measured | 54 fps | 47 fps |
  | Abyss | not measured | 51 fps | 45 fps |

- **Less stutter** at the start of a race and during the camera flight before it.
- **Your pod looks right:** the engines and their glow (Neva Kee, Sebulba), dark parts that were beige on newly unlocked
  pods, and most pods no longer shine in dark tunnels. Your opponents no longer take on the light of your pod.
- **Tracks look right:** the railings of rope bridges are complete, and the track no longer vanishes at the end of a race.
- **Fire Mountain Rally** no longer stops in the middle of the race.
- **Hangar and menus:** the large creature has its neck and the right texture, shadows are under the pods, *OK* and *Back*
  no longer flash.
- **The intro videos play while the game loads.** You can skip each of them, and also the winner ceremony.
- **At most 60 fps**, which keeps the menus calm.
- **Building on Windows with a double click** (see [Building](#building-the-vpk)). Updating on the PC keeps the game data
  that an earlier build prepared.
- **The version is on the start screen and in the main menu.** Please include it in bug reports.

If you still have beta.1 or beta.2, please update: beta.3 fixed a rare crash at the start of a race.

## Requirements

**On the Vita**
- HENkaku/Ensō and VitaShell. Tested on PS Vita 1000 and 2000, not on PS TV.
- `ur0:data/libshacccg.suprx`. [ShaRKBR33D](https://github.com/Rinnegatamante/ShaRKBR33D) extracts it on the Vita.
- About 550 MB free on `ux0:`.
- Recommended: [PSVshell](https://github.com/Electry/PSVshell) at the maximum clocks (500 MHz CPU, 222 MHz GPU, 222 MHz
  bus, 166 MHz XBAR). A profile is included. Without it the game runs at 444 MHz and noticeably slower.
- Recommended: CapUnlocker, for a helper thread on the fourth CPU core.

**On your PC**
- *STAR WARS Episode I Racer* from GOG, build 51219387389185305 (offline installer *1.0 hotfix3 (20791)*). Other builds
  and releases do not work.
- [Docker](https://docs.docker.com/get-docker/) with at least 4 GB of memory, 8 GB is faster.
- About 6 GB of free disk space.

## Building the VPK

The VPK contains code translated from the game's executable and images made from its artwork, so you build it yourself.
Everything runs in Docker on your PC, and nothing from your game leaves your PC.

**Windows 10 or 11.** The first time takes about an hour, most of it waiting. Plug in a laptop and leave the lid open.

1. Download `Build-on-Windows.cmd` from the
   [latest release](https://github.com/bytesilence/sw-racer-vita/releases/latest) and double-click it.
2. Windows may show a blue warning because the file is not signed: click *More info*, then *Run anyway*. It is a plain
   text file, you can read it in Notepad first.
3. Follow the questions in the window. It sets up Ubuntu and Docker, finds your game and builds everything. If it asks for
   a restart, double-click the file again afterwards.
4. When it says *Ready*, the folder with everything for the Vita opens in Explorer.

<details>
<summary><b>By hand instead</b></summary>

1. Right-click the Start button and open *Terminal (Admin)* or *Windows PowerShell (Admin)*. Type this and press Enter:
   ```
   wsl --install -d Ubuntu
   ```
   It downloads Ubuntu for a few minutes. Restart the PC if it asks for it. Do not click into the window while it works:
   a click pauses it, and Esc continues.
2. Check the version with `wsl -l -v`. If it shows 1 for Ubuntu, run these two commands. The second one can take ten
   minutes and shows almost nothing:
   ```
   wsl --update
   wsl --set-version Ubuntu 2
   ```
3. Open *Ubuntu* from the Start menu. The first time, choose a user name in small letters and a password. The password
   stays invisible while you type.
4. Copy these lines, paste them into the Ubuntu window with a right click and press Enter:
   ```sh
   git clone https://github.com/bytesilence/sw-racer-vita.git
   cd sw-racer-vita
   sh release/build_all.sh
   ```
5. The script asks to install Docker: press Enter and type your Ubuntu password. It finds the game by itself, either
   installed or as the GOG offline installer in your Downloads folder. Otherwise a window opens where you choose it.
6. Leave the window open. When it says *Ready*, the folder with everything for the Vita opens in Explorer.

</details>

**macOS:** install [Docker Desktop](https://docs.docker.com/desktop/setup/install/mac-install/), give it 8 GB of memory in
*Settings → Resources*, and download the offline installer from your GOG library to your Downloads folder. Then:
```sh
curl -L https://github.com/bytesilence/sw-racer-vita/archive/refs/heads/main.tar.gz | tar -xz
cd sw-racer-vita-main
sh release/build_all.sh
```

**Linux:** the three lines from step 4 of *By hand instead* above. On Ubuntu and Debian the script offers to install
Docker, elsewhere install it first.

You can give the script a game folder or the GOG offline installer. A Windows PC is not needed: it extracts the installer
itself (keep any `.bin` parts next to it).

**Time:** about 15 minutes on a recent Mac, 40 minutes on a ThinkPad T430 from 2012. The first build also downloads the
VitaSDK image (about 500 MB). Tested on macOS (Apple Silicon) and on Windows 10 with WSL 2.

**Result:** the folder `build/for-vita` with the VPK, the game data `SW_RACER`, the PSVshell profile and `COPY-TO-VITA.txt`.
**Options:** `--choose` opens a window to choose the game (Windows), `--with-saves` takes your PC pilots and progress
along, `--output FOLDER` writes the result somewhere else.

<details>
<summary><b>If something goes wrong</b></summary>

- *"Killed" or exit code 137*: Docker ran out of memory. Give it more, or run `JOBS=2 sh release/build_all.sh`.
- *"not the game build this port supports"*: update the game in GOG Galaxy or download the current offline installer.
- *"runs under WSL 1"* or *"Docker does not run"* in Windows: do step 2 of *By hand instead* above.
- *The PowerShell window seems to hang*: press Esc, a click into the window pauses it.
- *Docker Desktop in Windows*: turn on *Settings → Resources → WSL integration* for Ubuntu.
- *Many compiler warnings*: expected, they do not stop the build.
- Anything else: please open an issue with the log `build/vpk/build_all.log`.

</details>

<details>
<summary><b>Building step by step, without build_all.sh</b></summary>

Install Docker and add yourself to the `docker` group. In WSL, keep the source in your Ubuntu home folder, not under
`/mnt/c`.

```sh
release/build_vpk.sh "/path/to/STAR WARS Racer"                    # the VPK, in build/vpk
python3 release/prepare_game_data.py "/path/to/STAR WARS Racer"    # the game data, SW_RACER
```

To extract the offline installer yourself:
`innoextract -g -d "$PWD/STAR WARS Racer" "setup_star_warstm_episode_i_-_racertm_1.0_hotfix3_(20791).exe"`.
To run the tools on your PC instead of in Docker, set `TOOLS=host` (needs git, patch, Python 3.9 or newer and the packages
in `release/requirements.txt`). The comments at the top of the scripts explain all options.

</details>

<details>
<summary><b>Freeing the disk space again</b></summary>

The Docker images take about 5 GB and the folder `sw-racer-vita` about 1 GB. Keep them if you want to build updates.
`docker system prune -a` removes all unused images, also those of other projects. If you installed Ubuntu only for this,
`wsl --unregister Ubuntu` in PowerShell deletes it with everything in it, so copy the VPK first.

</details>

**The VPK is for your own use. Do not share it.**

## Installation on the Vita

1. Copy the folder `SW_RACER` to `ux0:data/`. USB in VitaShell is much faster than FTP. Afterwards
   `ux0:data/SW_RACER/SWEP1RCR.EXE` must exist.
2. Copy the VPK to the Vita and install it with VitaShell. The warning about extended permissions is expected.
3. Optional: set the maximum clocks in PSVshell and save a profile, or copy `PSVshell/BYTS00001` to
   `ur0:data/PSVshell/profiles/`.

If a file is missing, the game says so at start. The first start takes a few seconds longer.

## Updating

**Windows:** double-click `Build-on-Windows.cmd` again. It downloads the new version and builds it.

**By hand, or on macOS and Linux:**
```sh
cd sw-racer-vita
git pull
sh release/build_all.sh
```

Then install the new VPK over the old one. Game data and saves stay on the Vita. If you got the source with `curl`,
delete the folder `sw-racer-vita-main` first and run the three macOS commands again.

## Controls

| Race | |
|---|---|
| R / L | Accelerate / brake |
| Left stick | Steer |
| Right stick (left/right) | Tilt |
| Cross | Boost |
| Square | Slide |
| Triangle | Repair |
| Select | Camera |
| Start or Circle | Pause |

In menus, the left stick or D-pad moves, Cross confirms and Circle goes back.

Pilots, records and settings are in `ux0:data/SW_RACER/save/`. Copy this folder to back up your progress.
The game makes `ux0:data/SW_RACER/course-cache/` itself for faster loading. You can delete it at any time.

## Performance

At 500 MHz with the recommended plugins, races average 48–58 fps on all 25 tracks. On most tracks, the slowest moments are
right after the start, when all pods are close together. The vehicle selection and Watto's shop run at about 27–40 fps.
The graphics settings are tuned for the Vita, changing them in the options may cost performance.

## Known issues

- Multiplayer is not supported.
- After most scene changes, parts of the 3D scene are missing for a second or two.
- At the start of a race, the energy binder between the engines can show parts of the scenery behind it.
- The main menu stays on the screen for a moment before the cantina appears.
- On some tracks, the picture stops for about a second right after loading.

## Milestones

In this order, without dates:

1. **Graphics:** the known issues above.
2. **Faster screens outside races**, and loading the race while the planet video plays.
3. **No more emulator:** translate the rest of the game and remove Unicorn completely.
4. **Multiplayer** between two or more Vitas over the local network, once the emulator is gone.

## Reporting bugs

Please [open an issue](https://github.com/bytesilence/sw-racer-vita/issues) with the newest log from
`ux0:data/SW_RACER/logs/`, the track and vehicle, your Vita model and your plugins. A photo helps for graphics bugs. For a
detailed log, create an empty file `ux0:data/SW_RACER/log-full.txt` before the start.

## How it works

This is not a source port. The original x86 executable runs on the Vita's ARM CPU in three ways:
- **Static recompilation:** most of the game code is translated to ARM code when you build the VPK.
- **Rewritten hot paths:** the most expensive work, such as transforms, lighting, clipping, collision and drawing, is
  native code written for the Vita. Each path was compared with the original.
- **Emulation:** the rest runs in Unicorn, mainly the program start, the settings and rare code paths.

Windows, DirectDraw, Direct3D and DirectSound are reimplemented for the Vita, with rendering through vitaGL. Game logic,
3D scene, rendering and helper work run on separate CPU cores.

## Credits

[SW_RACER_RE](https://github.com/tim-tim707/SW_RACER_RE) (reverse engineering of the game),
[pcrecomp](https://github.com/sp00nznet/pcrecomp) (x86 lifter), [VitaSDK](https://vitasdk.org),
[vitaGL](https://github.com/Rinnegatamante/vitaGL) and [vitaShaRK](https://github.com/Rinnegatamante/vitaShaRK),
math-neon, [Unicorn Engine](https://www.unicorn-engine.org), PSVshell, CapUnlocker and the Vita homebrew community.
Written with OpenAI Codex and Claude (Anthropic).

## License

The port's own code and the pictures in `release/artwork/` are licensed under **GPL-2.0-or-later**, see [LICENSE](LICENSE).
The Unicorn patch is GPL-2.0. Libraries have their own licenses, see [THIRD_PARTY.md](THIRD_PARTY.md). The code, tables and
images that the build creates from your copy of the game are not covered: do not distribute them.

*Star Wars* and *Star Wars Episode I: Racer* are trademarks of Lucasfilm Ltd. This project is not affiliated with or
endorsed by Lucasfilm, Disney, LucasArts, Aspyr or GOG. It contains no game data. You need your own legally purchased copy
of the game.
