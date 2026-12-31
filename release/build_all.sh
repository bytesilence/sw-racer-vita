#!/bin/sh
# One command for everything: build the VPK from your own copy of the game, prepare the game data, and put everything
# the Vita needs into one folder.
#
#   sh release/build_all.sh [GAME | --choose] [--with-saves] [--output FOLDER]
#
# GAME is the folder of your GOG installation (the one with SWEP1RCR.EXE), or the GOG offline installer
# setup_star_wars..._(20791).exe, which is then extracted for you. Without GAME the script looks in the usual places:
# the GOG entry in the Windows registry and the GOG folders on all Windows drives (under WSL), GOG Games in your home
# folder, and the offline installer in your Downloads folder. Under WSL it opens a window to choose the game if it finds
# nothing, or right away with --choose. Other builds of the game are skipped.
#
# Steps:
#   1. Docker: checks it and starts it if needed. On Ubuntu and Debian, also under WSL, it offers to install it with
#      apt (you type your password for sudo).
#   2. Game: finds your installation, or extracts the offline installer with innoextract (in Docker).
#   3. VPK: release/build_vpk.sh (10-60 minutes).
#   4. Game data: release/prepare_game_data.py (in Docker). --with-saves takes your PC pilots and progress along.
#   5. The folder build/for-vita (or --output FOLDER): the VPK, SW_RACER, the PSVshell profile and COPY-TO-VITA.txt.
#
# The log of the build is in build/vpk/build_all.log. Environment: JOBS and DOCKER as for build_vpk.sh, WORK (work
# folder, default build/vpk), YES=1 (answer yes to the questions, for example to install Docker), CHECK_ONLY=1 (stop
# after checking Docker and finding the game).
set -eu

repo=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
work=${WORK:-$repo/build/vpk}
output=$repo/build/for-vita
docker=${DOCKER:-docker}
game_arg=
choose=
saves=

say() { printf '\n== %s\n' "$*"; }
fail() { printf 'ERROR: %s\n' "$*" >&2; exit 1; }
note() { printf '%s\n' "$*"; }
# ask QUESTION: yes on Enter, y or YES=1; no without a terminal.
ask() {
    if [ "${YES:-}" = 1 ]; then
        note "$1 yes (YES=1)"
        return 0
    fi
    [ -t 0 ] || return 1
    printf '%s [Y/n] ' "$1"
    read -r answer || return 1
    case $answer in ''|[Yy]*) return 0 ;; *) return 1 ;; esac
}
is_wsl() { grep -qi microsoft /proc/version 2>/dev/null; }
# quote TEXT: TEXT in single quotes for sh -c.
quote() { printf "'%s'" "$(printf '%s' "$1" | sed "s/'/'\\\\''/g")"; }
original_args=
for _arg in "$@"; do original_args="$original_args $(quote "$_arg")"; done

while [ $# -gt 0 ]; do
    case $1 in
        --with-saves) saves=--with-saves ;;
        --choose) choose=1 ;;
        --output) [ $# -ge 2 ] || fail "--output needs a folder"; output=$2; shift ;;
        --output=*) output=${1#--output=} ;;
        -h|--help) sed -n '2,23p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        -*) fail "unknown option $1 (see: sh release/build_all.sh --help)" ;;
        *) [ -z "$game_arg" ] || fail "give only one game folder or installer"; game_arg=$1 ;;
    esac
    shift
done

. "$repo/release/tools.sh"

# Docker needs WSL 2. "wsl --install" can set up version 1 when Windows has no WSL 2 kernel yet. The kernel of version 1
# is called 4.4.0-19041-Microsoft, the one of version 2 6.18.40.1-microsoft-standard-WSL2.
case $(uname -r) in
    *-Microsoft)
        fail "this Ubuntu runs under WSL 1, but Docker needs WSL 2. Close this window and run these two commands in
PowerShell as administrator:
  wsl --update
  wsl --set-version ${WSL_DISTRO_NAME:-Ubuntu} 2
The second one can take ten minutes and shows almost nothing while it works. Then open Ubuntu and run this again." ;;
esac

