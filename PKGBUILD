# Maintainer: Anatdx <an@anatdx.com>
pkgname=cputemp-hid
pkgver=1.0.0
pkgrel=1
pkgdesc="Water-cooler HID display driver (1A2C:4984): push CPU temp/usage/power to the pump-head LCD"
arch=('x86_64' 'aarch64')
url="https://github.com/CHANGEME/cputemp-hid"
license=('MIT')
makedepends=('cmake')

# Local build: run `makepkg -si` from the project directory.
# For AUR, point at a real release and fill in sha256sums, e.g.:
#   source=("$pkgname-$pkgver.tar.gz::$url/archive/refs/tags/v$pkgver.tar.gz")
#   sha256sums=('<checksum>')
# and change the -S/-B paths below to "$srcdir/$pkgname-$pkgver".

build() {
  cmake -B "$srcdir/build" -S "$startdir" \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr \
        -DSYSTEMD_UNIT_DIR=/usr/lib/systemd/system \
        -DUDEV_RULES_DIR=/usr/lib/udev/rules.d
  cmake --build "$srcdir/build"
}

package() {
  DESTDIR="$pkgdir" cmake --install "$srcdir/build"
  install -Dm644 "$startdir/LICENSE" "$pkgdir/usr/share/licenses/$pkgname/LICENSE"
}
