#!/bin/sh
# Build the PS Vita VPK of the Star Wars Episode I: Racer port from your own copy of the game (GOG, English).
#
#   release/build_vpk.sh "PATH/TO/STAR WARS Racer" [WORK_FOLDER]
#
# The port contains code that is translated from the game's executable, and images made from the game's artwork. None of
# that is in this repository: this script creates it from your own installation, then builds the VPK in the VitaSDK Docker
# image. Nothing from your game is uploaded anywhere.
#
# Needs: Docker, git, Python 3.9+ with the packages in release/requirements.txt, about 8 GB of memory for Docker and
# about 6 GB of free disk space. Network access is needed once, for the pinned dependencies and the Docker image.
# Environment: JOBS (parallel compile jobs, default 4; 2 if Docker runs out of memory, more with 16 GB or more),
# PYTHON (default python3).
set -eu

repo=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
game=${1:?usage: release/build_vpk.sh "PATH/TO/STAR WARS Racer" [WORK_FOLDER]}
work=${2:-$repo/build/vpk}
jobs=${JOBS:-4}
python=${PYTHON:-python3}

# What this release is built from. Change nothing here unless you know why: the branch profiles in release/profile only
# match the code these exact versions generate.
release_name=0.9.0-beta.1
package_version=00.90
image=vitasdk/vitasdk@sha256:6748dde0c6d455c398f028736afe41085cd3b951672ec73e167acb9b8d5d7813
pcrecomp_url=https://github.com/sp00nznet/pcrecomp.git
pcrecomp_commit=a67767bed6ee1085fc6614f34c80ebfc25908f72
swre_url=https://github.com/tim-tim707/SW_RACER_RE.git
swre_commit=5de496da7cfb01d6c038b7679f0b0a57cc853301
unicorn_url=https://github.com/unicorn-engine/unicorn.git
unicorn_commit=8028ec436f2d9376525352dd38ed9ed6b9f6be10
exe_md5=e1fcf50c8de2dbef70e6ad8e09371322

say() { printf '\n== %s\n' "$*"; }
fail() { printf 'ERROR: %s\n' "$*" >&2; exit 1; }

say "Checking the tools"
command -v docker >/dev/null || fail "Docker is not installed (https://docs.docker.com/get-docker/)"
docker info >/dev/null 2>&1 || fail "Docker is installed but not running. Start Docker and try again."
command -v git >/dev/null || fail "git is not installed"
"$python" -c 'import sys; sys.exit(sys.version_info < (3, 9))' 2>/dev/null || fail "$python is missing or older than 3.9 (set PYTHON=...)"
"$python" -c 'import capstone, unicorn, sys; sys.exit(capstone.__version__ != "5.0.7" or unicorn.__version__ != "2.1.4")' 2>/dev/null \
    || fail "Python needs capstone 5.0.7 and unicorn 2.1.4: $python -m pip install -r release/requirements.txt"

say "Checking your game"
exe="$game/SWEP1RCR.EXE"
test -f "$exe" || fail "$exe not found. Give the folder of your GOG installation."
found_md5=$("$python" -c 'import hashlib, sys; print(hashlib.md5(open(sys.argv[1], "rb").read()).hexdigest())' "$exe")
if [ "$found_md5" != "$exe_md5" ]; then
    build_id=$("$python" -c 'import json, sys; print(json.load(open(sys.argv[1], encoding="utf-8")).get("buildId", "unknown"))' \
        "$game/goggame-1288119483.info" 2>/dev/null \
        || "$python" -c 'import json, sys; print(json.load(open(sys.argv[1], encoding="utf-8")).get("buildId", "unknown"))' \
        "$game/app/goggame-1288119483.info" 2>/dev/null || echo unknown)
    fail "$exe is not the game build this port supports (MD5 $found_md5, GOG build $build_id).
