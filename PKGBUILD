# Maintainer: tmstack-io
#
# Builds the working tree this file sits in (there is no remote to fetch from):
#   makepkg -si
pkgname=xivime
pkgver=0.1.0
pkgrel=1
pkgdesc="Japanese input for FFXIV on Wine: an IMM32 IME module that hands the work to fcitx5"
arch=('x86_64')
license=('MIT')
depends=('glibc' 'systemd-libs' 'fcitx5')
makedepends=('zig')
optdepends=('fcitx5-mozc: Japanese conversion')
options=('!debug')
install=xivime.install

build() {
    # keep zig's caches out of the home directory
    export ZIG_GLOBAL_CACHE_DIR="$srcdir/zig-cache" ZIG_LOCAL_CACHE_DIR="$srcdir/zig-cache"
    make -C "$startdir" BUILD="$srcdir/build"
}

package() {
    make -C "$startdir" BUILD="$srcdir/build" PREFIX=/usr DESTDIR="$pkgdir" install
}
