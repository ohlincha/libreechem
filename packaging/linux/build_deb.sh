#!/bin/sh
# Build dist/libreechem_<version>_all.deb (needs dpkg-deb; fakeroot when not root).
set -eu
cd "$(dirname "$0")/../.."
VERSION=$(python3 -c "import re;print(re.search(r'__version__ = \"(.+?)\"', open('libreechem/__init__.py').read()).group(1))")
PKG=build/deb/libreechem_${VERSION}_all
rm -rf "$PKG"
mkdir -p "$PKG/usr/lib/libreechem" "$PKG/usr/bin" "$PKG/DEBIAN"
find libreechem -name '*.py' | while read -r f; do install -Dm644 "$f" "$PKG/usr/lib/libreechem/$f"; done
install -Dm644 libreechem/gui/icon.png "$PKG/usr/lib/libreechem/libreechem/gui/icon.png"
install -Dm644 libreechem/gui/icon.png "$PKG/usr/share/icons/hicolor/256x256/apps/libreechem.png"
install -Dm644 packaging/icon.svg "$PKG/usr/share/icons/hicolor/scalable/apps/libreechem.svg"
install -Dm644 packaging/linux/libreechem.desktop "$PKG/usr/share/applications/libreechem.desktop"
install -Dm644 LICENSE "$PKG/usr/share/doc/libreechem/copyright"
install -Dm644 README.md "$PKG/usr/share/doc/libreechem/README.md"
printf '#!/bin/sh\nPYTHONPATH=/usr/lib/libreechem exec python3 -m libreechem "$@"\n' > "$PKG/usr/bin/libreechem"
chmod 755 "$PKG/usr/bin/libreechem"
cat > "$PKG/DEBIAN/control" <<CTRL
Package: libreechem
Version: $VERSION
Architecture: all
Maintainer: libreechem maintainers <noreply@github.com>
Depends: python3 (>= 3.8), python3-tk
Section: science
Priority: optional
Homepage: https://github.com/ohlincha/libreechem
Description: Open software for electrochemistry instruments
 Converts Gamry potentiostat data files (.DTA: impedance, cyclic
 voltammetry, chronoamperometry, ...) to Excel workbooks and CSV files,
 one file at a time or whole folders.
CTRL
mkdir -p dist
fakeroot dpkg-deb --build --root-owner-group "$PKG" dist/ 2>/dev/null || dpkg-deb --build --root-owner-group "$PKG" dist/
ls -l dist/*.deb
