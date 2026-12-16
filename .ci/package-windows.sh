#!/bin/sh -eu
# Cross-compile the Windows client and server packages for one architecture,
# with FFmpeg and OpenAL Soft statically linked, for Ogg music, cinematics and the
# OpenAL sound engine. The first argument
# is win32 or win64, the second the output directory. Run from the repository
# root with full git history, on a system with MinGW-w64.

arch=$1
out=$(realpath -m "$2")

case $arch in
win32) triplet=i686-w64-mingw32 ; cpu=x86 ; suffix=32 ;;
win64) triplet=x86_64-w64-mingw32 ; cpu=x86_64 ; suffix= ;;
*) echo "unknown architecture: $arch" >&2 ; exit 2 ;;
esac

src=$(pwd)
ver=$(python3 version.py)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

.ci/build-ffmpeg.sh "$arch" "$tmp/ffmpeg-prefix"

export PKG_CONFIG_SYSROOT_DIR="$tmp/ffmpeg-prefix"
export PKG_CONFIG_LIBDIR="$PKG_CONFIG_SYSROOT_DIR/lib/pkgconfig"

cd "$src"
.ci/build-openal-windows.sh "$triplet" "$tmp/openal-prefix"

meson setup "$tmp/build" --cross-file ".ci/$triplet.txt" \
    --auto-features=enabled --fatal-meson-warnings -Dwerror=true \
    -Dwrap_mode=forcefallback -Dpacketdup-hack=true -Dvariable-fps=true \
    -Dqal-hard-linked=true -Dqal-static-prefix="$tmp/openal-prefix" \
    -Dgame-build-options=optimization=s,b_lto=true \
    -Dsdl2=disabled -Dwayland=disabled -Dx11=disabled
meson compile -C "$tmp/build"

cd "$tmp/build"
"$triplet-strip" q2pro.exe q2proded.exe "game$cpu.dll"
mkdir -p "$out" baseq2
cp "$src/src/client/ui/q2pro.menu" baseq2/
# Package defaults, run by the engine right after the game's default.cfg.
(cd "$src/data/baseq2" && zip -q -X -9 "$OLDPWD/baseq2/q2pro.pkz" q2pro-defaults.cfg materials/rt_reflections.mat)
mv "game$cpu.dll" baseq2/
if [ -n "$suffix" ]; then
    mv q2pro.exe "q2pro$suffix.exe"
    mv q2proded.exe "q2proded$suffix.exe"
fi

sed -e "s/##VER##/$ver/" -e "s/##DATE##/$(date -R)/" \
    "$src/.ci/readme-template.txt" > README
(cd "$src" && .ci/third-party-licenses.sh "$tmp/build/THIRD-PARTY")
unix2dos -k -n "$src/LICENSE" LICENSE.txt README README.txt \
    "$src/doc/client.asciidoc" MANUAL.txt \
    THIRD-PARTY THIRD-PARTY-LICENSES.txt \
    "$tmp/ffmpeg-prefix/LICENSE-FFmpeg.txt" LICENSE-FFmpeg.txt
zip -9 "$out/q2pro-$ver-$arch-client.zip" "q2pro$suffix.exe" LICENSE.txt \
    THIRD-PARTY-LICENSES.txt LICENSE-FFmpeg.txt MANUAL.txt README.txt \
    baseq2/q2pro.menu baseq2/q2pro.pkz "baseq2/game$cpu.dll"

unix2dos -k -n "$src/doc/server.asciidoc" MANUAL.txt
zip -9 "$out/q2pro-$ver-$arch-server.zip" "q2proded$suffix.exe" LICENSE.txt \
    THIRD-PARTY-LICENSES.txt MANUAL.txt README.txt
