#!/bin/sh
# Build the PS Vita VPK of the Star Wars Episode I: Racer port from your own copy of the game (GOG, English).
#
#   release/build_vpk.sh "PATH/TO/STAR WARS Racer" [WORK_FOLDER]
#
# The port contains code that is translated from the game's executable, and images made from the game's artwork. None of
# that is in this repository: this script creates it from your own installation, then builds the VPK in the VitaSDK Docker
# image. Nothing from your game is uploaded anywhere.
#
# Needs: Docker with at least 4 GB of memory (8 GB is faster) and about 6 GB of free disk space. Network access is needed once, for the
# pinned dependencies and the Docker images. All tools run in Docker: a small tools image on top of the VitaSDK image
# (release/tools.Dockerfile) brings Python with the pinned packages, git and patch.
# The easiest way is release/build_all.sh: it also checks or installs Docker, finds your game and prepares the game data.
# Environment:
#   JOBS     parallel compile jobs (default: one per GB of Docker memory, at most one per CPU; fewer if Docker runs
#            out of memory)
#   DOCKER   the Docker command (default docker, for example "sudo docker")
#   TOOLS    docker (default) or host: run the tools on this PC instead of in Docker. Needs git, patch and Python 3.9+
#            with the packages in release/requirements.txt.
#   PYTHON   with TOOLS=host: the Python to use (default python3)
#   GENERATE_ONLY=1  stop after translating the code (to compare the generated code)
set -eu

repo=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
game=${1:?usage: release/build_vpk.sh "PATH/TO/STAR WARS Racer" [WORK_FOLDER]}
work=${2:-$repo/build/vpk}
docker=${DOCKER:-docker}
tools=${TOOLS:-docker}
python=${PYTHON:-python3}

# What this release is built from. Change nothing here unless you know why: the branch profiles in release/profile only
# match the code these exact versions generate. The VitaSDK image is pinned in release/tools.sh.
release_name=0.9.0-beta.4
package_version=00.93
pcrecomp_url=https://github.com/sp00nznet/pcrecomp.git
pcrecomp_commit=a67767bed6ee1085fc6614f34c80ebfc25908f72
swre_url=https://github.com/tim-tim707/SW_RACER_RE.git
swre_commit=5de496da7cfb01d6c038b7679f0b0a57cc853301
unicorn_url=https://github.com/unicorn-engine/unicorn.git
unicorn_commit=8028ec436f2d9376525352dd38ed9ed6b9f6be10

say() { printf '\n== %s\n' "$*"; }
fail() { printf 'ERROR: %s\n' "$*" >&2; exit 1; }

. "$repo/release/tools.sh"
image=$vitasdk_image

say "Checking the tools"
command -v "${docker##* }" >/dev/null 2>&1 || fail "Docker is not installed. release/build_all.sh can install it on Ubuntu \
and WSL, or see https://docs.docker.com/get-docker/"
if ! docker_error=$($docker info 2>&1 >/dev/null); then
    case $docker_error in
        *ermission*denied*) fail "your user may not use Docker yet. Run: sudo usermod -aG docker \$USER
Then log in again (WSL: close Ubuntu, run \"wsl --shutdown\" in PowerShell and open Ubuntu again), or use DOCKER=\"sudo docker\"." ;;
        *) fail "Docker is installed but not running. Start Docker and try again." ;;
    esac
fi
case $tools in
    docker) ;;
    host)
        command -v git >/dev/null || fail "git is not installed"
        command -v patch >/dev/null || fail "patch is not installed"
        "$python" -c 'import sys; sys.exit(sys.version_info < (3, 9))' 2>/dev/null \
            || fail "$python is missing or older than 3.9 (set PYTHON=...)"
        "$python" -c 'import capstone, unicorn, sys; sys.exit(capstone.__version__ != "5.0.7" or unicorn.__version__ != "2.1.4")' \
            2>/dev/null || fail "Python needs capstone 5.0.7 and unicorn 2.1.4: $python -m pip install -r release/requirements.txt"
        ;;
    *) fail "TOOLS must be docker or host" ;;
esac

test -d "$game" || fail "$game is not a folder. Give the folder of your GOG installation."
game=$(CDPATH= cd -- "$game" && pwd)
mkdir -p "$work"
work=$(CDPATH= cd -- "$work" && pwd)
check_mountable "$repo" "$work" "$game"
deps="$work/deps"
out="$work/out"
mkdir -p "$deps"

if [ -z "${JOBS:-}" ]; then
    memory=$($docker info --format '{{.MemTotal}}' 2>/dev/null || echo 0)
    cpus=$($docker info --format '{{.NCPU}}' 2>/dev/null || echo 4)
    case $memory$cpus in ''|*[!0-9]*) memory=0 cpus=4 ;; esac
    if [ "$memory" -gt 0 ]; then
        # Measured in December 2026: 8 jobs need 5.3 GiB, 4 jobs 2.9 GiB.
        jobs=$(( (memory + 536870912) / 1073741824 ))
        [ "$jobs" -ge 1 ] || jobs=1
        [ "$jobs" -le "$cpus" ] || jobs=$cpus
        if [ "$memory" -lt 3500000000 ]; then
            printf 'NOTE: Docker has only %s MB of memory, so the build uses %s jobs and takes longer. 4 GB or more is better.\n' \
                $((memory / 1048576)) "$jobs"
        fi
    else
        jobs=4
    fi