# 1. Docker -------------------------------------------------------------------------------------------------------------
say "Checking Docker"
os=$(uname -s)
if ! command -v docker >/dev/null 2>&1; then
    if is_wsl && [ -e "/mnt/c/Program Files/Docker/Docker/Docker Desktop.exe" ]; then
        fail "Docker Desktop is installed in Windows, but not available in this Ubuntu. Open Docker Desktop, turn on
Settings > Resources > WSL integration for Ubuntu, then run this again."
    elif [ "$os" = Linux ] && command -v apt-get >/dev/null 2>&1; then
        note "Docker is not installed. This script can install it now with apt (the packages docker.io and docker-buildx)."
        [ "$(id -u)" = 0 ] || note "sudo asks for your password."
        ask "Install Docker now?" || fail "Docker is needed. Install it and run this again."
        sudo apt-get update
        sudo DEBIAN_FRONTEND=noninteractive apt-get install -y docker.io docker-buildx \
            || sudo DEBIAN_FRONTEND=noninteractive apt-get install -y docker.io \
            || fail "could not install Docker with apt (see the messages above)"
    elif [ "$os" = Darwin ]; then
        fail "Docker is not installed. Install Docker Desktop (https://docs.docker.com/desktop/setup/install/mac-install/),
give it 8 GB of memory in Settings > Resources, start it and run this again."
    else
        fail "Docker is not installed. Install it (https://docs.docker.com/engine/install/) and run this again."
    fi
fi

docker_state() { # ok, denied or down
    if _err=$($docker info 2>&1 >/dev/null); then
        echo ok
    else
        case $_err in *ermission*denied*) echo denied ;; *) echo down ;; esac
    fi
}
state=$(docker_state)
if [ "$state" = down ]; then
    if [ "$os" = Darwin ]; then
        note "Starting Docker Desktop and waiting for it (up to 3 minutes)."
        open -a Docker 2>/dev/null || true
    elif [ "$os" = Linux ]; then
        if [ "$(id -u)" = 0 ]; then note "Starting the Docker service."
        else note "Starting the Docker service (sudo asks for your password)."; fi
        sudo systemctl start docker 2>/dev/null || sudo service docker start || true
    fi
    waited=0
    while [ "$waited" -lt 180 ]; do
        state=$(docker_state)
        [ "$state" = down ] || break
        sleep 5
        waited=$((waited + 5))
    done
fi
if [ "$state" = denied ] && [ "$os" = Linux ]; then
    if ! id -nG "$(id -un)" | tr ' ' '\n' | grep -qx docker; then
        note "Your user may not use Docker yet. Adding you to the group docker (sudo asks for your password)."
        sudo usermod -aG docker "$(id -un)" || fail "could not add you to the group docker"
    fi
    # The new group counts only after you log in again. sg starts this script once more with it right away, so that
    # the build needs no sudo (sudo would ask for the password again in the middle of the long build).
    # Ubuntu 26.04 has sg in the package util-linux-extra, which is not installed by default. Older releases have it.
    if ! command -v sg >/dev/null 2>&1 && command -v apt-get >/dev/null 2>&1; then
        note "Installing sg (package util-linux-extra)."
        sudo env DEBIAN_FRONTEND=noninteractive apt-get install -y util-linux-extra || true
    fi
    if [ -z "${SW_RACER_SG:-}" ] && sg docker -c "docker info" >/dev/null 2>&1 </dev/null; then
        note "Starting again with the group docker."
        exec sg docker -c "SW_RACER_SG=1 sh $(quote "$repo/release/build_all.sh")$original_args"
    fi
    note "This run uses \"sudo docker\" (sudo may ask for your password again). After you log in again, Docker works"
    if is_wsl; then
        note "without sudo (close Ubuntu, run \"wsl --shutdown\" in PowerShell and open Ubuntu again)."
    else
        note "without sudo (log out and in again)."
    fi
    docker="sudo docker"
    state=$(docker_state)
fi
case $state in
    ok) ;;
    denied) fail "your user may not use Docker. Run: sudo usermod -aG docker \$USER, log in again and run this again." ;;
    *) fail "Docker does not run. Start it (Docker Desktop, or: sudo systemctl start docker) and run this again." ;;
esac
note "Docker runs."
export DOCKER="$docker"

