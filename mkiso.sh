#!/bin/sh
# Build build/ZENFIX9X.ISO (ISO 9660 level 1 + Joliet, 8.3 names, no autorun) from build/ and iso/.
# Run build.sh first. EXE=path overrides the ZENFIX9X.EXE that goes on the CD.
set -e
cd "$(dirname "$0")"
D=build/isoroot; rm -rf $D; mkdir -p $D
cp "${EXE:-build/ZENFIX9X.EXE}" $D/ZENFIX9X.EXE
cp build/THUNKTST.EXE iso/INSTALL.BAT iso/STATUS.BAT iso/UNDO.BAT iso/README.TXT $D/
sed 's/$/\r/' LICENSE > $D/LICENSE.TXT
genisoimage -quiet -iso-level 1 -J -r -V ZENFIX9X -o build/ZENFIX9X.ISO $D
ls -l build/ZENFIX9X.ISO
