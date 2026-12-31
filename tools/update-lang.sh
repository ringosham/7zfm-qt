#!/bin/sh
# Refreshes data/lang from 7-Zip's Windows installer, which is the only place
# upstream ships its language files (the source package has none). Run it
# when external/7zip moves to a new version, after updating VERSION and
# SHA256 below (the installer's checksum, taken from the downloaded file and
# checked against https://www.7-zip.org/download.html's version).
#
#   tools/update-lang.sh <7zz binary>     (e.g. build/tests/7zz)
#
# The files are LGPL, as 7-Zip; each one names its translators.
set -eu
VERSION=2607
SHA256=8e060d5a418d7f546bfe731676c8eccf7955f529f17b15a33bf4059200c37e49
SZ=${1:?usage: $0 <7zz binary>}
cd "$(dirname "$0")/.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
mkdir "$T/dl" "$T/x"
curl -fsSL --max-time 300 -o "$T/dl/7z$VERSION-x64.exe" "https://www.7-zip.org/a/7z$VERSION-x64.exe"
echo "$SHA256  $T/dl/7z$VERSION-x64.exe" | sha256sum -c --quiet
"$SZ" x -y -o"$T/x" "$T/dl/7z$VERSION-x64.exe" 'Lang/*' >/dev/null
rm -f data/lang/*.txt data/lang/en.ttt
cp "$T/x/Lang/"* data/lang/
echo "data/lang: $(ls data/lang | grep -c '\.txt$') languages from 7-Zip $VERSION"
