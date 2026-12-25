#!/bin/sh
# Make the package for this system in dist/. Its version is in the file VERSION.
#   Linux    hackemu_VERSION_ARCH.deb, which uses the ncurses and SDL2 of the system
#   macOS    hackemu-VERSION-macos-arm64.tar.gz
#   Windows  hackemu-VERSION-windows-x64.zip, in a shell of MSYS2 (UCRT64)
# In the last two, SDL2 is a part of hackgui; it is built from source, with cmake.
set -eu
cd "$(dirname "$0")/.."
VERSION=$(cat VERSION)
COMMIT=$(echo "${GITHUB_SHA:-$(git rev-parse HEAD)}" | cut -c1-7)
WORK=$(pwd)/build/package
EXE=
case $(uname -s) in
Linux)	SYSTEM=linux; ARCH=$(dpkg --print-architecture) ;;
Darwin)	SYSTEM=macos; ARCH=$(uname -m) ;;
MINGW*|UCRT*|MSYS*) SYSTEM=windows; ARCH=x64; EXE=.exe ;;
*)	echo "no package for $(uname -s)" >&2; exit 1 ;;
esac
NAME=hackemu-$VERSION-$SYSTEM-$ARCH
TOP=$WORK/$NAME
rm -rf "$WORK"
mkdir -p dist "$WORK"
export MACOSX_DEPLOYMENT_TARGET=11.0

SDL=SDL2-2.32.10
SDL_SHA256=5f5993c530f084535c65a6879e9b26ad441169b3e25d789d83287040a9ca5165
build_sdl() {
	curl -fsSL -o "$WORK/sdl.tar.gz" \
	    "https://github.com/libsdl-org/SDL/releases/download/release-${SDL#SDL2-}/$SDL.tar.gz"
	echo "$SDL_SHA256 *$WORK/sdl.tar.gz" | shasum -a 256 -c -
	tar -C "$WORK" -xzf "$WORK/sdl.tar.gz"
	cmake -S "$WORK/$SDL" -B "$WORK/sdl-build" -G "$1" -DCMAKE_BUILD_TYPE=Release \
	    -DCMAKE_INSTALL_PREFIX="$WORK/sdl" -DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_TEST=OFF
	cmake --build "$WORK/sdl-build" --parallel 4
	cmake --install "$WORK/sdl-build"
	PATH=$WORK/sdl/bin:$PATH
}

make clean
set -- VERSION="$VERSION ($COMMIT)"
case $SYSTEM in
linux)
	make "$@" ;;
macos)
	build_sdl "Unix Makefiles"
	make "$@" SDL_LIBS="$(sdl2-config --static-libs)" ;;
windows)
	build_sdl Ninja
	CC="gcc -include $(pwd)/packaging/windows.h"
	CFLAGS="-O2 -std=gnu11 -Wall -Wextra"
	make -C emulator "$@" CC="$CC" CURSES_LIBS="-static -lncursesw" \
	    CFLAGS="$CFLAGS -DNCURSES_STATIC -I$MINGW_PREFIX/include/ncursesw"
	make -C gui "$@" CC="$CC" CFLAGS="$CFLAGS" \
	    SDL_LIBS="-static $(sdl2-config --static-libs)" ;;
esac

if [ $SYSTEM = linux ]; then
	mkdir -p "$TOP/usr/bin" "$TOP/usr/share/doc/hackemu" "$TOP/usr/share/applications" \
	    "$TOP/DEBIAN" "$WORK/debian"
	install -s emulator/hackemu emulator/hackdbg gui/hackgui "$TOP/usr/bin/"
	install -m 644 LICENSE "$TOP/usr/share/doc/hackemu/copyright"
	install -m 644 emulator/README.md "$TOP/usr/share/doc/hackemu/hackdbg.md"
	install -m 644 gui/README.md "$TOP/usr/share/doc/hackemu/hackgui.md"
	cat > "$TOP/usr/share/applications/hackgui.desktop" <<-END
	[Desktop Entry]
	Type=Application
	Name=Hack computer
	Comment=The computer of nand2tetris, with diagrams of its chips
	Exec=hackgui %f
	Categories=Education;Emulator;
	END
	echo "Source: hackemu" > "$WORK/debian/control"	# dpkg-shlibdeps wants one
	DEPENDS=$(cd "$WORK" && dpkg-shlibdeps -O "$TOP"/usr/bin/* | sed -n 's/^shlibs:Depends=//p')
	cat > "$TOP/DEBIAN/control" <<-END
	Package: hackemu
	Version: $VERSION
	Architecture: $ARCH
	Maintainer: meowFlute <https://github.com/meowFlute/hackemu/issues>
	Depends: $DEPENDS
	Installed-Size: $(du -sk "$TOP/usr" | cut -f1)
	Section: devel
	Priority: optional
	Homepage: https://github.com/meowFlute/hackemu
	Description: emulators for the Hack computer of nand2tetris
	 hackemu runs programs on the command line, hackdbg is a debugger for assembly
	 and C in the terminal, and hackgui shows the computer's screen and live
	 diagrams of its chips in a window.
	END
	chmod -R u=rwX,go=rX "$TOP"
	dpkg-deb --root-owner-group --build "$TOP" "dist/hackemu_${VERSION}_$ARCH.deb"
	ls -l dist
	exit
fi

mkdir "$TOP"
for f in emulator/hackemu emulator/hackdbg gui/hackgui; do
	cp $f$EXE "$TOP/"
	strip "$TOP/$(basename $f)$EXE"
done
{ cat LICENSE; echo; echo "hackgui contains SDL 2, with this licence:"; echo
  cat "$WORK/$SDL/LICENSE.txt"; echo
  if [ $SYSTEM = windows ]; then
	echo "hackdbg contains ncurses, with this licence:"; echo
	cat "$MINGW_PREFIX/share/licenses/ncurses/COPYING"
  fi
} > "$TOP/LICENSE.txt"
cp emulator/README.md "$TOP/hackdbg.md"
sed '/screenshot.png/d' gui/README.md > "$TOP/hackgui.md"
rm -f dist/$NAME.*
if [ $SYSTEM = windows ]; then
	(cd "$WORK" && zip -qr ../../dist/$NAME.zip $NAME)
else
	tar -C "$WORK" -czf dist/$NAME.tar.gz $NAME
fi
ls -l dist
