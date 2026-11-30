#!/usr/bin/env bash
# Export the target-side PS4 toolchain from the amd64 build image without its amd64 LLVM/Clang host toolchain.
set -euo pipefail
image="${CALIZA_PS4_SOURCE_IMAGE:-caliza-dev-snap:latest}"
out="${CALIZA_PS4_TOOLCHAIN:-$HOME/ps4-build-work/ps4-toolchain}"

if [ -e "$out" ]; then
    if [ -f "$out/.complete" ]; then
        echo "[toolchain] reusing $out"
        exit 0
    fi
    echo "[toolchain] $out exists but is incomplete; move it away or choose CALIZA_PS4_TOOLCHAIN" >&2
    exit 1
fi

tmp="$out.tmp.$$"
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp"
echo "[toolchain] exporting from $image to $out"
docker run --rm -i --platform linux/amd64 "$image" sh -s <<'TAR' | tar -xf - -C "$tmp"
set -e
cd /
tar \
  --exclude='opt/pacbrew/ps4/openorbis/lib/libLLVM*' \
  --exclude='opt/pacbrew/ps4/openorbis/lib/libclang.a' \
  --exclude='opt/pacbrew/ps4/openorbis/lib/libclang[A-Z]*' \
  --exclude='opt/pacbrew/ps4/openorbis/lib/libclang.so*' \
  --exclude='opt/pacbrew/ps4/openorbis/lib/libclang-cpp*' \
  --exclude='opt/pacbrew/ps4/openorbis/lib/liblld*' \
  --exclude='opt/pacbrew/ps4/openorbis/lib/libLTO.so*' \
  --exclude='opt/pacbrew/ps4/openorbis/lib/libRemarks*' \
  --exclude='opt/pacbrew/ps4/openorbis/lib/clang' \
  --exclude='opt/pacbrew/ps4/openorbis/lib/cmake' \
  -cf - \
  opt/pacbrew/ps4/openorbis/cmake \
  opt/pacbrew/ps4/openorbis/include \
  opt/pacbrew/ps4/openorbis/lib \
  opt/pacbrew/ps4/openorbis/link.x \
  opt/pacbrew/ps4/openorbis/ps4vars.sh \
  opt/pacbrew/ps4/openorbis/samples/piglet \
  opt/pacbrew/ps4/openorbis/usr \
  opt/pacbrew/ps4/openorbis/bin/create-fself \
  opt/pacbrew/ps4/openorbis/bin/create-gp4 \
  opt/pacbrew/ps4/openorbis/bin/linux \
  root/cemups4 \
  root/cemups4-build/sysroot \
  root/cemups4-build/build/mesa \
  root/pcsx2ps4-build/deps/ryml \
  root/pcsx2ps4-build/deps/shaderc \
  lib64/ld-linux-x86-64.so.2 \
  lib/x86_64-linux-gnu/ld-linux-x86-64.so.2 \
  lib/x86_64-linux-gnu/libc.so.6 \
  lib/x86_64-linux-gnu/libdl.so.2 \
  lib/x86_64-linux-gnu/librt.so.1 \
  lib/x86_64-linux-gnu/libssl.so.3 \
  lib/x86_64-linux-gnu/libcrypto.so.3 \
  lib/x86_64-linux-gnu/libm.so.6 \
  lib/x86_64-linux-gnu/libgcc_s.so.1 \
  lib/x86_64-linux-gnu/libpthread.so.0 \
  lib/x86_64-linux-gnu/libstdc++.so.6 \
  lib/x86_64-linux-gnu/libstdc++.so.6.0.33
TAR

for required in \
    opt/pacbrew/ps4/openorbis/bin/create-fself \
    opt/pacbrew/ps4/openorbis/bin/linux/pkgtool/PkgTool.Core \
    opt/pacbrew/ps4/openorbis/lib/crt1.o \
    opt/pacbrew/ps4/openorbis/lib/libclang_rt.builtins-x86_64.a \
    root/cemups4/toolchain/ps4-cemu.cmake \
    root/cemups4-build/sysroot/lib/libc++.a \
    root/cemups4-build/build/mesa/src/amd/vulkan/libvulkan_radeon.a \
    root/pcsx2ps4-build/deps/ryml/src/c4/yml/parse.cpp \
    root/pcsx2ps4-build/deps/shaderc/libshaderc/include/shaderc/shaderc.h \
    lib/x86_64-linux-gnu/libc.so.6 \
    lib/x86_64-linux-gnu/libssl.so.3 \
    lib/x86_64-linux-gnu/libcrypto.so.3; do
    [ -e "$tmp/$required" ] || { echo "[toolchain] export is missing $required" >&2; exit 1; }
done

# The minimal export intentionally omits OpenOrbis' x86_64 ld.lld. Guard the compatibility probe so
# ps4-env.sh does not print a frightening but harmless ldd error for that absent file on every build.
python3 -c 'from pathlib import Path; import sys; p=Path(sys.argv[1]); s=p.read_text(); old="if ldd \"$OPENORBIS/bin/ld.lld\" | grep -q \"libxml2.so.2 => not found\"; then"; new="if [ -f \"$OPENORBIS/bin/ld.lld\" ] && ldd \"$OPENORBIS/bin/ld.lld\" 2>/dev/null | grep -q \"libxml2.so.2 => not found\"; then"; assert old in s, "ps4-env.sh ldd guard not found"; p.write_text(s.replace(old,new,1))' \
    "$tmp/root/cemups4/scripts/ps4-env.sh"

touch "$tmp/.complete"
mkdir -p "$(dirname "$out")"
mv "$tmp" "$out"
trap - EXIT
echo "[toolchain] ready: $out ($(du -sh "$out" | cut -f1))"
