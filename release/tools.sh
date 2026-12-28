# Shared by release/build_vpk.sh and release/build_all.sh (sourced, not run on its own).
#
# The caller sets repo (the source folder), docker (the Docker command, for example "docker" or "sudo docker") and the
# functions say and fail.

# The VitaSDK image that builds the VPK and carries the tools. Change it only together with a new release: the branch
# profiles in release/profile only match the code this toolchain builds.
vitasdk_image=vitasdk/vitasdk@sha256:6748dde0c6d455c398f028736afe41085cd3b951672ec73e167acb9b8d5d7813

# The game build this port supports: GOG build 51219387389185305, offline installer "1.0 hotfix3 (20791)".
exe_md5=e1fcf50c8de2dbef70e6ad8e09371322

# ensure_tools_image: build the tools image (release/tools.Dockerfile) unless it exists, and set tools_image to its name.
# The tag is a checksum of the Dockerfile, release/requirements.txt and the base image, so a change builds it again.
ensure_tools_image() {
    _sum=$( (cat "$repo/release/tools.Dockerfile" "$repo/release/requirements.txt"; printf '%s\n' "$vitasdk_image") \
        | cksum | cut -d' ' -f1)
    tools_image=sw-racer-vita-tools:$_sum
    $docker image inspect "$tools_image" >/dev/null 2>&1 && return 0
    say "Preparing the tools image (once, a few minutes, needs the internet)"
    $docker image inspect "$vitasdk_image" >/dev/null 2>&1 || $docker pull "$vitasdk_image" \
        || fail "could not download the VitaSDK image $vitasdk_image"
    (cd "$repo/release" && tar -cf - tools.Dockerfile requirements.txt) \
        | $docker build --build-arg VITASDK_IMAGE="$vitasdk_image" -f tools.Dockerfile -t "$tools_image" - \
        || fail "could not build the tools image (see the messages above)"
}

# run_tools NETWORK FOLDER [PATH | PATH:ro ...] -- COMMAND [ARGUMENT ...]
# Runs COMMAND in the tools image, as your user, in FOLDER. Every PATH is mounted at the same path inside the container,
# so paths need no translation; PATH:ro mounts it read-only. NETWORK is none, or bridge for downloads.
run_tools() {
    _net=$1
    _dir=$2
    shift 2
    _left=$#
    _command=0
    # Consume the arguments from the front and append the docker options at the end: mounts first, then the image and
    # the command.
    while [ "$_left" -gt 0 ]; do
        _arg=$1
        shift
        _left=$((_left - 1))
        if [ "$_command" = 1 ]; then
            set -- "$@" "$_arg"
        elif [ "$_arg" = -- ]; then
            _command=1
            set -- "$@" "$tools_image"
        else
            case $_arg in
                *:ro) _path=${_arg%:ro}; set -- "$@" -v "$_path:$_path:ro" ;;
                *) set -- "$@" -v "$_arg:$_arg" ;;
            esac
        fi
    done
    $docker run --rm --network "$_net" --user "$(id -u):$(id -g)" -w "$_dir" "$@"
}

# check_mountable PATH ...: Docker mounts cannot contain a colon.
check_mountable() {
    for _path in "$@"; do
        case $_path in
            *:*) fail "Docker cannot use the path \"$_path\" because it contains a colon. Move or rename it." ;;
        esac
    done
}