The port needs the current GOG release, build 51219387389185305 (offline installer \"1.0 hotfix3 (20791)\").
Update the game in GOG Galaxy, or download the current installer from your GOG library and install or extract it."
fi
test -f "$game/Smush.dll" || fail "$game/Smush.dll not found"

mkdir -p "$work"
work=$(CDPATH= cd -- "$work" && pwd)
deps="$work/deps"
out="$work/out"
mkdir -p "$deps"

fetch() { # name url commit
    if [ ! -d "$deps/$1/.git" ]; then
        git clone --quiet "$2" "$deps/$1"
    fi
    if [ "$(git -C "$deps/$1" rev-parse HEAD)" != "$3" ]; then
        git -C "$deps/$1" fetch --quiet origin "$3" 2>/dev/null || git -C "$deps/$1" fetch --quiet origin
        git -C "$deps/$1" -c advice.detachedHead=false checkout --quiet "$3"
    fi
    test "$(git -C "$deps/$1" rev-parse HEAD)" = "$3" || fail "$1 is not at commit $3"
}
say "Fetching the dependencies (pinned commits)"
fetch pcrecomp "$pcrecomp_url" "$pcrecomp_commit"
fetch SW_RACER_RE "$swre_url" "$swre_commit"
fetch unicorn "$unicorn_url" "$unicorn_commit"

say "Copying the port sources"
rm -rf "$work/src" "$out"
mkdir -p "$work/src" "$out"
cp -R "$repo/vita/gog-start-test" "$work/src/gog-start-test"
cp -R "$repo/vita/common" "$work/src/common"
rm -f "$work/src/gog-start-test/smush_tables.h"

src="$work/src/gog-start-test"
run_python() { PYTHONDONTWRITEBYTECODE=1 "$python" -B "$@"; }

say "Translating the game code from your SWEP1RCR.EXE (a few minutes)"
for routine in clip light mesh_matrix collision pod_contact spline_matrix race_rotation; do
    run_python "$src/generate_matrix_recomp.py" "$exe" "$deps/pcrecomp" "$out/$routine-recomp" "$routine" >/dev/null
done
run_python "$src/generate_race_tick.py" "$exe" "$deps/SW_RACER_RE/src" "$repo/release/profile/race-tick-profile.txt" \
    "$deps/pcrecomp" "$out/race-flow-recomp" --flow
run_python "$src/generate_race_tick.py" "$exe" "$deps/SW_RACER_RE/src" "$repo/release/profile/race-tick-profile.txt" \
    "$deps/pcrecomp" "$out/race-flow-recomp" --menu-widgets
(cd "$work/src" && run_python gog-start-test/generate_native_functions.py "$exe" "$deps/SW_RACER_RE/src" "$deps/pcrecomp" \
    "$out/native-gen" $(ls gog-start-test/*.c gog-start-test/*.h | grep -v native_))
run_python "$src/generate_smush_tables.py" "$game/Smush.dll" "$out/native-gen"
cp -R "$repo/release/profile/arm-profile-data" "$out/arm-profile-data"

say "Creating the LiveArea images from your game's artwork (a few minutes)"
if run_python "$repo/release/make_livearea.py" "$game" "$work/livearea" >/dev/null; then
    cp -R "$work/livearea/sce_sys/." "$src/sce_sys/"
else
    printf 'WARNING: no LiveArea images (see the message above). The VPK works without them.\n'
fi

say "Preparing Unicorn with the Vita patch"
mkdir -p "$out/source"
git -C "$deps/unicorn" archive "$unicorn_commit" | tar -x -C "$out/source"
patch -s -p1 -d "$out/source" -i "$repo/vita/unicorn-test/unicorn-vita.patch"

say "Building in the VitaSDK Docker image with $jobs jobs (30-90 minutes, depending on your PC)"
docker image inspect "$image" >/dev/null 2>&1 || docker pull "$image"
docker run --rm --network none --user "$(id -u):$(id -g)" \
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
say "Done"
printf 'VPK: %s\n' "$vpk"
if command -v wslpath >/dev/null 2>&1; then
    printf 'In Windows: %s\n' "$(wslpath -w "$vpk" 2>/dev/null || echo "$vpk")"
fi
printf 'Install it with VitaShell and copy the game data (prepare_game_data.py) to ux0:data/SW_RACER.\n'
printf 'This VPK contains code and images made from your copy of the game. Do not share it.\n'
