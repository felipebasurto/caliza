#!/usr/bin/env bash
# Build the PS4 package in a native arm64 Linux container on Apple Silicon, cross-compiling x86_64 Orbis objects.
set -euo pipefail
# Ship one app. Lab requests require a separately paired key.
export CALIZA_LAB="${CALIZA_LAB:-1}"
here="$(cd "$(dirname "$0")" && pwd)"
repo="$(cd "$here/.." && pwd)"
mode="${1:-package}"
if [ "$#" -gt 1 ]; then
    echo "usage: bash ps4/build-ps4-mac-arm64.sh [imports|package|upload|shad-test|shad-game]" >&2
    exit 2
fi

image="${CALIZA_PS4_ARM64_IMAGE:-caliza-ps4-arm64-build:latest}"
toolchain="${CALIZA_PS4_TOOLCHAIN:-$HOME/ps4-build-work/ps4-toolchain}"
build_volume="${CALIZA_PS4_BUILD_VOLUME:-caliza-ps4-build-arm64}"
ccache_volume="${CALIZA_PS4_CCACHE_VOLUME:-caliza-ps4-ccache}"
host_out="${CALIZA_PS4_HOST_OUT:-$HOME/ps4-build-work/caliza-arm64-out}"
if [ "${CALIZA_LAB:-0}" = 1 ]; then
    build_volume="${CALIZA_PS4_BUILD_VOLUME:-caliza-lab-arm64}"
    host_out="${CALIZA_PS4_HOST_OUT:-$HOME/ps4-build-work/caliza-lab-out}"
fi
if [ "$mode" = shad-test ] || [ "$mode" = shad-game ]; then
    export CALIZA_LAB=1
    build_volume="${CALIZA_PS4_BUILD_VOLUME:-caliza-$mode-arm64}"
    host_out="${CALIZA_PS4_HOST_OUT:-$HOME/ps4-build-work/caliza-$mode}"
fi

if ! docker image inspect "$image" >/dev/null 2>&1; then
    echo "[mac-arm64] building image $image"
    docker build --platform linux/arm64 -t "$image" -f "$here/Dockerfile.arm64" "$here"
fi
if [ ! -f "$toolchain/.complete" ]; then
    CALIZA_PS4_TOOLCHAIN="$toolchain" bash "$here/export-minimal-toolchain.sh"
fi
docker volume create "$build_volume" >/dev/null
docker volume create "$ccache_volume" >/dev/null
mkdir -p "$host_out"

run_args=(--rm --platform linux/arm64
    -v "$repo:/src"
    -v "$toolchain:/toolchain:ro"
    -v "$build_volume:/build"
    -v "$ccache_volume:/ccache"
    -v "$host_out:/out"
    -e CALIZA_PS4_BUILD=/build
    -e CCACHE_DIR=/ccache
    -e CALIZA_PS4_PKG_DIR=/out)

if [ -z "${CALIZA_BUILD_COMMIT:-}" ]; then
    CALIZA_BUILD_COMMIT="$(git -C "$repo" rev-parse HEAD 2>/dev/null || true)"
fi
if [ -n "${PGS_SRC:-}" ]; then
    pgs_src_real="$(python3 -c 'import os,sys; print(os.path.realpath(sys.argv[1]))' "$PGS_SRC")"
    run_args+=(-v "$pgs_src_real:/pgs-src:ro" -e PGS_SRC=/pgs-src)
    if [ -z "${CALIZA_PGS_COMMIT:-}" ]; then
        CALIZA_PGS_COMMIT="$(git -C "$pgs_src_real" rev-parse HEAD 2>/dev/null || true)"
    fi
    pgs_dirty="$(git -C "$pgs_src_real" status --porcelain 2>/dev/null | shasum -a 256 | awk '{print $1}')"
    CALIZA_PGS_STAMP="${CALIZA_PGS_COMMIT:-unknown}:${pgs_dirty}"
    run_args+=(-e "CALIZA_PGS_STAMP=$CALIZA_PGS_STAMP")
fi
if [ -n "${PS4_MESA_BUILD:-}" ]; then
    mesa_build_real="$(python3 -c 'import os,sys; print(os.path.realpath(sys.argv[1]))' "$PS4_MESA_BUILD")"
    run_args+=(-v "$mesa_build_real:/mesa-build:ro" -e PS4_MESA_BUILD=/mesa-build)
fi

for var in CALIZA_LAB JOBS LTO NARROW ORBIS_ORDER USE_CCACHE PS4_NATIVE_LLD CALIZA_PS4_VERSION SFO_ATTRIBUTE SOURCE_DATE_EPOCH CALIZA_BUILD_COMMIT CALIZA_PGS_COMMIT REBUILD_PGS; do
    if [ -n "${!var+x}" ]; then
        run_args+=(-e "$var=${!var}")
    fi
done

if [ -f "$repo/.git" ]; then
    gitdir="$(sed -n 's/^gitdir: //p' "$repo/.git" | head -1)"
    if [ -n "$gitdir" ]; then
        gitdir="$(python3 -c 'import os,sys; print(os.path.realpath(os.path.join(sys.argv[1], sys.argv[2])))' "$repo" "$gitdir")"
        common="$(cat "$gitdir/commondir" 2>/dev/null || true)"
        if [ -n "$common" ]; then
            common="$(python3 -c 'import os,sys; print(os.path.realpath(os.path.join(sys.argv[1], sys.argv[2])))' "$gitdir" "$common")"
            run_args+=(-v "$common:$common:ro")
        fi
    fi
fi

inner='set -euo pipefail
mkdir -p /opt/pacbrew/ps4 /root /lib64
ln -sfn /toolchain/opt/pacbrew/ps4/openorbis /opt/pacbrew/ps4/openorbis
ln -sfn /toolchain/root/cemups4 /root/cemups4
ln -sfn /toolchain/root/cemups4-build /root/cemups4-build
mkdir -p /root/pcsx2ps4-build
ln -sfn /toolchain/root/pcsx2ps4-build/deps /root/pcsx2ps4-build/deps
ln -sfn /toolchain/lib/x86_64-linux-gnu /lib/x86_64-linux-gnu
ln -sfn /toolchain/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2 /lib64/ld-linux-x86-64.so.2
cd /src
if [ -n "${PGS_SRC:-}" ]; then
    prev_stamp="$(cat /build/pgs/.pgs-stamp 2>/dev/null || true)"
    if [ "${REBUILD_PGS:-0}" = 1 ] || [ ! -s /build/pgs/libs.txt ] || [ "$prev_stamp" != "${CALIZA_PGS_STAMP:-}" ]; then
        echo "[mac-arm64] rebuilding paraLLEl-GS (stamp=${CALIZA_PGS_STAMP:-none}, prev=${prev_stamp:-none})"
        PS4DEPS=/build/pgs-deps PGS_BUILD=/build/pgs bash ps4/build-pgs.sh
        printf "%s\n" "${CALIZA_PGS_STAMP:-}" > /build/pgs/.pgs-stamp
    fi
fi
exec bash ps4/build-ps4.sh "$1"
'

echo "[mac-arm64] repo=$repo"
echo "[mac-arm64] build volume=$build_volume ccache volume=$ccache_volume out=$host_out"
docker run "${run_args[@]}" "$image" bash -c "$inner" caliza-build "$mode"