mkdir -p "$work"
work=$(CDPATH= cd -- "$work" && pwd)
check_mountable "$repo" "$work"
ensure_tools_image

# 2. Game ---------------------------------------------------------------------------------------------------------------
say "Finding your game"
found=
other_build=
file_md5() {
    if command -v md5sum >/dev/null 2>&1; then
        md5sum < "$1" | cut -d' ' -f1
    elif command -v md5 >/dev/null 2>&1; then
        md5 -q "$1"
    fi
}
consider() { # PATH: remember the first game folder with the right SWEP1RCR.EXE, or the first offline installer
    [ -z "$found" ] || return 0
    if [ -f "$1/SWEP1RCR.EXE" ]; then
        _md5=$(file_md5 "$1/SWEP1RCR.EXE")
        if [ -z "$_md5" ] || [ "$_md5" = "$exe_md5" ]; then
            found=$1
        elif [ -z "$other_build" ]; then
            other_build=$1
            note "Skipping $1: another build of the game than the port supports."
        fi
    elif [ -f "$1" ]; then
        case $1 in *.[eE][xX][eE]) found=$1 ;; esac
    fi
}
# choose_game: a Windows window to choose the installed game or the offline installer (under WSL).
choose_game() {
    command -v powershell.exe >/dev/null 2>&1 && command -v iconv >/dev/null 2>&1 || return 0
    note "A window opens now: choose SWEP1RCR.EXE in the folder of the game, or the offline installer"
    note "setup_star_wars..._(20791).exe. If you do not see it, look behind the other windows."
    _script='[Console]::OutputEncoding = New-Object System.Text.UTF8Encoding $false
Add-Type -AssemblyName System.Windows.Forms
$owner = New-Object System.Windows.Forms.Form
$owner.TopMost = $true
$dialog = New-Object System.Windows.Forms.OpenFileDialog
$dialog.Title = "Choose SWEP1RCR.EXE or the GOG offline installer of STAR WARS Racer"
$dialog.Filter = "Game or GOG installer|SWEP1RCR.EXE;setup_star_wars*.exe|All programs|*.exe"
if ($dialog.ShowDialog($owner) -eq "OK") { [Console]::Out.Write($dialog.FileName) }'
    # Encoded, so that no quotes get lost on the way to Windows.
    _script=$(printf '%s' "$_script" | iconv -t UTF-16LE | base64 | tr -d '\n')
    _chosen=$(cd /mnt/c && powershell.exe -NoProfile -STA -EncodedCommand "$_script" 2>/dev/null </dev/null | tr -d '\r' || true)
    [ -n "$_chosen" ] || return 0
    _chosen=$(wslpath -u "$_chosen" 2>/dev/null || true)
    case $_chosen in
        */[sS][wW][eE][pP]1[rR][cC][rR].[eE][xX][eE]) consider "$(dirname -- "$_chosen")" ;;
        ?*) consider "$_chosen" ;;
    esac
}
if [ -n "$game_arg" ]; then
    [ -e "$game_arg" ] || fail "$game_arg does not exist"
    if [ -d "$game_arg" ] && [ ! -f "$game_arg/SWEP1RCR.EXE" ]; then
        fail "$game_arg has no SWEP1RCR.EXE. Give the folder of your GOG installation or the offline installer."
    fi
    found=$game_arg
elif [ -n "$choose" ]; then
    is_wsl || fail "--choose works only in Windows (WSL). Give the folder of the game or the offline installer instead."
    choose_game
    [ -n "$found" ] || [ -n "$other_build" ] || fail "no game chosen"
