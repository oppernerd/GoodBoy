#!/usr/bin/env bash
# Package the existing CMake desktop install, not the build tree. No sudo.
set -euo pipefail
if [[ $# != 3 ]]; then
    echo "Usage: $0 SOURCE_DIRECTORY BUILD_DIRECTORY DESTINATION" >&2
    exit 2
fi
root="$(realpath "$1")"
build="$(realpath "$2")"
mkdir -p "$3"
destination="$(realpath "$3")"
version="$(sed -nE 's/^project\(GoodBoy VERSION ([0-9]+\.[0-9]+\.[0-9]+).*/\1/p' "$root/CMakeLists.txt")"
test -n "$version"
if [[ -n "${GOODBOY_RELEASE_TAG:-}" ]]; then
    if [[ ! "$GOODBOY_RELEASE_TAG" =~ ^v?([0-9]+\.[0-9]+\.[0-9]+)$ ]]; then
        echo "Invalid release tag" >&2
        exit 1
    fi
    if [[ "${BASH_REMATCH[1]}" != "$version" ]]; then
        echo "Release tag does not match CMake version $version" >&2
        exit 1
    fi
fi
arch="$(dpkg --print-architecture)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cd "$work"
stage="$work/debian/goodboy"
mkdir -p "$stage/DEBIAN"
DESTDIR="$stage" cmake --install "$build" --prefix /usr
test -x "$stage/usr/bin/GoodBoy"
# Catch accidental SDK/global SDL files in the release install.
test ! -e "$stage/usr/include/SDL3"
test -f "$stage/usr/share/licenses/GoodBoy/SDL3-LICENSE.txt"
test -f "$stage/usr/share/licenses/GoodBoy/Dear-ImGui-LICENSE.txt"
desktop-file-validate "$stage/usr/share/applications/io.github.oppernerd.goodboy.desktop"
for size in 16 32 48 64 128 256; do
    test -f "$stage/usr/share/icons/hicolor/${size}x${size}/apps/io.github.oppernerd.goodboy.png"
done
sdl="$(find "$stage/usr" -path '*/goodboy/libSDL3.so.0' -print)"
test -n "$sdl"
test -f "$sdl"
# SDL is a bundled private library, never an externally installed package
# dependency. Check the actual installed executable's runtime search path.
ldd "$stage/usr/bin/GoodBoy"
resolved_sdl="$(ldd "$stage/usr/bin/GoodBoy" | awk '$1 == "libSDL3.so.0" {print $3}')"
test -n "$resolved_sdl"
test "$(realpath "$resolved_sdl")" = "$(realpath "$sdl")"
# dpkg-shlibdeps reads the actual ELF imports, including the bundled SDL.
# Supply the private SONAME mapping and exclude the package's self-dependency.
cat > debian/control <<CONTROL
Source: goodboy
Section: games
Priority: optional
Maintainer: oppernerd

Package: goodboy
Architecture: any
Description: Game Boy and Game Boy Color emulator
CONTROL
printf '%s\n' 'libSDL3 0 goodboy' > debian/shlibs.local
dependencies="$(dpkg-shlibdeps -O -xgoodboy -Sdebian/goodboy \
    -l"$(dirname "$sdl")" -e"$stage/usr/bin/GoodBoy" -e"$(readlink -f "$sdl")" |
    sed -n 's/^shlibs:Depends=//p')"
test -n "$dependencies"
# SDL dynamically opens its desktop and audio backends; ELF dependencies
# alone do not describe them. Recommend common Ubuntu 24.04 runtime backends.
mkdir -p "$stage/DEBIAN" "$stage/usr/share/doc/goodboy"
cp "$root/README.md" "$root/goodboy.conf.example" "$stage/usr/share/doc/goodboy/"
cat > "$stage/DEBIAN/control" <<CONTROL
Package: goodboy
Version: $version
Architecture: $arch
Maintainer: oppernerd
Section: games
Priority: optional
Depends: $dependencies
Recommends: libx11-6, libxext6, libxrandr2, libxcursor1, libxi6, libxfixes3, libxkbcommon0, libxss1, libxtst6, libudev1, libusb-1.0-0, libwayland-client0, libwayland-cursor0, libwayland-egl1, libdecor-0-0, libasound2t64, libpulse0, libpipewire-0.3-0t64, libgl1, libegl1, libdrm2, libgbm1, shared-mime-info, desktop-file-utils
Homepage: https://github.com/oppernerd/goodboy
Description: Game Boy and Game Boy Color emulator
 GoodBoy supports DMG and CGB hardware revisions, link play, save states,
 rewind and interactive diagnostics.
CONTROL
package="$destination/goodboy_${version}_${arch}.deb"
dpkg-deb --build --root-owner-group "$stage" "$package"
dpkg-deb --info "$package"
dpkg-deb --contents "$package"
# Exercise the packaged executable and its private SDL from a clean
# extraction, without installing anything on the build runner.
dpkg-deb --extract "$package" "$work/extracted"
"$work/extracted/usr/bin/GoodBoy" --help > "$work/help.txt"
test -s "$work/help.txt"
(cd "$destination" && sha256sum "$(basename "$package")" > "$(basename "$package").sha256")
