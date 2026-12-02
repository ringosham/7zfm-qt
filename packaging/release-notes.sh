#!/bin/sh
# Prints a release's notes for GitHub: the RPM %changelog entry of the
# version the tag names (v0.8.0, or v0.8.0-26.06 with 7-Zip's version).
# Fails when the changelog has no entry for it, so none is published empty.
set -eu
tag=$1
ver=${tag#v}
z7ver=
case $ver in *-*) z7ver=${ver#*-}; ver=${ver%%-*} ;; esac
spec="$(cd "$(dirname "$0")" && pwd)/rpm/7zfm-qt.spec"
notes=$(awk -v want="- $ver-1" '
  /^\* / { if (on) exit; on = (substr($0, length($0) - length(want) + 1) == want); next }
  on && NF' "$spec")
if [ -z "$notes" ]; then
  echo "release-notes.sh: no %changelog entry for $ver-1 in $spec" >&2
  exit 1
fi
printf '%s\n' "$notes"
[ -z "$z7ver" ] || printf '\nBased on 7-Zip %s.\n' "$z7ver"