else
    windows_home=
    if is_wsl; then
        # Windows programs run from /mnt/c, so that they do not start in a Linux folder.
        if command -v reg.exe >/dev/null 2>&1; then
            for key in 'HKLM\SOFTWARE\WOW6432Node\GOG.com\Games\1288119483' 'HKLM\SOFTWARE\GOG.com\Games\1288119483'; do
                windows_path=$(cd /mnt/c && reg.exe query "$key" /v path 2>/dev/null | tr -d '\r' \
                    | sed -n 's/^.*REG_SZ[[:space:]]*//p' || true)
                [ -z "$windows_path" ] || consider "$(wslpath -u "$windows_path" 2>/dev/null || true)"
            done
        fi
        if command -v cmd.exe >/dev/null 2>&1; then
            windows_profile=$(cd /mnt/c && cmd.exe /c 'echo %USERPROFILE%' 2>/dev/null | tr -d '\r' || true)
            [ -z "$windows_profile" ] || windows_home=$(wslpath -u "$windows_profile" 2>/dev/null || true)
        fi
        for drive in /mnt/[a-z]; do
            consider "$drive/GOG Games/STAR WARS Racer"
            consider "$drive/Program Files (x86)/GOG Galaxy/Games/STAR WARS Racer"
            for folder in "$drive/GOG Games/"*Racer* "$drive/Program Files (x86)/GOG Galaxy/Games/"*Racer*; do
                consider "$folder"
            done
        done
    fi
    consider "$HOME/GOG Games/STAR WARS Racer"
    consider "$HOME/Games/STAR WARS Racer"
    for downloads in "$HOME/Downloads" ${windows_home:+"$windows_home/Downloads"}; do
        # The supported installer first, also one folder deeper.
        for installer in "$downloads"/setup_star_wars*racer*20791*.exe "$downloads"/*/setup_star_wars*racer*20791*.exe \
            "$downloads"/setup_star_wars*racer*.exe; do
            consider "$installer"
        done
    done
    if [ -z "$found" ] && is_wsl && [ -t 0 ]; then
        note "The game was not found."
        choose_game
    fi
    [ -n "$found" ] || [ -n "$other_build" ] || fail "your game was not found. Give its folder or the offline installer, for example:
  sh release/build_all.sh \"/mnt/c/GOG Games/STAR WARS Racer\"
  sh release/build_all.sh ~/Downloads/setup_star_warstm_episode_i_-_racertm_1.0_hotfix3_\\(20791\\).exe"
fi
[ -n "$found" ] || fail "the game in $other_build is not the build this port supports.
Update it in GOG Galaxy, or download the current offline installer \"1.0 hotfix3 (20791)\" from your GOG library to your
Downloads folder and run this again."

if [ -f "$found" ]; then
    # The offline installer: extract it into the work folder, once.
    installer_dir=$(CDPATH= cd -- "$(dirname -- "$found")" && pwd)
    installer=$installer_dir/$(basename -- "$found")
    target=$work/game
    stamp="$(basename -- "$installer") $(wc -c < "$installer" | tr -d ' ')"
    if [ -f "$target/.extracted-from" ] && [ "$(cat "$target/.extracted-from")" = "$stamp" ]; then
        note "Using the installer extracted earlier: $target"
    else
        note "Offline installer: $installer"
        say "Extracting the installer (a minute or two)"
        check_mountable "$installer_dir"
        rm -rf "$target"
        mkdir -p "$target"
        run_tools none "$target" "$installer_dir:ro" "$target" -- innoextract --silent --gog -d "$target" "$installer" \
            || fail "could not extract $installer (see the messages above)"
        printf '%s\n' "$stamp" > "$target/.extracted-from"
    fi
    exe=$(find "$target" -maxdepth 3 -name SWEP1RCR.EXE | head -n 1)
    [ -n "$exe" ] || fail "the installer contains no SWEP1RCR.EXE. Is it the installer of STAR WARS Episode I Racer?"
    game=$(dirname -- "$exe")
else
    game=$(CDPATH= cd -- "$found" && pwd)
fi
note "Game: $game"
check_mountable "$game"
if [ "${CHECK_ONLY:-}" = 1 ]; then
    say "Docker runs and the game is there (CHECK_ONLY=1, nothing built)"
    exit 0
fi

# 3. VPK ----------------------------------------------------------------------------------------------------------------
log=$work/build_all.log
: > "$log"
# logged COMMAND [ARGUMENT ...]: run it, show and log its output, and keep its exit code in status.
logged() {
    _status_file=$work/.build_all.status
    rm -f "$_status_file"
    { if "$@"; then _code=0; else _code=$?; fi; echo "$_code" > "$_status_file"; } 2>&1 | tee -a "$log"
    status=$(cat "$_status_file" 2>/dev/null || echo 1)
    rm -f "$_status_file"
}
logged env SW_RACER_BUILD_ALL=1 sh "$repo/release/build_vpk.sh" "$game" "$work"
[ "$status" = 0 ] || fail "the build stopped (exit code $status). The log is in $log"
vpk=$(ls -t "$work"/SW-Racer-Vita-*.vpk | head -n 1)

# 4. Game data ----------------------------------------------------------------------------------------------------------
say "Preparing the game data"
mkdir -p "$output"
output=$(CDPATH= cd -- "$output" && pwd)
check_mountable "$output"
# An update does not change the game data: keep what an earlier run prepared from the same game with the same tool. With
# --with-saves it is always prepared again, because your progress may have changed.
data_stamp="$(cksum < "$repo/release/prepare_game_data.py") $game"
if [ -z "$saves" ] && [ -f "$output/SW_RACER/SWEP1RCR.EXE" ] && [ "$(cat "$output/.game-data" 2>/dev/null)" = "$data_stamp" ]; then
    note "The game data is there already, from an earlier run. Nothing to do."
    note "To prepare it again, delete the folder SW_RACER in $output and start the build again."
else
    rm -f "$output/.game-data"
    # $saves is empty or one option, so it is split on purpose.
    logged run_tools none "$output" "$repo:ro" "$game:ro" "$output" -- \
        python3 -B "$repo/release/prepare_game_data.py" "$game" --output "$output" --force --part-of-build $saves
    [ "$status" = 0 ] && [ -f "$output/SW_RACER/SWEP1RCR.EXE" ] \
        || fail "the game data could not be prepared (see the messages above). The log is in $log"
    [ -n "$saves" ] || printf '%s\n' "$data_stamp" > "$output/.game-data"
fi

# 5. The folder for the Vita --------------------------------------------------------------------------------------------
# After an update the folder may still hold the VPK of the version before.
rm -f "$output"/SW-Racer-Vita-*.vpk
cp "$vpk" "$output/"
mkdir -p "$output/PSVshell"
cp "$repo/release/psvshell/BYTS00001" "$output/PSVshell/BYTS00001"
cat > "$output/COPY-TO-VITA.txt" <<EOF
Star Wars Episode I: Racer for the PS Vita, built from your own copy of the game.
Everything here is made from your game files. It is for your own use: do not share this folder or the VPK.

Updating from an earlier version? Then only step 2 is needed: install the new VPK over the old one. The game data and
your progress stay on the Vita.

1. Copy the folder SW_RACER to ux0:data/ on the Vita. In VitaShell, USB is much faster than FTP (about 2,600 files).
   Afterwards this file must exist: ux0:data/SW_RACER/SWEP1RCR.EXE
2. Copy $(basename -- "$vpk") to the Vita and install it with VitaShell.
   VitaShell warns about extended permissions. That is expected.
3. Optional: set PSVshell to the maximum clocks (500 MHz CPU, 222 MHz GPU, 222 MHz bus, 166 MHz XBAR) and save a
   profile, or copy PSVshell/BYTS00001 to ur0:data/PSVshell/profiles/ on the Vita.

The game also needs ur0:data/libshacccg.suprx on the Vita. ShaRKBR33D extracts it. More in the README of the project.
EOF

say "Ready"
note "Everything for the Vita is in: $output"
if is_wsl && command -v wslpath >/dev/null 2>&1; then
    note "In Windows: $(wslpath -w "$output" 2>/dev/null || echo "$output")"
fi
row() { printf '  %-36s %s\n' "$1" "$2"; }
row "SW_RACER/" "copy to ux0:data/"
row "$(basename -- "$vpk")" "install with VitaShell"
row "PSVshell/BYTS00001" "optional, copy to ur0:data/PSVshell/profiles/"
row "COPY-TO-VITA.txt" "these steps"
note "Updating from an earlier version? Then only install the new VPK. Game data and saves stay on the Vita."
note "Do not share the VPK or the game data: they are made from your copy of the game."
if [ -t 1 ]; then
    if is_wsl && command -v explorer.exe >/dev/null 2>&1; then
        explorer.exe "$(wslpath -w "$output")" >/dev/null 2>&1 || true
    elif [ "$os" = Darwin ]; then
        open "$output" 2>/dev/null || true
    fi
fi