else
    jobs=$JOBS
fi
free_kb=$(df -Pk "$work" | awk 'NR == 2 {print $4}')
case $free_kb in
    ''|*[!0-9]*) ;;
    *) [ "$free_kb" -ge 6000000 ] || printf 'WARNING: only %s MB free in %s, the build needs about 6 GB.\n' $((free_kb / 1024)) "$work" ;;
esac
if grep -qi microsoft /proc/version 2>/dev/null; then
    case $work in
        /mnt/*) printf 'NOTE: the work folder is on the Windows drive (%s). The build is much faster in your Ubuntu home folder.\n' \
            "$work" ;;
    esac
fi

# tool FOLDER COMMAND [ARGUMENT ...]: run a tool without network, in the tools image or (TOOLS=host) on this PC.
# tool_online: the same with network, for the downloads.
tool() {
    if [ "$tools" = host ]; then
        (cd "$1" && shift && "$@")
    else
        _folder=$1
        shift
        run_tools none "$_folder" "$repo:ro" "$work" "$game:ro" -- "$@"
    fi
}
tool_online() {
    if [ "$tools" = host ]; then
        (cd "$1" && shift && "$@")
    else
        _folder=$1
        shift
        run_tools bridge "$_folder" "$repo:ro" "$work" "$game:ro" -- "$@"
    fi
}
if [ "$tools" = host ]; then
    py() { _folder=$1; shift; tool "$_folder" "$python" -B "$@"; }
else
    ensure_tools_image
    py() { _folder=$1; shift; tool "$_folder" python3 -B "$@"; }
fi

say "Checking your game"
exe="$game/SWEP1RCR.EXE"
test -f "$exe" || fail "$exe not found. Give the folder of your GOG installation."
found_md5=$(py "$work" -c 'import hashlib, sys; print(hashlib.md5(open(sys.argv[1], "rb").read()).hexdigest())' "$exe")
if [ "$found_md5" != "$exe_md5" ]; then
    build_id=$(py "$work" -c 'import json, os, sys
for name in sys.argv[1:]:
    if os.path.isfile(name):
        print(json.load(open(name, encoding="utf-8")).get("buildId", "unknown"))
        break
else:
    print("unknown")' "$game/goggame-1288119483.info" "$game/app/goggame-1288119483.info" 2>/dev/null || echo unknown)
    fail "$exe is not the game build this port supports (MD5 $found_md5, GOG build $build_id).
The port needs the current GOG release, build 51219387389185305 (offline installer \"1.0 hotfix3 (20791)\").
Update the game in GOG Galaxy, or download the current installer from your GOG library and install or extract it."
fi
test -f "$game/Smush.dll" || fail "$game/Smush.dll not found"

fetch() { # name url commit
    tool_online "$deps" sh -ec '
        if [ ! -d "$1/.git" ]; then
            git clone --quiet "$2" "$1"
        fi
        if [ "$(git -C "$1" rev-parse HEAD)" != "$3" ]; then
            git -C "$1" fetch --quiet origin "$3" 2>/dev/null || git -C "$1" fetch --quiet origin
            git -C "$1" -c advice.detachedHead=false checkout --quiet "$3"
        fi
        test "$(git -C "$1" rev-parse HEAD)" = "$3"' fetch "$deps/$1" "$2" "$3" || fail "$1 could not be fetched at commit $3"
}
say "Fetching the dependencies (pinned commits)"
fetch pcrecomp "$pcrecomp_url" "$pcrecomp_commit"
fetch SW_RACER_RE "$swre_url" "$swre_commit"
fetch unicorn "$unicorn_url" "$unicorn_commit"

say "Copying the port sources"
rm -rf "$work/src" "$work/livearea" "$out"
mkdir -p "$work/src" "$out"
cp -R "$repo/vita/gog-start-test" "$work/src/gog-start-test"
cp -R "$repo/vita/common" "$work/src/common"
rm -f "$work/src/gog-start-test/smush_tables.h"
# For a moment after a folder was replaced, a container can still see its old state (seen once with Docker Desktop on
# macOS, when a build ran in the folder of an earlier one). Go on when the tools see exactly these files.
stamp="$(date +%s) $$"
printf '%s\n' "$stamp" > "$out/.stamp"
list='cd "$1/src" && find . -type f -exec cksum {} + | LC_ALL=C sort | cksum'
sum=$(sh -c "$list" list "$work")
seen=0
for _try in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
    if tool "$work" sh -c "[ \"\$($list)\" = \"\$2\" ] && [ \"\$(cat \"\$1/out/.stamp\")\" = \"\$3\" ] && [ ! -e \"\$1/livearea\" ]" \
        check "$work" "$sum" "$stamp" 2>/dev/null; then
        seen=1
        break
    fi
    sleep 1
done
[ "$seen" = 1 ] || fail "the tools do not see the current files in $work. Restart Docker and run this again."

src="$work/src/gog-start-test"

say "Translating the game code from your SWEP1RCR.EXE (a few minutes)"
for routine in clip mesh_matrix collision spline_matrix; do
    py "$work" "$src/generate_matrix_recomp.py" "$exe" "$deps/pcrecomp" "$out/$routine-recomp" "$routine" >/dev/null
done
py "$work" "$src/generate_race_tick.py" "$exe" "$deps/SW_RACER_RE/src" "$repo/release/profile/race-tick-profile.txt" \
    "$deps/pcrecomp" "$out/race-flow-recomp" --flow
py "$work" "$src/generate_race_tick.py" "$exe" "$deps/SW_RACER_RE/src" "$repo/release/profile/race-tick-profile.txt" \
    "$deps/pcrecomp" "$out/race-flow-recomp" --menu-widgets
port_files=$(cd "$work/src" && ls gog-start-test/*.c gog-start-test/*.h | grep -v native_)
# The file names contain no spaces, so $port_files is split on purpose.
py "$work/src" gog-start-test/generate_native_functions.py "$exe" "$deps/SW_RACER_RE/src" "$deps/pcrecomp" \
    "$out/native-gen" $port_files
py "$work" "$src/generate_frame_gap.py" "$exe" "$deps/SW_RACER_RE/src" "$deps/pcrecomp" "$out/native-gen"
py "$work" "$src/generate_smush_tables.py" "$game/Smush.dll" "$out/native-gen"
cp -R "$repo/release/profile/arm-profile-data" "$out/arm-profile-data"
if [ "${GENERATE_ONLY:-}" = 1 ]; then
    say "Stopped after translating the code (GENERATE_ONLY=1): $out"
    exit 0
fi

say "Creating the LiveArea images from your game's artwork (a few minutes)"
if py "$work" "$repo/release/make_livearea.py" "$game" "$work/livearea" "$release_name" "$exe" >/dev/null; then
    cp -R "$work/livearea/sce_sys/." "$src/sce_sys/"
else
    printf 'WARNING: no LiveArea images (see the message above). The VPK works without them.\n'
fi

say "Preparing Unicorn with the Vita patch"
mkdir -p "$out/source"
tool "$work" sh -ec 'git -C "$1" archive "$2" | tar -x -C "$3"
    patch -s -p1 -d "$3" -i "$4"' prepare "$deps/unicorn" "$unicorn_commit" "$out/source" \
    "$repo/vita/unicorn-test/unicorn-vita.patch"

say "Building in the VitaSDK Docker image with $jobs jobs (10-60 minutes, depending on your PC)"
printf 'Lines with "warning" are normal here.\n'
$docker image inspect "$image" >/dev/null 2>&1 || $docker pull "$image"
$docker run --rm --network none --user "$(id -u):$(id -g)" \
    -v "$work/src/gog-start-test:/src:ro" -v "$work/src/common:/common:ro" -v "$out:/out" \
    "$image" bash -ec "
        cmake -S /out/source -B /out/unicorn -G 'Unix Makefiles' -DCMAKE_BUILD_TYPE=Release \
            -DCMAKE_TOOLCHAIN_FILE=\$VITASDK/share/vita.toolchain.cmake \
            -DBUILD_SHARED_LIBS=OFF -DUNICORN_ARCH=x86 -DUNICORN_BUILD_TESTS=OFF -DUNICORN_INSTALL=OFF >/dev/null
        cmake --build /out/unicorn --parallel $jobs >/dev/null
        cmake -S /src -B /out/gog-race-play-flow -C /src/release_options.cmake \
            -DCMAKE_TOOLCHAIN_FILE=\$VITASDK/share/vita.toolchain.cmake -DVITA_GOG_NATIVE_DIR=/out/native-gen \
            -DVITA_GOG_PLAY_VERSION=$package_version -DVITA_GOG_RELEASE=ON -DVITA_GOG_RELEASE_NAME=$release_name
        cmake --build /out/gog-race-play-flow --parallel $jobs"

vpk="$work/SW-Racer-Vita-$release_name.vpk"
cp "$out/gog-race-play-flow/vita-gog-start-test.vpk" "$vpk"
# build_all.sh goes on with the game data and names the finished folder itself.
if [ -z "${SW_RACER_BUILD_ALL:-}" ]; then
    say "Done"
    printf 'VPK: %s\n' "$vpk"
    if command -v wslpath >/dev/null 2>&1; then
        printf 'In Windows: %s\n' "$(wslpath -w "$vpk" 2>/dev/null || echo "$vpk")"
    fi
    printf 'Install it with VitaShell and copy the game data (prepare_game_data.py) to ux0:data/SW_RACER,\n'
    printf 'or use release/build_all.sh, which prepares everything in one folder.\n'
    printf 'This VPK contains code and images made from your copy of the game. Do not share it.\n'
fi
