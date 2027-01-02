#!/bin/sh
# CTest driver for the GUI, run offscreen with the hidden --keys / --select /
# --action / --screenshot options:
#   run_gui.sh <7zfm-qt binary> <fixtures dir> <source dir> <work dir> [part]
# The parts don't need each other, so CTest runs them side by side (the names
# are in CMakeLists.txt); without one, all run in turn. Each "if part NAME"
# goes on to its "fi  # NAME"; the lines between aren't indented.
set -eu
APP=$1; FX=$2; SRC=$3; WORK=$4; PART=${5:-all}
"$SRC/tests/make_fixtures.sh" "$FX" >/dev/null 2>&1 || "$SRC/tests/make_fixtures.sh" "$FX"
rm -rf "$WORK" && mkdir -p "$WORK/out"
export QT_QPA_PLATFORM=offscreen XDG_CONFIG_HOME="$WORK/cfg" XDG_CACHE_HOME="$WORK/cache"
# no sounds: KDE's theme plays one for each message box
export QT_QPA_PLATFORMTHEME=generic CANBERRA_DRIVER=null
export PULSE_SERVER=unix:/dev/null PIPEWIRE_REMOTE=none
# English, as the checks read it, whatever the desktop's language; the
# language files of this source tree, not an installed copy's
export LANGUAGE=en Z7QT_LANG_DIR="$SRC/data/lang"
# nothing is asked in the real network
export Z7QT_TEST_WSD=127.0.0.1:9
# nothing opens on the desktop
mkdir -p "$WORK/bin"; printf '#!/bin/sh\necho "$*" >> "%s/opened.txt"\n' "$WORK" > "$WORK/bin/xdg-open"; chmod +x "$WORK/bin/xdg-open"
# Ubuntu's timeout (uutils) takes no names that aren't UTF-8; GNU's does
if command -v gnutimeout >/dev/null 2>&1; then ln -s "$(command -v gnutimeout)" "$WORK/bin/timeout"; fi
export PATH="$WORK/bin:$PATH"
fail=0
check() { if "$@"; then echo "PASS: $DESC"; else echo "FAIL: $DESC"; fail=1; fi; }
run() { timeout 60 "$APP" "$@" >/dev/null 2>&1; }
part() { [ "$PART" = all ] || [ "$PART" = "$1" ]; }

# what several parts use
SEVENZZ=${SEVENZZ:-}
if [ -z "$SEVENZZ" ] && command -v 7zz >/dev/null 2>&1; then SEVENZZ=7zz; fi
SMOKE=$(dirname "$APP")/../tests/core_smoke
FUSE=
if command -v fusermount3 >/dev/null 2>&1 && [ -c /dev/fuse ] && (: <> /dev/fuse) 2>/dev/null; then FUSE=1; fi

if part open; then
DESC="GUI: with no display, a message and exit 1, not Qt's abort"
check sh -c "env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET -u QT_QPA_PLATFORM timeout 60 '$APP' 2>'$WORK/nodisplay.txt'; test \$? = 1 && grep -q 'needs a graphical session' '$WORK/nodisplay.txt'"
DESC="GUI: with a display that goes nowhere, a message and exit 1"
check sh -c "env -u WAYLAND_SOCKET -u QT_QPA_PLATFORM DISPLAY=:9876 WAYLAND_DISPLAY=7zfm-qt-nowhere timeout 60 '$APP' 2>'$WORK/nodisplay2.txt'; test \$? = 1 && grep -q \"can't connect to the display\" '$WORK/nodisplay2.txt'"
DESC="GUI: Ctrl+PgDn into the 20 GiB ext4 partition of a VHDX"
check run "$FX/disk.vhdx" --select 1.linux.img --keys "Ctrl+PgDown" --screenshot "$WORK/s1.png"
check test -s "$WORK/s1.png"

DESC="GUI: stored zip -> VHDX falls back to extraction and opens"
check run "$FX/vhdx-in-zip.zip" --select disk.vhdx --keys "Ctrl+PgDown" --screenshot "$WORK/s2.png"

DESC="GUI: F5 copy-out from xz -> tar -> FAT (the tar opens with the .tar.xz)"
cp -r "$FX/small-fat.tar.xz" "$WORK/out/"
check run "$WORK/out/small-fat.tar.xz" --keys "Ctrl+PgDown,F5,Return" --screenshot "$WORK/s3.png"
check cmp -s "$WORK/out/FATFILE.TXT" "$FX/fatcontent/FATFILE.TXT"

# a .tar.gz etc. shows its tar's contents (Panel::OpenInnerTar)
T="$WORK/innertar"
mkdir -p "$T" && cp "$FX/small-fat.tar.xz" "$T/"
DESC="GUI: a .tar.xz opens at its tar's contents"
check run "$T/small-fat.tar.xz" --keys "F5,Return" --screenshot "$WORK/t1.png"
check cmp -s "$T/small-fat.img" "$FX/small-fat.img"
DESC="GUI: a .tar.lz opens at its tar's contents"
cp "$SRC/tests/data/lzip/hello.tar.lz" "$T/"
check run "$T/hello.tar.lz" --keys "F5,Return" --screenshot "$WORK/t5.png"
check sh -c "grep -qx 'hello from a tar.lz' '$T/lzip-hello.txt'"
DESC="GUI: a .tar.lz4 opens at its tar's contents"
cp "$SRC/tests/data/lz4/hello.tar.lz4" "$T/"
check run "$T/hello.tar.lz4" --keys "F5,Return" --screenshot "$WORK/t6.png"
check sh -c "grep -qx 'hello from a tar.lz4' '$T/lz4-hello.txt'"
DESC="GUI: Up from the tar leaves the .tar.xz too"
check run "$T/small-fat.tar.xz" --keys "@action:up,@action:extract,Return" --screenshot "$WORK/t2.png"
check sh -c "xz -dc '$FX/small-fat.tar.xz' | cmp -s - '$T/small-fat.tar/small-fat.tar'"
DESC="GUI: a .tar.gz that holds no tar shows its item, without an error"
head -c 3000 /dev/urandom | gzip > "$T/fake.tar.gz"
check run "$T/fake.tar.gz" --screenshot "$WORK/t3.png"
check test ! -e "$WORK/t3.png.txt"
DESC="GUI: a change to the tar stays out of the .tar.xz until it is left"
check run "$T/small-fat.tar.xz" --select small-fat.img --keys "Delete,@wait,Return,@wait,@wait" --screenshot "$WORK/t4.png"
check cmp -s "$T/small-fat.tar.xz" "$FX/small-fat.tar.xz"

# a raw CD image: with one track it opens at that track's files (upstream's
# kpidMainSubfile), with more it shows the tracks
C="$WORK/cd"
python3 -I "$SRC/tests/make_cdimage.py" "$FX/small-fat.img" "$C"
DESC="GUI: a CD image with only a data track opens at its files"
check run "$C/mode2.bin" --keys "F5,Return" --screenshot "$WORK/c1.png"
check cmp -s "$C/FATFILE.TXT" "$FX/fatcontent/FATFILE.TXT"
DESC="GUI: a .bin + .cue with audio tracks shows the tracks"
check run "$C/cd.bin" --keys "F5,Return" --screenshot "$WORK/c2.png"
check cmp -s "$C/Track01.iso" "$FX/small-fat.img"

# encrypted volumes: the reason shows, instead of an empty list
mkdir -p "$WORK/enc"
{ printf 'LUKS\272\276\000\002'; head -c 4096 /dev/zero; } > "$WORK/enc/luks.img"
xz -dc "$SRC/tests/data/encrypted/fscrypt.img.xz" > "$WORK/enc/fscrypt.img"
DESC="GUI: a LUKS volume says that decryption isn't supported"
check run "$WORK/enc/luks.img" --screenshot "$WORK/e1.png"
check grep -q 'Decryption is not supported' "$WORK/e1.png.txt"
xz -dc "$SRC/tests/data/btrfs/inuse.btrfs.xz" > "$WORK/enc/btrfs.img"
DESC="GUI: a Btrfs volume that wasn't unmounted opens, and the bar says so"
check run "$WORK/enc/btrfs.img" --screenshot "$WORK/e3.png"
check sh -c "grep -q 'last changes may be missing' '$WORK/e3.png.main.txt' && ! grep -q Revert '$WORK/e3.png.main.txt'"
DESC="GUI: the bar says when snapshots aren't listed; its close button hides it"
check sh -c "Z7QT_BTRFS_MAX_ITEMS=1 timeout 60 '$APP' '$WORK/enc/btrfs.img' --screenshot '$WORK/e4.png' >/dev/null 2>&1; grep -q 'too many files' '$WORK/e4.png.main.txt'"
check run "$WORK/enc/btrfs.img" --action click:z7qtNoticeClose --screenshot "$WORK/e5.png"
check sh -c "test -f '$WORK/e5.png.main.txt' && ! grep -q 'may be missing' '$WORK/e5.png.main.txt'"
DESC="GUI: an XFS volume that wasn't unmounted opens, and the bar says so"
xz -dc "$SRC/tests/data/xfs/inuse.xfs.xz" > "$WORK/enc/xfs.img"
check run "$WORK/enc/xfs.img" --keys "@wait" --screenshot "$WORK/e6.png"
check sh -c "grep -q 'last changes may be missing' '$WORK/e6.png.main.txt'"
DESC="GUI: and not for one that was"
xz -dc "$SRC/tests/data/xfs/rt.xfs.xz" > "$WORK/enc/xfs2.img"
check run "$WORK/enc/xfs2.img" --keys "@wait" --screenshot "$WORK/e7.png"
check sh -c "grep -q '2 object' '$WORK/e7.png.main.txt' && ! grep -q 'may be missing' '$WORK/e7.png.main.txt'"
for f in pair2 alone; do xz -dc "$SRC/tests/data/lvm/$f.pv.xz" > "$WORK/enc/lvm-$f.img"; done
DESC="GUI: an LVM disk without the list of volumes says so"
check run "$WORK/enc/lvm-pair2.img" --screenshot "$WORK/e8.png"
check grep -q 'on another disk of the volume group' "$WORK/e8.png.txt"
DESC="GUI: and one that is in no volume group"
check run "$WORK/enc/lvm-alone.img" --screenshot "$WORK/e9.png"
check grep -q 'not in a volume group' "$WORK/e9.png.txt"
# one byte of its metadata text changed
xz -dc "$SRC/tests/data/lvm/pair1.pv.xz" > "$WORK/enc/lvm-bad.img"
python3 -I - "$WORK/enc/lvm-bad.img" <<'PY'
import sys
f = open(sys.argv[1], "r+b"); d = f.read(65536)
o = 4096 + int.from_bytes(d[4136:4144], "little") + 20
f.seek(o); f.write(bytes([d[o] ^ 1]))
PY
DESC="GUI: and one whose metadata fails its checksum has a headers error"
check run "$WORK/enc/lvm-bad.img" --screenshot "$WORK/e10.png"
check grep -q 'Headers Error' "$WORK/e10.png.txt"
DESC="GUI: ext4's encrypted files say that encryption isn't supported"
check run "$WORK/enc/" --select fscrypt.img --action test --keys "@wait,@wait" --screenshot "$WORK/e2.png"
check grep -q 'Unsupported feature : Encryption : enc/' "$WORK/e2.png.txt"

DESC="GUI: Extract dialog extracts small-fat.tar.xz into a subfolder"
check run "$WORK/out/" --select small-fat.tar.xz --action extract --keys "Return" --screenshot "$WORK/s4.png"
check sh -c "xz -dc '$FX/small-fat.tar.xz' | cmp -s - '$WORK/out/small-fat.tar/small-fat.tar'"

# "archive -tFORMAT", as upstream's 7zFM takes it
DESC="GUI: -t after the archive sets its type"
Y="$WORK/type"; mkdir -p "$Y" && (cd "$Y" && echo 1 > one && "$SEVENZZ" a one.zip one >/dev/null && cat one.zip "$FX/content/hello.txt" > two.bin)
check run "$Y/one.zip" -tzip --keys "@wait,@list:$Y/list.txt" --screenshot "$Y/1.png"
check grep -q "^one	" "$Y/list.txt"
check run "$Y/two.bin" "-t#" --keys "@wait,@list:$Y/list2.txt" --screenshot "$Y/2.png"
check grep -q "^1.zip	" "$Y/list2.txt"
DESC="GUI: and an archive of another type isn't opened"
check run "$Y/one.zip" -t7z --keys "@wait" --screenshot "$Y/3.png"
check grep -q "Cannot open the file as \[7z\] archive" "$Y/3.png.txt"
fi  # open

if part edit; then
DESC="GUI: Add to Archive (upstream CompressDialog) creates a 7z"
mkdir -p "$WORK/add" && cp -r "$FX/content" "$WORK/add/"
check run "$WORK/add/" --select content --action add --keys "Return" --screenshot "$WORK/s5.png"
check sh -c "'$SEVENZZ' e -so '$WORK/add/content.7z' content/docs/random.bin 2>/dev/null | cmp -s - '$FX/content/docs/random.bin'"

DESC="GUI: Create Folder (F7) inside a 7z"
check run "$WORK/add/content.7z" --keys "F7,Return" --screenshot "$WORK/s6.png"
check sh -c "'$SMOKE' ls '$WORK/add/content.7z' | grep -q 'New Folder'"

DESC="GUI: rename inside a 7z"
check run "$WORK/add/content.7z/content/" --select docs --action rename:documents --screenshot "$WORK/s7.png"
check sh -c "'$SMOKE' ls '$WORK/add/content.7z' content | grep -q documents"

DESC="GUI: delete inside a 7z"
check run "$WORK/add/content.7z/content/" --select hello.txt --keys "Delete,Return" --screenshot "$WORK/s8.png"
check sh -c "! '$SMOKE' ls '$WORK/add/content.7z' content | grep -q hello.txt"

DESC="GUI: drop files into a 7z (CopyFrom), after Yes to the confirmation"
echo dropped > "$WORK/add/drop.txt"
check run "$WORK/add/content.7z/content/" --action "drop:$WORK/add/drop.txt" --keys "Return,@wait,@wait" --screenshot "$WORK/s9.png"
check sh -c "'$SEVENZZ' e -so '$WORK/add/content.7z' content/drop.txt 2>/dev/null | grep -q dropped"
DESC="GUI: drop a file into an ISO image, Yes to the confirmation"
cp "$SRC/tests/data/iso/rr.iso" "$WORK/add/disc.iso"
check run "$WORK/add/disc.iso/docs/" --action "drop:$WORK/add/drop.txt" --keys "Return,@wait,@wait" --screenshot "$WORK/iso1.png"
check sh -c "'$SEVENZZ' e -so '$WORK/add/disc.iso' docs/drop.txt 2>/dev/null | grep -q dropped && '$SEVENZZ' t '$WORK/add/disc.iso' >/dev/null"
DESC="GUI: Delete in an ISO image removes the item"
check run "$WORK/add/disc.iso/docs/" --select numbers.txt --keys "Delete,Return,@wait" --screenshot "$WORK/iso2.png"
check sh -c "! '$SEVENZZ' l '$WORK/add/disc.iso' | grep -q numbers.txt && '$SEVENZZ' l '$WORK/add/disc.iso' | grep -q drop.txt"

if command -v mkfs.fat >/dev/null 2>&1 && command -v fsck.fat >/dev/null 2>&1; then
  DESC="GUI: drop a file into a FAT floppy image, Yes to the confirmation"
  rm -f "$WORK/add/floppy.img"
  mkfs.fat -C -F 12 "$WORK/add/floppy.img" 1440 >/dev/null
  check run "$WORK/add/floppy.img/" --action "drop:$WORK/add/drop.txt" --keys "Return,@wait,@wait" --screenshot "$WORK/fat1.png"
  check sh -c "'$SEVENZZ' e -so '$WORK/add/floppy.img' drop.txt 2>/dev/null | grep -q dropped && fsck.fat -n '$WORK/add/floppy.img' >/dev/null 2>&1"
fi

DESC="GUI: drop files into a 7z, Cancel on the confirmation adds nothing"
echo declined > "$WORK/add/declined.txt"
cp "$WORK/add/content.7z" "$WORK/add/before-no.7z"
check run "$WORK/add/content.7z/content/" --action "drop:$WORK/add/declined.txt" --keys "Escape,@wait,@wait" --screenshot "$WORK/s9b.png"
check cmp -s "$WORK/add/content.7z" "$WORK/add/before-no.7z"

# View/Edit with no Viewer/Editor configured, with stub programs (nothing
# opens on the desktop): F3 -> the file's default app via xdg-open,
# F4 -> the text/plain default from mimeapps.list
L="$WORK/launch"
mkdir -p "$L/bin" "$L/cfg" "$L/data/applications"
for t in xdg-open fakeedit; do
  printf '#!/bin/sh\necho "%s $*" >> "%s/log"\n' "$t" "$L" > "$L/bin/$t"; chmod +x "$L/bin/$t"
done
printf '[Desktop Entry]\nType=Application\nName=Fake Edit\nExec="%s/bin/fakeedit" -b %%U\n' "$L" > "$L/data/applications/fake-editor.desktop"
printf '[Default Applications]\ntext/plain=missing.desktop;fake-editor.desktop\n' > "$L/cfg/mimeapps.list"
launch() { env PATH="$L/bin:$PATH" XDG_CONFIG_HOME="$L/cfg" XDG_DATA_HOME="$L/data" timeout 60 "$APP" "$@" >/dev/null 2>&1; }

DESC="GUI: View (F3) in an archive opens the default app via xdg-open"
check launch "$WORK/add/content.7z/content/" --select drop.txt --keys "F3,@wait" --screenshot "$WORK/v1.png"
check grep -q "^xdg-open .*/7zO.*/drop.txt$" "$L/log"

DESC="GUI: Edit (F4) in an archive opens the desktop's text editor"
: > "$L/log"
check launch "$WORK/add/content.7z/content/" --select drop.txt --keys "F4,@wait" --screenshot "$WORK/v2.png"
check grep -q "^fakeedit -b file:///.*/7zO.*/drop.txt$" "$L/log"

DESC="GUI: invisible padding and right-to-left overrides block external launches"
: > "$L/log"
blank=$(printf '\342\200\213') # U+200B, zero width space
rlo=$(printf '\342\200\256')   # U+202E, right-to-left override
for hidden in "$blank$blank$blank$blank$blank" "$rlo"; do
  name="report${hidden}.txt"
  echo text > "$L/$name"
  check launch "$L/" --select "$name" --keys "F3,@wait" --screenshot "$L/$name.png"
  check grep -q "The file looks like a virus" "$L/$name.png.txt"
  check test ! -s "$L/log"
done

# a nested archive has no file of its own: a change makes one, which goes back
# into the archive around it
N="$WORK/nest"; mkdir -p "$N/in"; for i in 1 2 3; do echo "file $i" > "$N/in/f$i.txt"; echo "$i" > "$N/in/g$i.txt"; done
names() { "$SEVENZZ" l -ba -slt "$1" | sed -n 's/^Path = //p' | sort | xargs; }
# nest [-mx5]: one.tar/two.7z/three.zip; -mx5: packed, else stored
nest() {
  rm -rf "$N"/one.tar "$N"/two.7z "$N"/three.zip "$N"/*.png* "$N"/x
  (cd "$N/in" && "$SEVENZZ" a -bso0 $1 ../three.zip f1.txt f2.txt f3.txt && "$SEVENZZ" a -bso0 $1 ../two.7z ../three.zip g1.txt g2.txt g3.txt)
  tar -C "$N" -cf "$N/one.tar" two.7z; cp "$N/one.tar" "$N/before"
}
unnest() { rm -rf "$N/x"; "$SEVENZZ" x -bso0 -o"$N/x" "$N/one.tar" && "$SEVENZZ" x -bso0 -o"$N/x" "$N/x/two.7z"; }
DEL="Delete,@wait,Return,@wait"; UP="@action:up,@wait,Return,@wait"
IN3="@select:three.zip,Ctrl+PgDown,@wait,@select:f2.txt"
for mx in -mx0 -mx5; do
  DESC="GUI: a change in an archive in an archive in an archive goes back into each ($mx)"
  nest $mx
  check run "$N/one.tar" --keys "@select:two.7z,Ctrl+PgDown,@wait,$IN3,$DEL,$UP,$UP" --screenshot "$N/1.png"
  check unnest
  check test "$(names "$N/x/three.zip")" = "f1.txt f3.txt" -a "$(names "$N/x/two.7z")" = "g1.txt g2.txt g3.txt three.zip"
done
DESC="GUI: so do added and renamed files, and one that was opened by its path"
nest -mx0
check run "$N/one.tar/two.7z/" --select g1.txt --action rename:new.txt --keys "@wait,@action:drop:$FX/content/hello.txt,@wait,Return,@wait,$UP" --screenshot "$N/2.png"
check unnest
check test "$(names "$N/x/two.7z")" = "g2.txt g3.txt hello.txt new.txt three.zip"
DESC="GUI: with No it doesn't"
nest -mx0
check run "$N/one.tar/two.7z/" --select g2.txt --keys "$DEL,@action:up,@wait" --screenshot "$N/3.png"
check grep -q "^File 'two.7z' was modified" "$N/3.png.txt"
check run "$N/one.tar/two.7z/" --select g2.txt --keys "$DEL,@action:up,@wait,Escape,@wait" --screenshot "$N/3.png"
check cmp -s "$N/before" "$N/one.tar"
DESC="GUI: closing the window asks too"
nest -mx0
check run "$N/one.tar/two.7z/" --keys "$IN3,$DEL,@closeask,Return,@wait,Return,@wait,@wait" --screenshot "$N/4.png"
check unnest
check test "$(names "$N/x/three.zip")" = "f1.txt f3.txt"
DESC="GUI: a .tar.gz's tar too"
(cd "$N/in" && tar czf "$N/t.tar.gz" f1.txt f2.txt f3.txt)
check run "$N/t.tar.gz" --select f2.txt --keys "$DEL,$UP" --screenshot "$N/5.png"
check test "$(tar tzf "$N/t.tar.gz" | xargs)" = "f1.txt f3.txt"
DESC="GUI: an archive in one that can't be changed can't be either"
{ printf '!<arch>\n'; printf '%-16s%-12s%-6s%-6s%-8s%-10s`\n' three.zip/ 0 0 0 100644 "$(wc -c < "$N/three.zip")"; cat "$N/three.zip"; } > "$N/ro.a"
check run "$N/ro.a" --keys "$IN3,Delete,@wait" --screenshot "$N/6.png"
check grep -q "not supported" "$N/6.png.txt"
check run "$N/ro.a" --keys "$IN3,@wait,@rclick:f2.txt" --screenshot "$N/6.png"
check grep -q "^&*Dele*te.*(disabled)" "$N/6.png.txt"
DESC="GUI: and the properties have its place in the outer one, not the temp file"
nest -mx5
check run "$N/one.tar" --keys "@select:two.7z,Ctrl+PgDown,@wait,$IN3,@action:properties" --screenshot "$N/8.png"
check grep -qx "Path: $N/one.tar/two.7z/three.zip" "$N/8.png.txt"
DESC="GUI: encrypted ones stay so"
rm -rf "$N"/*.7z "$N/x"; (cd "$N/in" && "$SEVENZZ" a -bso0 -pS -mhe=on ../enc.7z g1.txt g2.txt g3.txt && cd .. && "$SEVENZZ" a -bso0 -pT -mhe=on outer.7z enc.7z)
check run "$N/outer.7z" --keys "@wait,@type:T,Return,@wait,@select:enc.7z,Ctrl+PgDown,@wait,@type:S,Return,@wait,@select:g2.txt,$DEL,@wait,$UP,@wait" --screenshot "$N/9.png"
check "$SEVENZZ" x -bso0 -pT -o"$N/x" "$N/outer.7z"
check test "$("$SEVENZZ" l -ba -slt -pS "$N/x/enc.7z" | sed -n 's/^Path = //p' | xargs)" = "g1.txt g3.txt"
check sh -c "! '$SEVENZZ' l -pwrong '$N/x/enc.7z' >/dev/null 2>&1 && ! '$SEVENZZ' l -pwrong '$N/outer.7z' >/dev/null 2>&1"
if [ "$(id -u)" != 0 ]; then
  DESC="GUI: after an update that failed, the nested archive is as before, and can be changed"
  nest -mx0; mkdir -p "$N/work" "$N/cfg/7zfm-qt"
  printf '[Software]\n7-Zip\\Options\\WorkDirType=2\n7-Zip\\Options\\WorkDirPath=%s\n' "$N/work" > "$N/cfg/7zfm-qt/7zfm-qt.conf"
  check env XDG_CONFIG_HOME="$N/cfg" XDG_CACHE_HOME="$N/cache" timeout 60 "$APP" "$N/one.tar/two.7z/" --select g2.txt \
    --keys "@sh:chmod 555 '$N'/cache/7zfm-qt/7zfm-qt/7zO.*,$DEL,Escape,@wait,@list:$N/l1,@sh:chmod 755 '$N'/cache/7zfm-qt/7zfm-qt/7zO.*,@select:g2.txt,$DEL,@list:$N/l2" --screenshot "$N/10.png" 2>/dev/null
  check grep -q "g2.txt" "$N/l1"; check sh -c "grep -q g3.txt '$N/l2' && ! grep -q g2.txt '$N/l2'"
  DESC="GUI: if it can't go back, the message has the changed archive's place"
  nest -mx0; mkdir -p "$N/locked"; cp "$N/one.tar" "$N/locked/"
  check run "$N/locked/one.tar/two.7z/" --select g2.txt \
    --keys "$DEL,@sh:chmod 555 '$N/locked',$UP,Return,@wait,@sh:cp \"\$(find '$XDG_CACHE_HOME' -name two.7z | head -n 1)\" '$N/kept.7z'" --screenshot "$N/7.png"
  chmod 755 "$N/locked"
  check grep -q "7zO.*/two.7z" "$N/7.png.txt"
  check test "$(names "$N/kept.7z")" = "g1.txt g3.txt three.zip"
  check cmp -s "$N/before" "$N/locked/one.tar"
fi

fi  # edit

if part drag; then
if [ ! -e "$WORK/add/content.7z" ]; then
  # as the edit part leaves it
  mkdir -p "$WORK/add/c" && cp -r "$FX/content" "$WORK/add/c/" && echo dropped > "$WORK/add/drop.txt"
  cp "$WORK/add/drop.txt" "$WORK/add/c/content/"
  (cd "$WORK/add/c" && "$SEVENZZ" a ../content.7z content >/dev/null)
fi
# dragging to other programs than KDE's: they copy from a FUSE folder, which
# has the items extracted when they are first read
mkdir -p "$WORK/dndslow" && seq 1 6000000 > "$WORK/dndslow/big.txt"
"$SEVENZZ" a -m0=ppmd "$WORK/dndslow/big.7z" "$WORK/dndslow/big.txt" >/dev/null
if [ -n "$FUSE" ]; then
  mkdir -m 700 "$WORK/run"
  fuse() { env XDG_RUNTIME_DIR="$WORK/run" timeout 60 "$APP" "$@" >/dev/null 2>&1; }
  DESC="GUI: drop on a target that copies from the paths extracts the items then"
  mkdir -p "$WORK/dnduri/dir" "$WORK/dnduri/bz"
  check fuse "$WORK/add/content.7z/content/" --select drop.txt --action "dnduri:$WORK/dnduri" \
    --keys "@waitsame:$WORK/add/drop.txt;$WORK/dnduri/drop.txt" --screenshot "$WORK/d2.png"
  check grep -q dropped "$WORK/dnduri/drop.txt"
  DESC="GUI: the same for a folder"
  mkdir -p "$WORK/dndtree/in/a/b/c" "$WORK/dndtree/out"
  echo 1 > "$WORK/dndtree/in/a/1.txt"; echo 2 > "$WORK/dndtree/in/a/b/2 #é.txt"; ln -s 1.txt "$WORK/dndtree/in/a/link"
  tar -C "$WORK/dndtree/in" -cf "$WORK/dndtree/t.tar" a
  check fuse "$WORK/dndtree/t.tar" --select a --action "dnduri:$WORK/dndtree/out" \
    --keys "@waitsame:$WORK/dndtree/in/a/b/2 #é.txt;$WORK/dndtree/out/a/b/2 #é.txt,@wait" --screenshot "$WORK/d2b.png"
  check sh -c "diff -r --no-dereference '$WORK/dndtree/in/a' '$WORK/dndtree/out/a' && test -d '$WORK/dndtree/out/a/b/c'"
  DESC="GUI: the same for an item whose size isn't known before"
  bzip2 -k -c "$WORK/dndslow/big.txt" > "$WORK/dnduri/big.txt.bz2"
  check fuse "$WORK/dnduri/big.txt.bz2" --select big.txt --action "dnduri:$WORK/dnduri/bz" \
    --keys "@waitsame:$WORK/dndslow/big.txt;$WORK/dnduri/bz/big.txt" --screenshot "$WORK/d2c.png"
  check cmp "$WORK/dndslow/big.txt" "$WORK/dnduri/bz/big.txt"
  DESC="GUI: closing the window during such a copy asks, and No lets it finish"
  mkdir "$WORK/dndslow/out" "$WORK/dndslow/out2"
  check fuse "$WORK/dndslow/big.7z/" --select big.txt --action "dnduri:$WORK/dndslow/out" \
    --keys "@closeask,Return,@waitsame:$WORK/dndslow/big.txt;$WORK/dndslow/out/big.txt" --screenshot "$WORK/d3.png"
  check test -f "$WORK/d3.png.main.txt"
  check cmp "$WORK/dndslow/big.txt" "$WORK/dndslow/out/big.txt"
  DESC="GUI: and Yes stops it"
  # one that takes longer than the keys
  (cd "$WORK/dndslow" && cat big.txt big.txt big.txt > slow.txt && "$SEVENZZ" a -m0=PPMd:o=32 slow.7z slow.txt >/dev/null)
  check fuse "$WORK/dndslow/slow.7z/" --select slow.txt --action "dnduri:$WORK/dndslow/out2" --keys "@closeask,Alt+Y,@wait,@wait,@wait" --screenshot "$WORK/d4.png"
  check test ! -f "$WORK/d4.png"
  check sh -c "test -f '$WORK/dndslow/out2/slow.txt' && ! cmp -s '$WORK/dndslow/slow.txt' '$WORK/dndslow/out2/slow.txt'"
  DESC="GUI: closing the main window during another operation does nothing, as on Windows"
  check fuse "$WORK/dndslow/" --select slow.7z --action test --keys "@closeask" --screenshot "$WORK/d5.png"
  check test -f "$WORK/d5.png"
  if command -v python3 >/dev/null 2>&1; then
    # other ways to read, in archives that give their files in any order, or
    # only in their own (solid). What is read in that order needs no temp file
    R="$WORK/dndread"
    mkdir -p "$R/in/d/sub" "$R/bin"
    cp "$SRC/tests/drag_copy.py" "$R/bin/cp"
    seq 1 2500000 > "$R/in/d/a.txt"; head -c 12000000 /dev/urandom > "$R/in/d/b.bin"
    seq 1 9 > "$R/in/d/sub/c.txt"; : > "$R/in/d/empty"; ln -s a.txt "$R/in/d/0link"
    echo done > "$R/done"
    (cd "$R/in" && "$SEVENZZ" a -snl -mx1 -ms=on ../solid.7z d && "$SEVENZZ" a -snl -mx1 ../t.zip d && tar cf ../t.tar d) >/dev/null
    read_drag() {
      mkdir -p "$R/$1-$2" && mkdir -m 700 "$R/run-$1-$2"
      env MODE="$2" PATH="$R/bin:$PATH" XDG_RUNTIME_DIR="$R/run-$1-$2" XDG_CONFIG_HOME="$R/cfg-$1-$2" timeout 60 "$APP" "$R/$1" --select d \
        --action "dnduri:$R/$1-$2" --keys "@waitsame:$R/done;$R/$1-$2/done.txt,@spilled:$R/$1-$2.temp" --screenshot "$R/$1-$2.png" >/dev/null 2>&1
    }
    for a in solid.7z t.zip t.tar; do
      for m in plain reverse sniff again backward; do read_drag $a $m & done; wait
      for m in plain reverse sniff again backward; do
        DESC="GUI: files dragged out of a $a are the same, read this way: $m"
        check diff -r --no-dereference "$R/in/d" "$R/$a-$m/d"
      done
      DESC="GUI: and need no temp file if they are read in order"
      check grep -qx 0 "$R/$a-plain.temp"
    done
    DESC="GUI: nor in any order, if the archive isn't solid"
    check grep -qx 0 "$R/t.zip-reverse.temp"
    # t.zip can extract each file by itself, hard.tar (a hard link) needs the
    # temp folder
    mkdir -p "$R/hard/d"; seq 1 9 > "$R/hard/d/1.txt"; ln "$R/hard/d/1.txt" "$R/hard/d/2.txt"; echo 3 > "$R/hard/d/3.txt"
    (cd "$R/hard" && tar cf ../hard.tar d)
    pause_drag() {  # <archive> <name> <keys>
      mkdir "$R/$2"; mkdir -m 700 "$R/run-$2"
      env MODE=pause PATH="$R/bin:$PATH" XDG_RUNTIME_DIR="$R/run-$2" XDG_CONFIG_HOME="$R/cfg-$2" timeout 40 "$APP" "$R/$1" --select d \
        --action "dnduri:$R/$2" --keys "$3" --screenshot "$R/$2.png" >/dev/null 2>&1
      echo $? > "$R/$2.rc"
    }
    for a in t.zip solid.7z hard.tar; do
      # 6 s after the last read: the program still waits for its user
      pause_drag $a ask-$a "@sleep:6000,@closeask" &
      pause_drag $a no-$a "@sleep:6000,@closeask,Return,@waitsame:$R/done;$R/no-$a/done.txt,@sleep:2500,@close" &
      pause_drag $a yes-$a "@sleep:6000,@closeask,Alt+Y,@wait,@wait,@wait" &
    done; wait
    for a in t.zip solid.7z hard.tar; do
      in="$R/in/d"; [ $a = hard.tar ] && in="$R/hard/d"
      DESC="GUI: closing the window while a program has yet to copy dragged files asks ($a)"
      check sh -c "grep -qF '$R/$a' '$R/ask-$a.png.txt' && grep -qF 'Are you sure you want to cancel?' '$R/ask-$a.png.txt'"
      DESC="GUI: No lets it go on, and afterwards the window closes without a question ($a)"
      check diff -r --no-dereference "$in" "$R/no-$a/d"
      check grep -qx 0 "$R/no-$a.rc"
      DESC="GUI: Yes ends the program at once, and the copy with an error ($a)"
      check sh -c "grep -qx 0 '$R/yes-$a.rc' && test ! -e '$R/yes-$a.png'"
      check sh -c "for i in 1 2 3 4 5 6 7 8 9 10; do test -s '$R/yes-$a/done.txt' && break; sleep 1; done; grep -q failed '$R/yes-$a/done.txt'"
    done
    DESC="GUI: killing the program unmounts the FUSE folder, though the copying program is still there"
    K="$R/run-kill"; mkdir "$R/kill" "$R/kill2"; mkdir -m 700 "$K"
    # (its own cache: the temp folder stays, too, while other instances run)
    env MODE=pause PATH="$R/bin:$PATH" XDG_RUNTIME_DIR="$K" XDG_CONFIG_HOME="$R/cfg-kill" XDG_CACHE_HOME="$R/cache-kill" "$APP" "$R/t.zip" --select d \
      --action "dnduri:$R/kill" --keys "@sleep:30000" --screenshot "$R/kill.png" >/dev/null 2>&1 &
    pid=$!
    for i in 1 2 3 4 5 6 7 8 9 10; do grep -qF " $K/7zfm-qt." /proc/self/mountinfo && break; sleep 1; done
    sleep 1
    check grep -qF " $K/7zfm-qt." /proc/self/mountinfo
    kill -9 $pid; wait $pid 2>/dev/null || :
    check sh -c "for i in 1 2 3 4 5; do grep -qF ' $K/7zfm-qt.' /proc/self/mountinfo || exit 0; sleep 1; done; exit 1"
    DESC="GUI: and the next drag removes its empty folder"
    for d in "$K"/7zfm-qt.*; do touch -d '5 minutes ago' "$d"; done
    env PATH="$R/bin:$PATH" XDG_RUNTIME_DIR="$K" XDG_CONFIG_HOME="$R/cfg-kill" timeout 60 "$APP" "$R/t.zip" --select d \
      --action "dnduri:$R/kill2" --keys "@waitsame:$R/done;$R/kill2/done.txt" --screenshot "$R/kill2.png" >/dev/null 2>&1 || :
    check diff -r --no-dereference "$R/in/d" "$R/kill2/d"
    check sh -c "! ls -d '$K'/7zfm-qt.* 2>/dev/null"
    DESC="GUI: a damaged file in a dragged folder is an error for the program that reads it"
    python3 -I -c 'import sys, zipfile
b = bytearray(open(sys.argv[1], "rb").read())
i = zipfile.ZipFile(sys.argv[1]).getinfo("d/a.txt")
b[i.header_offset + 1000000] ^= 0xff
open(sys.argv[2], "wb").write(b)' "$R/t.zip" "$R/bad.zip"
    mkdir "$R/bad" "$R/run-bad"; chmod 700 "$R/run-bad"
    env PATH="$R/bin:$PATH" XDG_RUNTIME_DIR="$R/run-bad" timeout 60 "$APP" "$R/bad.zip" --select d --action "dnduri:$R/bad" \
      --keys "@waitsame:$R/failed;$R/bad/done.txt" --screenshot "$R/bad.png" >/dev/null 2>&1 &
    echo failed > "$R/failed"; wait
    check sh -c "grep -q failed '$R/bad/done.txt' && cmp '$R/in/d/b.bin' '$R/bad/d/b.bin'"
  fi
  DESC="GUI: the FUSE folder is gone when the program ends"
  check sh -c "! grep -q '$WORK/run' /proc/self/mountinfo && ! ls '$WORK/run' | grep -q 7zfm-qt"
else
  echo "SKIP: dragging through a FUSE folder (no FUSE here)"
fi

# "Show .. item" on: the ".." row goes up and is never one of the items
D="$WORK/dots"
mkdir -p "$D/top/sub" "$WORK/dots-cfg/7zfm-qt" "$D/drag1" "$D/drag2" "$D/drag3"
printf '[Software]\n7-Zip\\FM\\ShowDots=1\n' > "$WORK/dots-cfg/7zfm-qt/7zfm-qt.conf"
echo a > "$D/top/sub/a.txt"; echo b > "$D/top/sub/b.txt"; echo c > "$D/top/c.txt"
dots() { env XDG_CONFIG_HOME="$WORK/dots-cfg" timeout 60 "$APP" "$@" >/dev/null 2>&1; }
printf '%s\n' "$D/top/sub/a.txt" "$D/top/sub/b.txt" > "$D/expect1"
printf '%s\n' "$D/top/c.txt" "$D/top/sub" > "$D/expect3"
DESC="GUI: with '..' shown, Select All and a drag give the folder's files, not its parent"
check dots "$D/top/sub/" --keys "Ctrl+A" --action "dnduri:$D/drag1" --screenshot "$WORK/dots1.png"
check sh -c "sort '$D/drag1/urls.txt' | cmp -s - '$D/expect1'"
DESC="GUI: with '..' shown, Select All and a drag in an archive give only its items"
check dots "$WORK/add/content.7z/content/" --keys "Ctrl+A" --action "dnduri:$D/drag2" --screenshot "$WORK/dots2.png"
[ -z "$FUSE" ] || check sh -c "test -s '$D/drag2/urls.txt' && ! grep -q '/[.][.]\$' '$D/drag2/urls.txt' && ! grep -qv '/7zfm-qt[.]' '$D/drag2/urls.txt'"
DESC="GUI: Enter on '..' goes up to the parent folder"
check dots "$D/top/sub/" --keys "Home,Return,Ctrl+A" --action "dnduri:$D/drag3" --screenshot "$WORK/dots3.png"
check sh -c "sort '$D/drag3/urls.txt' | cmp -s - '$D/expect3'"

if command -v python3 >/dev/null 2>&1; then
  DESC="GUI: dragging a crafted zip's '..' folder names a file in the temp folder, not its parent"
  mkdir -p "$WORK/dotdot"
  python3 -I -c 'import zipfile, sys
with zipfile.ZipFile(sys.argv[1], "w") as z:
    z.writestr("../escape.txt", "x"); z.writestr("ok.txt", "x")' "$WORK/dotdot.zip"
  check run "$WORK/dotdot.zip" --select .. --action "dnduri:$WORK/dotdot" --keys "@wait" --screenshot "$WORK/d3.png"
  [ -z "$FUSE" ] || check grep -q "/7zfm-qt[.][^/]*/1/_$" "$WORK/dotdot/urls.txt"
else
  echo "SKIP: drag of a '..' folder (no python3)"
fi

if command -v python3 >/dev/null 2>&1; then
  # the progress dialog shows why; no "E_NOINTERFACE" / "Unspecified error"
  # box may follow it, so after one Escape the main window is on top again
  DESC="GUI: dropping files into a read-only archive shows the error once"
  mkdir -p "$WORK/ro"
  cp "$SRC/tests/data/lzip/multi.txt.lz" "$WORK/ro/ro.lz"
  echo drop > "$WORK/ro/drop.txt"
  check run "$WORK/ro/ro.lz" --action "drop:$WORK/ro/drop.txt" --keys "Return,@wait,Escape,@wait" --screenshot "$WORK/ro/after.png"
  check python3 -I -c 'import struct, sys
w, h = struct.unpack(">II", open(sys.argv[1], "rb").read(24)[16:24])
sys.exit(0 if w >= 800 else 1)' "$WORK/ro/after.png"
else
  echo "SKIP: error shown once (no python3)"
fi

# an unreadable file (or a block device without the disk group): the
# "Permission denied" box comes once, so one Escape leaves the main window
if [ "$(id -u)" != 0 ]; then
  DESC="GUI: opening an unreadable file shows the error once"
  mkdir -p "$WORK/locked/shot"
  echo x > "$WORK/locked/locked.zip"
  chmod 000 "$WORK/locked/locked.zip"
  check run "$WORK/locked" --select locked.zip --keys "Return,@wait,Escape,@wait" --screenshot "$WORK/locked/shot/s.png"
  check test -s "$WORK/locked/shot/s.png.main.txt"
  check test ! -e "$WORK/locked/shot/s.png.txt"
else
  echo "SKIP: unreadable file error shown once (root reads any file)"
fi

if command -v dbus-run-session >/dev/null 2>&1; then
  DESC="GUI: drop on a KIO target (Ark DnD D-Bus call) extracts there, not at drag start"
  mkdir -p "$WORK/dnd"
  check dbus-run-session -- sh -c 'timeout 60 "$@" >/dev/null 2>&1' sh "$APP" "$WORK/add/content.7z/content/" \
    --select drop.txt --action "dnd:$WORK/dnd" --keys "@wait,@wait" --screenshot "$WORK/d1.png"
  check grep -q dropped "$WORK/dnd/drop.txt"
  if [ -n "$FUSE" ]; then
    DESC="GUI: a KIO drop and a program that copies from the paths, at once"
    mkdir -p "$WORK/dndslow/both/uri" "$WORK/dndslow/both/ark"
    check env XDG_RUNTIME_DIR="$WORK/run" dbus-run-session -- sh -c 'timeout 60 "$@" >/dev/null 2>&1' sh "$APP" "$WORK/dndslow/big.7z/" \
      --select big.txt --action "dndboth:$WORK/dndslow/both" \
      --keys "@waitsame:$WORK/dndslow/big.txt;$WORK/dndslow/both/ark/big.txt,@waitsame:$WORK/dndslow/big.txt;$WORK/dndslow/both/uri/big.txt" --screenshot "$WORK/d4.png"
    check sh -c "cmp '$WORK/dndslow/big.txt' '$WORK/dndslow/both/ark/big.txt' && cmp '$WORK/dndslow/big.txt' '$WORK/dndslow/both/uri/big.txt'"
  fi

  # a network folder comes by its address: kio-fuse has a local path for it
  N="$WORK/netdrop"
  mkdir -p "$N/data/dbus-1/services" "$N/root/sub dir #1 50%"
  printf '[D-BUS Service]\nName=org.kde.KIOFuse\nExec=%s\n' "$FAKE_KIOFUSE" > "$N/data/dbus-1/services/org.kde.KIOFuse.service"
  netdrop() {
    env XDG_DATA_HOME="$N/data" FAKE_KIOFUSE_ROOT="$N/root" dbus-run-session -- sh -c 'timeout 60 "$@" >/dev/null 2>&1' sh \
      "$APP" "$WORK/add/content.7z/content/" --select drop.txt --action "dnd:$1" --keys "@wait,@wait" --screenshot "$2"
  }
  DESC="GUI: drop on a network folder (smb://) extracts there through kio-fuse"
  check netdrop 'smb://server/share/sub dir %231 50%25' "$N/s1.png"
  check grep -q dropped "$N/root/sub dir #1 50%/drop.txt"
  DESC="GUI: drop on a network folder kio-fuse can't reach says so"
  check netdrop 'smb://other/share' "$N/s2.png"
  check grep -q 'failed to mount smb://other/share' "$N/s2.png.txt"
else
  echo "SKIP: drag-out D-Bus check (no dbus-run-session)"
fi

fi  # drag

if part edit; then
# two panels (F9): each test gets its own config with the second panel's folder
P="$WORK/panels"
mkdir -p "$P/src/sub" "$P/out1" "$P/arc3" "$P/f9"
echo one > "$P/src/a.txt"; echo two > "$P/src/b.txt"; echo sub > "$P/src/sub/x.txt"
(cd "$P/src" && "$SEVENZZ" a "$P/t.zip" a.txt b.txt >/dev/null && "$SEVENZZ" a "$P/t.7z" a.txt >/dev/null \
  && "$SEVENZZ" a "$P/arc3/u.7z" a.txt >/dev/null)
panels() {  # panels <name> <NumPanels> <second panel folder> app-args...
  n=$1; mkdir -p "$P/cfg-$n/7zfm-qt"
  printf '[MainWindow]\nNumPanels=%s\n\n[Software]\n7-Zip\\FM\\PanelPath1=%s\n' "$2" "$3" > "$P/cfg-$n/7zfm-qt/7zfm-qt.conf"
  shift 3
  env XDG_CONFIG_HOME="$P/cfg-$n" timeout 60 "$APP" "$@" >/dev/null 2>&1
}

DESC="GUI: two panels: F5 copies from an archive to the other panel's folder"
check panels 1 2 "$P/out1/" "$P/t.zip/" --select a.txt --keys "F5,@wait,Return,@wait,@wait" --screenshot "$WORK/p1.png"
check cmp -s "$P/out1/a.txt" "$P/src/a.txt"

DESC="GUI: two panels: F5 from a folder adds to the archive in the other panel"
check panels 2 2 "$P/t.7z/" "$P/src/" --select b.txt --keys "F5,@wait,Return,@wait,@wait" --screenshot "$WORK/p2.png"
check sh -c "'$SEVENZZ' e -so '$P/t.7z' b.txt 2>/dev/null | grep -q two"

DESC="GUI: two panels: F5 archive -> archive goes through a temp folder"
check panels 3 2 "$P/arc3/u.7z/" "$P/t.zip/" --select b.txt --keys "F5,@wait,Return,@wait,@wait" --screenshot "$WORK/p3.png"
check sh -c "'$SEVENZZ' e -so '$P/arc3/u.7z' b.txt 2>/dev/null | grep -q two"

DESC="GUI: F9 shows the second panel at its saved folder; F5 targets it"
check panels 4 1 "$P/f9/" "$P/t.zip/" --select a.txt --keys "F9,@wait,F5,@wait,Return,@wait,@wait" --screenshot "$WORK/p4.png"
check test -f "$P/f9/a.txt"

DESC="GUI: Shift+F5 copies the focused item under a new name in the same folder"
check panels 5 1 "" "$P/src/" --select a.txt --keys "Shift+F5,@wait,Ctrl+A,@type:a-copy.txt,Return,@wait" --screenshot "$WORK/p5.png"
check cmp -s "$P/src/a-copy.txt" "$P/src/a.txt"

DESC="GUI: Alt+Right opens the folder in the other panel; Tab switches panels"
check panels 6 2 "$P/out1/" "$P/src/" --select sub --keys "Alt+Right,@wait,Tab,F5,@wait,Return,@wait,@wait" --screenshot "$WORK/p6.png"
check cmp -s "$P/src/x.txt" "$P/src/sub/x.txt"

DESC="GUI: Alt+Up shows the same folder in the other panel"
check panels 7 2 "$P/out1/" "$P/src/" --select b.txt --keys "Alt+Up,@wait,F5,@wait,Return,@wait" --screenshot "$WORK/p7.png"
check grep -q "onto itself" "$WORK/p7.png.txt"

DESC="GUI: split into 1 MB volumes and combine back"
mkdir -p "$WORK/split/comb" && cp "$FX/content/docs/random.bin" "$WORK/split/"
check run "$WORK/split/" --select random.bin --action split --keys "Tab,Tab,Ctrl+A,@type:1M,Return" --screenshot "$WORK/s10.png"
check test -f "$WORK/split/random.bin.003"
mv "$WORK/split/random.bin.0"* "$WORK/split/comb/"
check run "$WORK/split/comb/" --select random.bin.001 --action combine --keys "Return" --screenshot "$WORK/s11.png"
check cmp -s "$WORK/split/comb/random.bin" "$FX/content/docs/random.bin"

DESC="GUI: file edited in an external editor is written back into the 7z"
mkdir -p "$WORK/wb" "$WORK/cfg/7zfm-qt"
cat > "$WORK/wb/editor.sh" <<'EOS'
#!/bin/sh
( sleep 1; echo "edited by test editor" >> "$1" ) &
EOS
chmod +x "$WORK/wb/editor.sh"
printf '[Software]\n7-Zip\\FM\\Editor=%s\n' "$WORK/wb/editor.sh" >> "$WORK/cfg/7zfm-qt/7zfm-qt.conf"
cp "$FX/small-fat.tar.xz" "$WORK/wb/" && cp -r "$FX/content" "$WORK/wb/"
run "$WORK/wb/" --select content --action add --keys "Return" --screenshot "$WORK/s12.png"
check run "$WORK/wb/content.7z/content/" --select hello.txt --keys "F4,@wait,@wait,@wait,@wait,@wait,Return,@wait,@wait" --screenshot "$WORK/s13.png"
check sh -c "'$SEVENZZ' e -so '$WORK/wb/content.7z' content/hello.txt 2>/dev/null | grep -q 'edited by test editor'"
DESC="GUI: archives modified by the GUI pass 7zz t"
check sh -c "'$SEVENZZ' t '$WORK/add/content.7z' >/dev/null && '$SEVENZZ' t '$WORK/wb/content.7z' >/dev/null"

DESC="GUI: encrypted 7z (encrypted headers): password prompt, then copy-out reuses it"
mkdir -p "$WORK/enc"
"$SEVENZZ" a -pSECRET -mhe=on "$WORK/enc/enc.7z" "$FX/content" >/dev/null
check run "$WORK/enc/enc.7z" --keys "@wait,@type:SECRET,Return,@wait,@wait,@select:content,@action:copy,@wait,Return,@wait,@wait,@wait" --screenshot "$WORK/s14.png"
check cmp -s "$WORK/enc/content/docs/random.bin" "$FX/content/docs/random.bin"

fi  # edit

# what the parts about the list have in common
if part select || part view || part net || part menu || part auto || part list || part flat; then
# What a command works on when nothing is selected (upstream's
# Get_ItemIndices_Operated / _OperSmart). A folder opens with its first item
# focused only, which is not a selection.
Q="$WORK/select"
mkdir -p "$Q/in/a" "$Q/in/b" "$Q/data"
for i in 1 2 3 4 5; do echo "file $i" > "$Q/in/f$i.txt"; done
echo AAA > "$Q/in/a/x.txt"; echo BBB > "$Q/in/b/x.txt"
(cd "$Q/in" && "$SEVENZZ" a -tzip -mx0 "$Q/good.zip" f1.txt f2.txt f3.txt f4.txt f5.txt >/dev/null \
  && "$SEVENZZ" a -tzip -mx0 "$Q/flat.zip" a b >/dev/null)
LC_ALL=C sed 's/file 5/fileX5/' "$Q/good.zip" > "$Q/bad.zip"
# folder <name>: a new folder with the five files, its path in $F
folder() { F="$Q/$1"; mkdir -p "$F"; cp "$Q"/in/f?.txt "$F/"; }
files() { (cd "$1" && echo *); }
# trash goes to the test's own folder
sel() { env XDG_DATA_HOME="$Q/data" timeout 60 "$APP" "$@" >/dev/null 2>&1; }
# settings with two panels, the second one at $Q/p2
mkdir -p "$Q/p2" "$Q/cfg-two/7zfm-qt"
printf '[MainWindow]\nNumPanels=2\n\n[Software]\n7-Zip\\FM\\PanelPath1=%s\n' "$Q/p2/" > "$Q/cfg-two/7zfm-qt/7zfm-qt.conf"
# what the list shows, written by the @list key
L="$Q/list.txt"; TAB=$(printf '\t')
listed() { sed '1d; s/^[*]//' "$L" | cut -f1 | xargs; }
fi

if part select; then
DESC="GUI: with nothing selected, Test checks the whole archive"
check sel "$Q/bad.zip" --action test --keys "@wait" --screenshot "$Q/test.png"
check grep -q "CRC failed : f5.txt" "$Q/test.png.txt"
DESC="GUI: with an item selected, Test checks only that one"
check sel "$Q/bad.zip" --select f1.txt --action test --keys "@wait" --screenshot "$Q/test1.png"
check grep -q "There are no errors" "$Q/test1.png.txt"
DESC="GUI: with nothing selected, F5 copies everything"
mkdir -p "$Q/f5" && cp "$Q/good.zip" "$Q/f5/"
check sel "$Q/f5/good.zip" --keys "F5,Return,@wait" --screenshot "$Q/f5.png"
check test "$(files "$Q/f5")" = "f1.txt f2.txt f3.txt f4.txt f5.txt good.zip"
DESC="GUI: with nothing selected, a checksum covers everything, in a folder and in an archive"
folder crc
check sel "$F/" --action hash:CRC32 --keys "@wait" --screenshot "$Q/crc1.png"
check grep -qx "Files: 5" "$Q/crc1.png.txt"
check sel "$Q/good.zip" --action hash:CRC32 --keys "@wait" --screenshot "$Q/crc2.png"
check grep -qx "Files: 5" "$Q/crc2.png.txt"
DESC="GUI: with nothing selected, Add asks for a selection"
check sel "$F/" --action add --screenshot "$Q/add.png"
check grep -q "You must select one or more files" "$Q/add.png.txt"
DESC="GUI: with nothing selected, Extract asks for a selection"
check sel "$F/" --action extract --screenshot "$Q/ext0.png"
check grep -q "You must select one or more files" "$Q/ext0.png.txt"
DESC="GUI: with nothing selected, F6 moves everything"
folder mv; mkdir -p "$Q/mv2" "$Q/cfg-mv/7zfm-qt"
printf '[MainWindow]\nNumPanels=2\n\n[Software]\n7-Zip\\FM\\PanelPath1=%s\n' "$Q/mv2/" > "$Q/cfg-mv/7zfm-qt/7zfm-qt.conf"
check env XDG_CONFIG_HOME="$Q/cfg-mv" timeout 60 "$APP" "$F/" --keys "F6,Return,@wait" --screenshot "$Q/mv.png"
check test "$(files "$Q/mv2")" = "f1.txt f2.txt f3.txt f4.txt f5.txt"
check test "$(files "$F")" = "*"
DESC="GUI: with nothing selected, Enter, Split and Combine take the focused item"
mkdir -p "$Q/foc1" "$Q/foc2" "$Q/foc3" && cp "$Q/good.zip" "$Q/foc1/" && cp "$Q/in/f1.txt" "$Q/foc2/"
printf one > "$Q/foc3/j.txt.001"; printf two > "$Q/foc3/j.txt.002"
check sel "$Q/foc1/" --keys "Return,@wait,F5" --screenshot "$Q/foc1.png"
check grep -q '^Files: 5 ' "$Q/foc1.png.txt"
check sel "$Q/foc2/" --action split --keys "Tab,Tab,Ctrl+A,@type:5,Return,@wait" --screenshot "$Q/foc2.png"
check sh -c "test -f '$Q/foc2/f1.txt.002' && cat '$Q/foc2/f1.txt.0'* | cmp -s - '$Q/in/f1.txt'"
check sel "$Q/foc3/" --action combine --keys "Return,@wait" --screenshot "$Q/foc3.png"
check sh -c "test \"\$(cat '$Q/foc3/j.txt')\" = onetwo"

DESC="GUI: with nothing selected, Delete does nothing, after a refresh too"
folder del0
check sel "$F/" --keys "Delete,Ctrl+R,Delete,Shift+Delete" --screenshot "$Q/del0.png"
check test "$(files "$F")" = "f1.txt f2.txt f3.txt f4.txt f5.txt"
check test ! -e "$Q/del0.png.txt"
DESC="GUI: Delete again doesn't delete the item that took the deleted one's place"
folder del1
check sel "$F/" --select f2.txt --keys "Delete,Delete,Delete" --screenshot "$Q/del1.png"
check test "$(files "$F")" = "f1.txt f3.txt f4.txt f5.txt"
DESC="GUI: the same in an archive"
cp "$Q/good.zip" "$Q/del.zip"
check sel "$Q/del.zip" --select f2.txt --keys "Delete,Return,@wait,Delete,Return,@wait" --screenshot "$Q/del2.png"
check test "$("$SEVENZZ" l -ba -slt "$Q/del.zip" | grep -c '^Path = ')" = 4
# the other views share the list's selection: Ctrl+1 and Ctrl+2 icons, Ctrl+3 list
for v in 1 2 3; do
  DESC="GUI: view $v: F5 copies only the item chosen with the keyboard"
  folder "view$v"
  check sel "$F/" --keys "Ctrl+$v,End,F5" --screenshot "$Q/view$v.png"
  check grep -q "^Files: 1 " "$Q/view$v.png.txt"
  DESC="GUI: view $v: Delete deletes the items chosen with the keyboard"
  check sel "$F/" --keys "Ctrl+$v,End,Shift+Home,Ctrl+R,Delete" --screenshot "$Q/view$v-del.png"
  check test "$(files "$F")" = "*"
done
DESC="GUI: when the trash fails, only the items asked about are deleted"
folder del3
check env XDG_DATA_HOME=/dev/null timeout 60 "$APP" "$F/" --select f2.txt --keys "Delete" --screenshot "$Q/del3.png"
if grep -qF "$F/f2.txt" "$Q/del3.png.txt" 2>/dev/null; then
  check env XDG_DATA_HOME=/dev/null timeout 60 "$APP" "$F/" --select f2.txt --keys "Delete,Return,@wait" --screenshot "$Q/del3b.png"
  check test "$(files "$F")" = "f1.txt f3.txt f4.txt f5.txt"
else
  echo "SKIP: failed trash (the trash works without a data folder here)"
fi

DESC="GUI: Delete moves names that aren't UTF-8 to the trash too, one of the same name as well"
N=$(printf 'caf\351'); F="$Q/$(printf 'd\344r')"; mkdir -p "$F"
for i in 1 2; do
  echo $i > "$F/$N.txt"
  check sel "$F/" --keys "Ctrl+A,Delete,@wait" --screenshot "$Q/del4.png"
  check test ! -e "$F/$N.txt" -a ! -e "$Q/del4.png.txt"
done
check test "$(cat "$Q/data/Trash/files/$N.txt" "$Q/data/Trash/files/$N.txt.2")" = "$(printf '1\n2')"
check grep -qxF "Path=$Q/d%E4r/caf%E9.txt" "$Q/data/Trash/info/$N.txt.trashinfo"

# the flat view has items of the same name
flat() { n=$1; shift; mkdir -p "$Q/$n"; cp "$Q/flat.zip" "$Q/$n/"; sel "$Q/$n/flat.zip" --action flat --screenshot "$Q/$n.png" "$@"; }
DESC="GUI: in the flat view, a refresh keeps the selected one of two items with the same name"
check flat flat1 --keys "@select:b/x.txt,Ctrl+R,F5,Return,@wait"
check sh -c "find '$Q/flat1' -name x.txt -exec cat {} + | grep -qx BBB"
DESC="GUI: in the flat view, a renamed item stays selected"
check flat flat2 --keys "@select:b/x.txt,@action:rename:f.txt,@wait,F5,Return,@wait"
check sh -c "find '$Q/flat2' -name f.txt -exec cat {} + | grep -qx BBB"
check test -z "$(find "$Q/flat2" -name x.txt)"

DESC="GUI: two panels: Extract in an archive goes to the other panel's folder"
mkdir -p "$Q/p1" && cp "$Q/good.zip" "$Q/p1/"
check env XDG_CONFIG_HOME="$Q/cfg-two" timeout 60 "$APP" "$Q/p1/good.zip" --select f3.txt --action extract --keys "Return,@wait" --screenshot "$Q/two.png"
check cmp -s "$Q/p2/f3.txt" "$Q/in/f3.txt"
check test "$(files "$Q/p1")" = good.zip

DESC="Options: Browse on the Editor page shows programs, not only *.exe"
check env XDG_CONFIG_HOME="$Q/cfg-edit" timeout 60 "$APP" "$F/" --action options --keys "Ctrl+Tab,Ctrl+Tab,Tab,Tab,Space,@wait" --screenshot "$Q/browse.png"
check grep -qxF '* (*)' "$Q/browse.png.txt"

# Options > Settings > Show real file icons, with a theme that has a few
DESC="Options: Show real file icons: by contents, and a launcher's and a folder's own"
RI="$Q/real"; ICON16="$SRC/data/icons/16.png"; mkdir -p "$RI/data/icons/hicolor/16x16/apps" "$RI/cfg/7zfm-qt" "$RI/h/Music" "$RI/h/own" "$RI/h/plain"
for i in image-png package-x-generic user-trash user-home folder-music folder text-x-generic; do cp "$ICON16" "$RI/data/icons/hicolor/16x16/apps/$i.png"; done
printf '[Icon Theme]\nName=hicolor\nDirectories=16x16/apps\n\n[16x16/apps]\nSize=16\n' > "$RI/data/icons/hicolor/index.theme"
cp "$ICON16" "$RI/h/picture"; cp "$ICON16" "$RI/h/$(printf 'raw\377')"; cp "$ICON16" "$RI/h/p.png"; : > "$RI/h/empty"; mkfifo "$RI/h/pipe" "$RI/h/pipe.desktop"
printf '[Other]\nIcon=folder\n[Desktop Entry]\nIcon = user-trash\n' > "$RI/h/app.desktop"
printf '[Desktop Entry]\nIcon=%s\n' "$ICON16" > "$RI/h/pic.desktop"
printf '[Desktop Entry]\nIcon=./i.png\n' > "$RI/h/own/.directory"; cp "$ICON16" "$RI/h/own/i.png"
# (an SVG needs Qt's plugin for them)
printf '[Desktop Entry]\nIcon=%s\n' "$SRC/data/icons/7zfm-qt.svg" > "$RI/h/svg.desktop"
echo '<svg' > "$RI/h/bad.svg"; printf '[Desktop Entry]\nIcon=%s\n' "$RI/h/bad.svg" > "$RI/h/badsvg.desktop"
mkdir "$RI/h/bad"; echo no > "$RI/h/bad/i.png"; cp "$RI/h/own/.directory" "$RI/h/bad/"
ln -s picture "$RI/h/link"
printf 'XDG_MUSIC_DIR="$HOME/Music"\n' > "$RI/cfg/user-dirs.dirs"
icons() { check env HOME="$RI/h" Z7QT_TEST_ICONS="$RI/data/icons" XDG_CONFIG_HOME="$RI/cfg" \
  timeout 60 "$APP" "$1" --keys "@icons:$2" --screenshot "$RI/s.png"; }
iconof() { awk -F '\t' -v n="$2" '$1 == n { print $2 }' "$1"; }
icons "$RI/h/" "$RI/off"
printf '[Software]\n7-Zip\\FM\\ShowRealFileIcons=1\n' > "$RI/cfg/7zfm-qt/7zfm-qt.conf"
icons "$RI/h/" "$RI/on"; icons "$RI/" "$RI/up"
check test "$(iconof "$RI/off" picture)/$(iconof "$RI/off" Music)/$(iconof "$RI/off" p.png)" = "text-x-generic/folder/image-png"
check test "$(iconof "$RI/on" picture)/$(iconof "$RI/on" Music)/$(iconof "$RI/on" p.png)" = "image-png/folder-music/image-png"
check test "$(iconof "$RI/on" app.desktop)/$(iconof "$RI/on" pic.desktop)/$(iconof "$RI/on" own)" = "user-trash/16/16"
check test "$(iconof "$RI/on" bad)/$(iconof "$RI/on" badsvg.desktop)" = folder/text-x-generic
if ls "$(qmake6 -query QT_INSTALL_PLUGINS 2>/dev/null)/iconengines/"*svg* >/dev/null 2>&1; then check test "$(iconof "$RI/on" svg.desktop)" = scalable; fi
check test "$(iconof "$RI/on" plain)/$(iconof "$RI/on" empty)/$(iconof "$RI/on" pipe)" = "folder/text-x-generic/text-x-generic"
check test "$(iconof "$RI/up" h)" = user-home
check test "$(iconof "$RI/on" link)" = image-png
check test "$(grep -c 'image-png$' "$RI/on")" = 4

# controls that do nothing are greyed out
DESC="Options: the settings with no effect are disabled, and keep what is saved"
mkdir -p "$Q/cfg-dead/7zfm-qt"
printf '[Software]\n7-Zip\\FM\\AlternativeSelection=1\n' > "$Q/cfg-dead/7zfm-qt/7zfm-qt.conf"
dead() { env XDG_CONFIG_HOME="$Q/cfg-dead" timeout 60 "$APP" "$F/" --action options "$@" >/dev/null 2>&1; }
check dead --screenshot "$Q/dead.png"
check grep -qxF 'Show real file &icons' "$Q/dead.png.txt"
check grep -qxF '&Alternative selection mode' "$Q/dead.png.txt"
check grep -qxF 'Show system &menu (disabled)' "$Q/dead.png.txt"
check grep -qxF 'Show ".." item' "$Q/dead.png.txt"
check dead --keys "Tab,Space,Return,@wait" --screenshot "$Q/dead2.png"
check grep -q 'ShowDots=1' "$Q/cfg-dead/7zfm-qt/7zfm-qt.conf"
check grep -q 'AlternativeSelection=1' "$Q/cfg-dead/7zfm-qt/7zfm-qt.conf"
DESC="7zG: Create SFX is disabled without a 7z.sfx next to the program"
check run --keys @wait --screenshot "$Q/sfx0.png" a -ad "$Q/sfx0.7z" "$Q/in/f1.txt"
check grep -qE '^Create SF&X archive \(disabled\)$' "$Q/sfx0.png.txt"
# the Options of Add to Archive
mkdir -p "$Q/prec"; echo 1 > "$Q/prec/f"; touch -d '2026-05-05 10:00:01.123456789' "$Q/prec/f"
addopt() { n=$1; t=$2; k=$3; rm -f "$Q/prec/$n.$t"; run --keys "@wait,@button:Options,@wait$k" --screenshot "$Q/opt-$n.png" a -ad -t$t "$Q/prec/$n.$t" "$Q/prec/f"; }
# (a PNG file's height)
height() { od -An -tu1 -j20 -N4 "$Q/opt-$1.png" | awk '{ print $3 * 256 + $4 }'; }
DESC="Add to Archive: the Options have no gaps for what the format hasn't"
for t in 7z zip gzip wim; do check addopt $t $t ""; done
check test "$(height gzip)" -gt 100 -a "$(height gzip)" -lt "$(height zip)" -a "$(height 7z)" = "$(height zip)" -a "$(height zip)" -lt "$(height wim)"
DESC="Add to Archive: rows follow the timestamp precision, which can be chosen"
check grep -qx "Timestamp precision:" "$Q/opt-7z.png.txt"
check addopt unix zip ",Space,Tab,Down"; check test "$(height unix)" = "$(height gzip)"; check sh -c "! grep -q 'creation time' '$Q/opt-unix.png.txt'"
check addopt back zip ",Space,Tab,Down,Up"; check test "$(height back)" = "$(height zip)"; check grep -q 'creation time' "$Q/opt-back.png.txt"
check addopt sec zip ",Space,Tab,Down,@button:OK,@wait,@button:OK,@wait"
if [ -n "$SEVENZZ" ]; then check sh -c "'$SEVENZZ' l -slt '$Q/prec/sec.zip' | grep -q '^Modified = .*:01$'"; fi
DESC="7zG: Create SFX works with one, and one in the current folder isn't used"
mkdir -p "$Q/bin" "$Q/da" && cp "$APP" "$Q/bin/7zfm-qt" && echo "the module" > "$Q/bin/7z.sfx"
echo "not the module" > "$Q/da/7z.sfx"
(cd "$Q/da" && run --keys @wait --screenshot "$Q/sfx2.png" a -ad "$Q/sfx2.7z" "$Q/in/f1.txt") || true
check grep -qE '^Create SF&X archive \(disabled\)$' "$Q/sfx2.png.txt"
(cd "$Q/da" && timeout 60 "$Q/bin/7zfm-qt" --keys @wait --screenshot "$Q/sfx1.png" a -ad "$Q/sfx1.7z" "$Q/in/f1.txt" >/dev/null 2>&1) || true
check grep -qE '^Create SF&X archive$' "$Q/sfx1.png.txt"
(cd "$Q/da" && timeout 60 "$Q/bin/7zfm-qt" a -sfx "$Q/sfx1.exe" "$Q/in/f1.txt" >/dev/null 2>&1) || true
check sh -c "head -n 1 '$Q/sfx1.exe' | grep -qx 'the module'"
check sh -c "'$SEVENZZ' e -so '$Q/sfx1.exe' f1.txt 2>/dev/null | grep -qx 'file 1'"
rm -f "$Q/da/7z.sfx"
rm -rf "$Q/bin"

# File > Diff, with a program that writes down its arguments
mkdir -p "$Q/da" "$Q/db" "$Q/cfg-diff1/7zfm-qt" "$Q/cfg-diff2/7zfm-qt"
for i in "1 a" 2 3; do echo a > "$Q/da/$i.txt"; echo b > "$Q/db/$i.txt"; done
printf '#!/bin/sh\nprintf "%%s\\n" "$@" > "%s"\n' "$Q/diff.txt" > "$Q/differ.sh"
chmod +x "$Q/differ.sh"
printf '[Software]\n7-Zip\\FM\\Diff=%s --opt\n' "$Q/differ.sh" > "$Q/cfg-diff1/7zfm-qt/7zfm-qt.conf"
printf '[MainWindow]\nNumPanels=2\n\n[Software]\n7-Zip\\FM\\PanelPath1=%s\n7-Zip\\FM\\Diff=%s --opt\n' "$Q/db/" "$Q/differ.sh" > "$Q/cfg-diff2/7zfm-qt/7zfm-qt.conf"
diffed() { n=$1; shift; rm -f "$Q/diff.txt"; env XDG_CONFIG_HOME="$Q/cfg-diff$n" timeout 60 "$APP" "$Q/da/" "$@" --screenshot "$Q/diff.png" >/dev/null 2>&1; }
DESC="GUI: Diff compares the two selected files"
check diffed 1 --keys "Home,Shift+Down,Alt+F,F,@sleep:1000"
printf '%s\n' --opt "$Q/da/1 a.txt" "$Q/da/2.txt" > "$Q/diff-want.txt"
check cmp -s "$Q/diff.txt" "$Q/diff-want.txt"
DESC="GUI: Diff takes them in the list's order, whatever order the folder has"
for d in "1 2" "2 1"; do
  rm -rf "$Q/dc" && mkdir "$Q/dc" && for i in $d; do echo $i > "$Q/dc/$i.txt"; done
  rm -f "$Q/diff.txt"
  check env XDG_CONFIG_HOME="$Q/cfg-diff1" timeout 60 "$APP" "$Q/dc/" --keys "Home,Shift+Down,Alt+F,F,@sleep:1000" --screenshot "$Q/diff.png"
  printf '%s\n' --opt "$Q/dc/1.txt" "$Q/dc/2.txt" > "$Q/diff-want.txt"
  check cmp -s "$Q/diff.txt" "$Q/diff-want.txt"
done
DESC="GUI: two panels: Diff compares the selected file with the other panel's of that name"
check diffed 2 --keys "@select:3.txt,Alt+F,F,@sleep:1000"
printf '%s\n' --opt "$Q/da/3.txt" "$Q/db/3.txt" > "$Q/diff-want.txt"
check cmp -s "$Q/diff.txt" "$Q/diff-want.txt"
DESC="GUI: two panels: Diff compares the one selected in each"
check diffed 2 --keys "@select:3.txt,Tab,@select:2.txt,Alt+F,F,@sleep:1000"
printf '%s\n' --opt "$Q/db/2.txt" "$Q/da/3.txt" > "$Q/diff-want.txt"
check cmp -s "$Q/diff.txt" "$Q/diff-want.txt"
DESC="GUI: Diff is disabled with one file and no other panel, or with nothing selected"
check diffed 1 --keys "@select:3.txt,Alt+F"
check grep -qxF 'Di&ff (disabled)' "$Q/diff.png.txt"
check diffed 2 --keys "Alt+F"
check grep -qxF 'Di&ff (disabled)' "$Q/diff.png.txt"
DESC="GUI: Diff isn't in the menu with no program set"
check sel "$Q/da/" --keys "Alt+F" --screenshot "$Q/diff-none.png"
check sh -c "test -s '$Q/diff-none.png.txt' && ! grep -q 'Di&ff' '$Q/diff-none.png.txt'"
DESC="GUI: Diff starts a program whose path has a space, as Browse gives it"
mkdir -p "$Q/my tools" "$Q/cfg-diff3/7zfm-qt" && cp "$Q/differ.sh" "$Q/my tools/"
printf '[Software]\n7-Zip\\FM\\Diff=%s\n' "$Q/my tools/differ.sh" > "$Q/cfg-diff3/7zfm-qt/7zfm-qt.conf"
check diffed 3 --keys "Home,Shift+Down,Alt+F,F,@sleep:1000"
printf '%s\n' "$Q/da/1 a.txt" "$Q/da/2.txt" > "$Q/diff-want.txt"
check cmp -s "$Q/diff.txt" "$Q/diff-want.txt"
DESC="GUI: View and Edit start such a program too"
for k in "F3 Viewer" "F4 Editor"; do
  printf '[Software]\n7-Zip\\FM\\%s=%s\n' "${k#* }" "$Q/my tools/differ.sh" > "$Q/cfg-diff3/7zfm-qt/7zfm-qt.conf"
  check diffed 3 --keys "@select:2.txt,${k% *},@sleep:1000"
  check sh -c "test \"\$(cat '$Q/diff.txt')\" = '$Q/da/2.txt'"
done
DESC="GUI: Diff says when its program can't start"
sed -i 's/differ.sh/nothing.sh/' "$Q/cfg-diff1/7zfm-qt/7zfm-qt.conf"
check diffed 1 --keys "Home,Shift+Down,Alt+F,F,@wait"
check grep -qxF 'Cannot start editor.' "$Q/diff.png.txt"

fi  # select

if part view; then
# Options > Settings > Alternative selection mode
ALT="$Q/alt"; mkdir -p "$ALT/cfg/7zfm-qt" "$ALT/d" "$ALT/out"
for i in 1 2 3 4 5; do echo $i > "$ALT/d/f$i.txt"; done
printf '[Software]\n7-Zip\\FM\\AlternativeSelection=1\n' > "$ALT/cfg/7zfm-qt/7zfm-qt.conf"
alt() { env XDG_CONFIG_HOME="$ALT/cfg" timeout 60 "$APP" "$ALT/d/" "$@" --screenshot "$ALT/s.png" >/dev/null 2>&1; }
# the names with their marks: * selected, > the cursor
marks() { tail -n +2 "$1" | cut -f1 | sed 's/\.txt//' | paste -sd' '; }
altlist() { DESC="Alternative selection: $1"; rm -f "$ALT/l"; check alt --keys "$2,@list:$ALT/l"; check test "$(marks "$ALT/l")" = "$3"; }
altlist "a new folder's first item isn't for commands" "@wait" "f1 f2 f3 f4 f5"
altlist "the arrows move the cursor" "Down,Down" "f1 f2 >f3 f4 f5"
altlist "Insert selects and goes on, the arrows leave it" "Insert,Insert,Down,Down" "*f1 *f2 f3 f4 >f5"
altlist "Shift+Down selects, from the first item on" "@shift:Down;Down" "*f1 *f2 >*f3 f4 f5"
altlist "Shift with the arrows goes on the same way over selected ones" "Down,Insert,Up,Up,@shift:Down;Down;Down" "*f1 *f2 *f3 >*f4 f5"
altlist "Shift+Down deselects from a selected one" "Ctrl+A,Down,Shift+Down,Down" "*f1 f2 f3 >*f4 *f5"
altlist "Shift+End" "Down,Down,Shift+End" "f1 f2 *f3 *f4 >*f5"
altlist "Ctrl+Space" "Down,Ctrl+Space" "f1 >*f2 f3 f4 f5"
altlist "a click only moves the cursor" "Insert,@click:f4.txt" "*f1 f2 f3 >f4 f5"
altlist "Ctrl+click" "@ctrl+click:f2.txt,@ctrl+click:f4.txt" "f1 *f2 f3 >*f4 f5"
altlist "Ctrl+click deselects" "Ctrl+A,@ctrl+click:f2.txt" "*f1 >f2 *f3 *f4 *f5"
altlist "Shift+click selects from the last click, and only these" "Insert,@click:f2.txt,@shift+click:f4.txt" "f1 *f2 *f3 >*f4 f5"
altlist "a click beside the items" "Insert,@click:f4.txt,@click:" "*f1 f2 f3 f4 f5"
altlist "the invert and mask commands" "Insert,Num+*" "f1 >*f2 *f3 *f4 *f5"
altlist "the icon view" "Ctrl+1,Insert,Right,@ctrl+click:f5.txt" "*f1 f2 f3 f4 >*f5"
DESC="Alternative selection: F5 copies the selected items, not the cursor's"
check alt --keys "Insert,Insert,Down,F5,Ctrl+A,@type:$ALT/out/,Return,@wait"
check test "$(ls "$ALT/out" | paste -sd' ')" = "f1.txt f2.txt"
DESC="Alternative selection: F5 copies the cursor's item if none is selected"
check alt --keys "Down,Down,Down,F5,Ctrl+A,@type:$ALT/out/,Return,@wait"
check test "$(ls "$ALT/out" | paste -sd' ')" = "f1.txt f2.txt f4.txt"
cp -r "$ALT/d" "$ALT/d0"
altlist "renaming keeps the selection" "Insert,Insert,@action:rename:f9.txt,@wait" "*f1 *f2 f4 f5 >f9"
altlist "renaming a selected item too" "Insert,Insert,Up,@action:rename:f0.txt,@wait" ">*f0 *f1 f4 f5 f9"
rm -rf "$ALT/d"; mv "$ALT/d0" "$ALT/d"
altlist "Select All in the icon view" "Ctrl+1,Ctrl+A" "*f1 *f2 *f3 *f4 *f5"
DESC="Alternative selection: Enter on .. goes up, with others selected"
printf '7-Zip\\FM\\ShowDots=1\n' >> "$ALT/cfg/7zfm-qt/7zfm-qt.conf"; rm -f "$ALT/l" "$WORK/opened.txt"
check alt --keys "Down,Insert,Insert,Home,Return,@list:$ALT/l"
check grep -q "^>*d	" "$ALT/l"; check test ! -e "$WORK/opened.txt"
sed -i '/ShowDots/d' "$ALT/cfg/7zfm-qt/7zfm-qt.conf"
DESC="Alternative selection: Diff takes the file of the same name, not the other panel's cursor"
mkdir -p "$ALT/e" "$ALT/cfg2/7zfm-qt"; cp "$ALT/d"/* "$ALT/e/"
printf '#!/bin/sh\nprintf "%%s\\n" "$@" > "%s"\n' "$ALT/diff.txt" > "$ALT/differ.sh"; chmod +x "$ALT/differ.sh"
printf '[MainWindow]\nNumPanels=2\n\n[Software]\n7-Zip\\FM\\AlternativeSelection=1\n7-Zip\\FM\\PanelPath1=%s\n7-Zip\\FM\\Diff=%s\n' "$ALT/e/" "$ALT/differ.sh" > "$ALT/cfg2/7zfm-qt/7zfm-qt.conf"
check env XDG_CONFIG_HOME="$ALT/cfg2" timeout 60 "$APP" "$ALT/d/" --keys "Tab,Down,Down,Down,Tab,Down,Alt+F,F,@sleep:1000" --screenshot "$ALT/s.png"
check test "$(cat "$ALT/diff.txt")" = "$(printf '%s\n' "$ALT/d/f2.txt" "$ALT/e/f2.txt")"
DESC="Alternative selection: another Delete doesn't delete the next item"
cp -r "$ALT/d" "$ALT/keep"
check alt --keys "Down,Shift+Delete,Return,@wait,Shift+Delete,Return,@wait"
check test "$(ls "$ALT/d" | paste -sd' ')" = "f1.txt f3.txt f4.txt f5.txt"

DESC="Help > Contents (F1) opens 7-Zip's manual in the browser"
rm -f "$WORK/opened.txt"; check run "$Q/" --keys "F1,@sleep:500" --screenshot "$Q/help.png"
check grep -qx 'https://7-zip.opensource.jp/chm/fm/index.htm' "$WORK/opened.txt"; rm -f "$WORK/opened.txt"

# View > Toolbars
TB="$Q/toolbars"; mkdir -p "$TB"
bars() { rm -f "$TB/s.png.main.txt"; env XDG_CONFIG_HOME="$TB/cfg" timeout 60 "$APP" "$Q/" --keys "${1:-@wait}" --screenshot "$TB/s.png" >/dev/null 2>&1; }
shown() { grep -x 'toolbar: .*\|Up One Level\|Add\|Test\|Copy\|Info' "$TB/s.png.main.txt" | paste -sd'|'; }
M="Alt+V,Up,Up,Up,Up,Up,Up,Up,Right"
DESC="View > Toolbars: both, with text, to begin with"
check bars; check test "$(shown)" = "toolbar: normal text|Up One Level|Add|Test|Copy|Info"
DESC="View > Toolbars: large buttons and no text, kept for the next start"
check bars "$M,Down,Down,Return,$M,Down,Down,Down,Return,@wait"; check test "$(shown)" = "toolbar: large icons|Up One Level|Add|Test|Copy|Info"
check bars "@wait,@close"; check bars; check test "$(shown | cut -d'|' -f1)" = "toolbar: large icons"
check grep -q 'Toolbars=14$' "$TB/cfg/7zfm-qt/7zfm-qt.conf"
check bars "$M,Down,Down,Return,$M,Down,Down,Down,Return,@wait"; check test "$(shown | cut -d'|' -f1)" = "toolbar: normal text"
DESC="View > Toolbars: each of the two off and on"
check bars "$M,Return,@wait"; check test "$(shown)" = "toolbar: normal text|Up One Level|Copy|Info"
check bars "$M,Down,Return,@wait"; check test "$(shown)" = ""
check bars "$M,Return,@wait"; check test "$(shown)" = "toolbar: normal text|Add|Test"
check bars "$M"; check grep -qxF 'Archive Toolbar (checked)' "$TB/s.png.txt"; check grep -qxF 'Standard Toolbar' "$TB/s.png.txt"

# View > Folders History: the folders shown, and the deleted ones stay out
H="$Q/hist"; mkdir -p "$H/one" "$H/two" "$H/cfg/7zfm-qt"
printf '[MainWindow]\nNumPanels=2\n\n[Software]\n7-Zip\\FM\\PanelPath1=%s\n' "$H/two/" > "$H/two.conf"
visit="@select:one,Return,Backspace,@select:two,Return"  # two, here, one
hist() { rm -rf "$H/s.png.txt" "$H/cfg"; mkdir -p "$H/cfg/7zfm-qt"; if [ -n "${TWO:-}" ]; then cp "$H/two.conf" "$H/cfg/7zfm-qt/7zfm-qt.conf"; fi
  env XDG_CONFIG_HOME="$H/cfg" timeout 60 "$APP" "$H/" --keys "$visit,$1" --screenshot "$H/s.png" >/dev/null 2>&1; }
paths() { grep "^$H/" "$H/s.png.txt" | sed "s#^$H/##; s#: \$##" | paste -sd'|'; }
DESC="Folders History: Alt+F12 lists the folders, the last one first"
check hist "Alt+F12"; check test "$(paths)" = "two/||one/"
DESC="Folders History: Enter opens one"
check hist "Alt+F12,End,Return,Alt+F12"; check test "$(paths)" = "one/|two/|"
DESC="Folders History: Delete takes them out, also if none is opened"
check hist "Alt+F12,End,Delete,Escape,Alt+F12"; check test "$(paths)" = "two/|"
check hist "Alt+F12,Down,Delete,Return,Alt+F12"; check test "$(paths)" = "one/|two/"
DESC="Folders History: the deleted ones are out of both panels, and of the settings"
TWO=1; check hist "Alt+F12,End,Delete,Escape,Tab,Alt+F12"; check test "$(paths)" = "two/|"
check hist "Alt+F12,End,Delete,Escape,@wait,@close"; TWO=
check grep -q "FolderHistory=.*$H/two/" "$H/cfg/7zfm-qt/7zfm-qt.conf"; check sh -c "! grep 'FolderHistory=' '$H/cfg/7zfm-qt/7zfm-qt.conf' | grep -q '$H/one/'"
DESC="Folders History: the root folder, whose path is empty, has a name and opens"
check hist 'Ctrl+\,Alt+F12,Down,Return,@wait,Alt+F12'; check grep -q "^Computer: " "$H/s.png.txt"
check hist 'Ctrl+\,Alt+F12,Down,Return,@wait,Alt+F12,Down,Return,@wait,Alt+F12'; check sh -c "head -n 1 '$H/s.png.txt' | grep -q '^Computer: '"
DESC="Folders History: all deleted"
check hist "Alt+F12,Ctrl+A,Delete,Delete,Return,Escape,Backspace,Alt+F12"; check test "$(paths)" = ""
DESC="Folders History: Ctrl+C copies the selected paths"
check hist "Alt+F12,Ctrl+A,Ctrl+C,@clipboard:$H/clip"; check test "$(cat "$H/clip")" = "$(printf '%s\n' "$H/two/" "$H/" "$H/one/")"

# File > Comment on ordinary files: descript.ion
CM="$Q/comments"; mkdir -p "$CM/sub"; for i in a.txt A.txt "b c.txt" sub/s.txt; do echo 1 > "$CM/$i"; done; echo 1 > "$CM/$(printf 'caf\351')"
ION="$CM/descript.ion"
comment() { timeout 60 "$APP" "$CM/" --select "$1" --keys "Ctrl+Z,Ctrl+A,${2:+@type:$2,}${3:-Return},@wait,@list:$CM.list" --screenshot "$CM.png" >/dev/null 2>&1; }
# the list's Comment column for an item
commented() { awk -F '\t' -v n="$1" 'NR == 1 { for (i = 1; i <= NF; i++) if ($i == "Comment") c = i } { sub(/^[*>]*/, "", $1) } $1 == n { print $c }' "$CM.list"; }
DESC="Comment: written to descript.ion, and shown"
check comment "b c.txt" "two words"; check test "$(cat "$ION")" = "$(printf '"b c.txt" two words\r')"; check test "$(commented "b c.txt")" = "two words"
DESC="Comment: names that differ in case are different files"
check comment a.txt small; check comment A.txt big; check test "$(commented a.txt)/$(commented A.txt)" = "small/big"
DESC="Comment: changing one leaves the other lines as they are"
printf 'z.txt Zulu\004\302\r\n\r\na.txt  one\r\ncaf\351 caf\351\r\n"b c.txt" x y\r\na.txt again' > "$ION"; chmod 640 "$ION"
check comment a.txt new; printf 'z.txt Zulu\004\302\r\n\r\na.txt new\r\ncaf\351 caf\351\r\n"b c.txt" x y\r\n' > "$CM.want"
check cmp "$ION" "$CM.want"; check test "$(stat -c %a "$ION")" = 640; check test "$(ls -A "$CM" | wc -l)" = 6
DESC="Comment: Escape and the same comment again change nothing"
touch -d 2020-01-01 "$ION"; check comment a.txt other Escape; check comment a.txt new; check test "$(date -r "$ION" +%Y)" = 2020
DESC="Comment: an empty one removes it, and the file with the last one"
printf 'a.txt one\n"b c.txt" two\n' > "$ION"; check comment a.txt "" Delete,Return; check test "$(cat "$ION")" = '"b c.txt" two'
check comment "b c.txt" "" Delete,Return; check test ! -e "$ION"
DESC="Comment: a file that isn't ASCII gets UTF-8's mark, as upstream's"
check comment a.txt "né"; check test "$(od -An -tx1 "$ION" | tr -d ' \n')" = "efbbbf0d0a612e747874206ec3a90d0a"; check comment A.txt b; check test "$(commented a.txt)/$(commented A.txt)" = "né/b"
DESC="Comment: a descript.ion that can't be read isn't overwritten"
printf '\377\376a\0.\0' > "$ION"; cp "$ION" "$CM.want"; check comment a.txt x; check cmp "$ION" "$CM.want"; check grep -q "not supported" "$CM.png.txt"
DESC="Comment: a link to another place's descript.ion stays one"
echo "a.txt one" > "$CM.real"; ln -sf "$CM.real" "$ION"; check comment a.txt two; check test -L "$ION"; check test "$(cat "$CM.real")" = "a.txt two"
if [ "$(id -u)" != 0 ]; then
  DESC="Comment: a read-only descript.ion stays as it is"
  rm -f "$CM.png.txt"; chmod 444 "$CM.real"; check comment a.txt three; check test "$(cat "$CM.real")" = "a.txt two"; check test -s "$CM.png.txt"
else
  echo "SKIP: comment in a read-only descript.ion (root writes any file)"
fi
rm "$ION"
DESC="Comment: a name with a quotation mark has none"
echo 1 > "$CM/q\"q"; rm -f "$CM.png.txt"; check comment 'q"q' x; check test ! -e "$ION"; check grep -q "not supported" "$CM.png.txt"; rm "$CM/q\"q"

# Tools > Delete Temporary Files. (Not 7zO.*, which a start cleans up)
TMPF="$Q/cache-temp/7zfm-qt/7zfm-qt"; A1=7zO11111111 A2=7zE22222222 A3=7zO33333333 LN=7zO44444444
temps() {
  chmod -R u+rwx "$Q/cache-temp" 2>/dev/null || true; rm -rf "$Q/cache-temp"; mkdir -p "$TMPF/$A1" "$TMPF/$A2/sub/ro" "$TMPF/$A3" "$TMPF/other" "$TMPF/7zOlder" "$Q/precious"
  echo one > "$TMPF/$A1/one.txt"; echo 2 > "$TMPF/$A2/sub/ro/two.txt"; echo 3 > "$TMPF/$A2/three.txt"; echo p > "$Q/precious/p.txt"
  chmod 500 "$TMPF/$A2/sub/ro"; ln -s "$Q/precious" "$TMPF/$LN"
  touch -d 2020-01-01 "$TMPF/$A1"; touch -d 2021-01-01 "$TMPF/$A2"; touch -d 2022-01-01 "$TMPF/$A3"
}
temp() { rm -f "$Q/temp.png.txt"; env XDG_CACHE_HOME="$Q/cache-temp" timeout 60 "$APP" "$Q/" --action tempfiles "$@" --screenshot "$Q/temp.png" >/dev/null 2>&1; }
left() { ls "$TMPF" | grep '^7z[EO][0-9]' | paste -sd' '; }
DESC="Delete Temporary Files: lists 7-Zip's, the oldest first"
temps; check temp
check test "$(grep -o '^7z[^:]*: 20..' "$Q/temp.png.txt" | head -n 3 | paste -sd' ')" = "$A1: 2020 $A2: 2021 $A3: 2022"
check sh -c "! grep -q 'other\|7zOlder' '$Q/temp.png.txt'"
DESC="Delete Temporary Files: opens a folder, and goes back to it"
check temp --keys "Return"; check grep -q '^one.txt: ' "$Q/temp.png.txt"
check temp --keys "Down,Return,Backspace,Delete,Return,@sleep:300"; check test "$(left)" = "$A1 $A3 $LN"
DESC="Delete Temporary Files: No leaves them, and a second Delete doesn't take the next"
temps; check temp --keys "Delete,Escape,@sleep:300"; check test "$(left)" = "$A2 $A1 $A3 $LN"
check temp --keys "Delete,Return,@sleep:300,Delete,Return,@sleep:300"; check test "$(left)" = "$A2 $A3 $LN"
DESC="Delete Temporary Files: a link isn't opened, and its folder isn't deleted"
temps; check temp --keys "End,Return,@sleep:300"; check grep -q "link opening was blocked" "$Q/temp.png.txt"
check temp --keys "Ctrl+A,Delete,Return,@sleep:500"; check test "$(left)" = ""; check test -e "$Q/precious/p.txt"; check test -d "$TMPF/other"
DESC="Delete Temporary Files: a file that a program has open stays"
temps; sleep 60 < "$TMPF/$A1/one.txt" & HOLD=$!
check temp --keys "Delete,Return,@sleep:500"; kill $HOLD; check test -e "$TMPF/$A1/one.txt"; check grep -q "busy" "$Q/temp.png.txt"
# the same with a link to the cache folder
temps; mv "$Q/cache-temp" "$Q/cache-real"; ln -s cache-real "$Q/cache-temp"; sleep 60 < "$TMPF/$A1/one.txt" & HOLD=$!
check temp --keys "Delete,Return,@sleep:500"; kill $HOLD; check test -e "$TMPF/$A1/one.txt"; rm "$Q/cache-temp"; mv "$Q/cache-real" "$Q/cache-temp"
DESC="Delete Temporary Files: Shift+Enter opens a file outside"
temps; rm -f "$WORK/opened.txt"; check temp --keys "Return,Shift+Return,@sleep:500"; check grep -q "one.txt" "$WORK/opened.txt"; rm -f "$WORK/opened.txt"
chmod -R u+rwx "$Q/cache-temp"
fi  # view

if part net; then
# the network: addresses, and the Network folder with what Avahi and GVfs find
if [ -n "${FAKE_KIOFUSE:-}" ] && command -v dbus-run-session >/dev/null 2>&1; then
NW="$Q/net"; mkdir -p "$NW/kde" "$NW/gtk" "$NW/none" "$NW/root/share dir" "$NW/bin"; echo 1 > "$NW/root/n.txt"; cp "$Q/good.zip" "$NW/root/"
printf '[D-BUS Service]\nName=org.kde.KIOFuse\nExec=%s\n' "$FAKE_KIOFUSE" > "$NW/kde/org.kde.KIOFuse.service"
printf '[D-BUS Service]\nName=org.freedesktop.Avahi\nExec=%s avahi\n' "$FAKE_KIOFUSE" > "$NW/gtk/org.freedesktop.Avahi.service"
cp "$NW/gtk/org.freedesktop.Avahi.service" "$NW/kde/"
# a bus of its own, without the services that are installed here
mkdir -p "$NW/off"; printf '[D-BUS Service]\nName=org.freedesktop.Avahi\nExec=/bin/false\n' > "$NW/off/org.freedesktop.Avahi.service"
for i in kde gtk none off; do
  echo "<busconfig><type>session</type><listen>unix:tmpdir=/tmp</listen><servicedir>$NW/$i</servicedir><policy context='default'><allow send_destination='*' eavesdrop='true'/><allow eavesdrop='true'/><allow own='*'/></policy></busconfig>" > "$NW/$i.conf"
done
# GVfs: only smb://server/share can be mounted
cat > "$NW/bin/gio" <<EOF
#!/bin/sh
echo "\$*" >> "\$GIO_LOG"
case "\$*" in
"mount smb://server/share"*) ;;
"info smb://server/share"*) echo "display name: x"; echo "local path: $NW/root\$(echo "\${2#smb://server/share}" | sed 's/%20/ /g')" ;;
"info smb://server/") echo "display name: server" ;;
*" smb://nogvfs/"*) [ "\$1" = mount ] && echo "gio: \$2: volume doesn’t implement mount" >&2 || echo "gio: \$2: Operation not supported" >&2; exit 2 ;;
"mount smb://oldnas/"*) echo "gio: \$2: Failed to mount Windows share: Operation not supported" >&2; exit 2 ;;
"mount smb://nofuse/"*) ;;
"info smb://nofuse/"*) echo "display name: x" ;;
"list -u smb://server/") echo "smb://server/share"; echo "smb://server/my%20files" ;;
*) echo "gio: \$2: no such server" >&2; exit 2 ;;
esac
EOF
chmod +x "$NW/bin/gio"
# net <kde|gtk|none|off> <folder> <keys>: with that desktop's services only. Each
# has its own output: the list in $L, a dialog in $S.txt, gio's calls in $G
OLDL=$L; NN=0
net() {
  d=$1; NN=$((NN + 1)); S="$NW/s$NN.png"; G="$NW/gio$NN"; L="$NW/l$NN"
  env GIO_LOG="$G" FAKE_KIOFUSE_ROOT="$NW/root" PATH="$NW/bin:$PATH" XDG_CONFIG_HOME="$NW/cfg" \
    dbus-run-session --config-file="$NW/$d.conf" -- sh -c 'DBUS_SYSTEM_BUS_ADDRESS=$DBUS_SESSION_BUS_ADDRESS timeout 60 env PATH="${NOGIO:-$PATH}" "$@" >/dev/null 2>&1' sh "$APP" "$2" --keys "$3,@list:$L" --screenshot "$S"
}
DESC="Network: an address opens through kio-fuse, a folder or an archive"
check net kde "smb://server/share/" "@wait"; check test "$(listed)" = "share dir good.zip n.txt"; check test ! -e "$G"
check net kde "$Q/" "Ctrl+L,Ctrl+A,@type:smb://server/share/good.zip,Return,@wait"; check grep -q "f3.txt" "$L"
DESC="Network: one that can't be opened says why, and the folder stays"
check net kde "$NW/root/" "Ctrl+L,Ctrl+A,@type:smb://me:secret@other/,Return,@wait"; check grep -q "kio-fuse: .*failed to mount" "$S.txt"; check test ! -e "$G"
check net kde "$NW/root/" "Ctrl+L,Ctrl+A,@type:smb://other/,Return,@wait,Return,@wait"; check test "$(listed)" = "share dir good.zip n.txt"
DESC="Network: an archive there whose password isn't given leaves the list and the folder the same"
"$SEVENZZ" a -pSECRET -mhe=on "$NW/root/enc.7z" "$NW/root/n.txt" >/dev/null
check net kde "$NW/root/" "Ctrl+L,Ctrl+A,@type:smb://server/share/enc.7z,Return,@wait,Escape,@wait,Escape,@wait"; check grep -q "Devices" "$L"; mv "$NW/root/enc.7z" "$NW/"
DESC="Network: other addresses aren't servers"
check net gtk "$Q/" "Ctrl+L,Ctrl+A,@type:file:///etc,Return,@wait"; check grep -q "Devices" "$L"; check test ! -e "$G"
DESC="Network: without kio-fuse, through GVfs"
check net gtk "smb://server/share/share dir" "@wait,@action:up,@wait"; check test "$(listed)" = "share dir good.zip n.txt"
check net gtk "$Q/" "Ctrl+L,Ctrl+A,@type:dav://me:secret@other/x,Return,@wait"; check grep -q "no such server" "$S.txt"; check sh -c "! grep -q secret '$G' '$S.txt'"
DESC="Network: with neither of them, it says to install one, and the folder stays"
need() { check grep -qxF 'To open network folders, install kio-fuse or GVfs.' "$S.txt"; check test "$(grep -c "gio\|kio-fuse: " "$S.txt")" = 0; }
for u in smb://nogvfs/ smb://nogvfs/share smb://nofuse/share; do check net none "$NW/root/" "Ctrl+L,Ctrl+A,@type:$u,Return,@wait"; need; done
NOGIO=/nonexistent; export NOGIO; check net none "smb://server/share" "@wait"; unset NOGIO; need
check net none "$NW/root/" "Ctrl+L,Ctrl+A,@type:smb://nogvfs/,Return,@wait,Return,@wait"; check test "$(listed)" = "share dir good.zip n.txt"
DESC="Network: an error of GVfs is shown alone"
check net none "$Q/" "Ctrl+L,Ctrl+A,@type:smb://other/x,Return,@wait"; check grep -q "no such server" "$S.txt"; check sh -c "! grep -q 'kio-fuse\|KIOFuse' '$S.txt'"
check net none "$Q/" "Ctrl+L,Ctrl+A,@type:smb://oldnas/x,Return,@wait"; check grep -q "Failed to mount Windows share" "$S.txt"; check sh -c "! grep -q 'install' '$S.txt'"
DESC="Network: the servers that Avahi finds, each once"
check net kde "$Q/" "Ctrl+L,Ctrl+A,@type:network:/,Return,@wait"; check test "$(sed 1d "$L" | sed 's/^[*]//' | cut -f1,2 | tr '\t' '|' | paste -sd' ')" = "NAS (smb)|smb://server/ NAS (webdav)|webdav://server:8080/dav%20dir"
DESC="Network: it is in the Computer folder, and a server opens"
check net kde "/" "@action:up,@wait,@select:Network,Return,@wait,@select:NAS (smb),Return,@wait"; check test "$(listed)" = "share dir good.zip n.txt"
DESC="Network: GVfs' servers have a folder of their shares"
check net gtk "$Q/" "Ctrl+L,Ctrl+A,@type:network:/,Return,@wait,@select:NAS (smb),Return,@wait"; check test "$(listed)" = "my files share"
check net gtk "smb://server/" "@wait,@select:share,Return,@wait"; check test "$(listed)" = "share dir good.zip n.txt"
if command -v python3 >/dev/null 2>&1; then
  DESC="Network: the computers that answer WS-Discovery, without Avahi"
  : > "$NW/wsd.log"; python3 -I "$SRC/tests/fake_wsd.py" "$NW/wsd.log" > "$NW/wsd" & WSD=$!
  for i in 1 2 3 4 5 6 7 8 9 10; do [ -s "$NW/wsd" ] || sleep 0.3; done; export Z7QT_TEST_WSD="$(cat "$NW/wsd")"
  check net none "/" "@action:up,@wait,@select:Network,Return,@wait"; check test "$(sed 1d "$L" | sed 's/^[*]//' | cut -f1,2 | tr '\t' '|' | paste -sd' ')" = "127.0.0.2 (smb)|smb://127.0.0.2/ PI-BOX (smb)|smb://127.0.0.1/"
  DESC="Network: only the computer that answers is asked for its name, once"
  check test "$(cat "$NW/wsd.log")" = "127.0.0.1 /x Get"
  DESC="Network: with Avahi, what both find is there once"
  check net gtk "$Q/" "Ctrl+L,Ctrl+A,@type:network:/,Return,@wait"; check test "$(sed 1d "$L" | sed 's/^[*]//' | cut -f1 | paste -sd'|')" = "127.0.0.2 (smb)|NAS (smb)|NAS (webdav)|PI-BOX (smb)"
  export Z7QT_TEST_WSD=127.0.0.1:9; kill $WSD
fi
DESC="Network: with nothing found and no Avahi, the folder is empty, without a message"
for i in none off; do
  check net $i "/" "@action:up,@wait,@select:Network,Return,@wait"; check test "$(cat "$L")" = "Name	Path	"; check test ! -e "$S.txt"
done
L=$OLDL
else
  echo "SKIP: network folder (no dbus-run-session)"
fi
fi  # net

if part menu; then
# the items' context menu (src/ui/ItemMenu.cpp)
menu() { n=$1; shift; sel "$@" --screenshot "$Q/menu-$n.png"; X="$Q/menu-$n.png.txt"; }
on() { grep -qE "^$1(	.*)?\$" "$X"; }
off() { grep -qE "^$1(	.*)? \\(disabled\\)\$" "$X"; }
folder menu1; mkdir -p "$F/sub"; cp "$Q/good.zip" "$F/"
DESC="GUI: a right click on a file shows its menu"
check menu 1 "$F/" --keys "@rclick:f2.txt"
check on "7-Zip"; check on "&Open"; check on "Rena&me"; check on "&Delete"; check on "CRC"; check on "&Split file[.]*"; check on "P&roperties"; check on "Comme&nt[.]*"
check sh -c "! grep -q 'E&xit' '$X'"
check grep -q "^&View	F3$" "$X"
DESC="GUI: the 7-Zip menu of a text file only adds it to archives"
check menu 2 "$F/" --keys "@rclick:f2.txt,Down,Right"
printf '%s\n' "Add to archive..." "Compress and email..." 'Add to "f2.7z"' 'Compress to "f2.7z" and email' 'Add to "f2.zip"' 'Compress to "f2.zip" and email' > "$Q/menu-want.txt"
check cmp -s "$X" "$Q/menu-want.txt"
DESC="GUI: the 7-Zip menu of an archive opens, extracts and tests it too"
check menu 3 "$F/" --keys "@rclick:good.zip,Down,Right"
printf '%s\n' "Open archive" "Open archive" "Extract files..." "Extract Here" 'Extract to "good/"' "Test archive" "Add to archive..." "Compress and email..." 'Add to "good_2.7z"' 'Compress to "good_2.7z" and email' 'Add to "good_2.zip"' 'Compress to "good_2.zip" and email' > "$Q/menu-want.txt"
check cmp -s "$X" "$Q/menu-want.txt"
DESC="GUI: the 7-Zip menu's commands work: Extract to, Open archive, Add to"
check menu 4 "$F/" --keys "@rclick:good.zip,Down,Right,Down,Down,Down,Down,Return,@wait"
check cmp -s "$F/good/f3.txt" "$Q/in/f3.txt"
check menu 5 "$F/" --keys "@rclick:good.zip,Down,Right,Return,@wait,F5"
check grep -q '^Files: 5 ' "$X"
check menu 6 "$F/" --keys "@click:f1.txt,Shift+Down,@rclick:f2.txt,Down,Right,Down,Down,Return,@wait"
check test "$("$SEVENZZ" l -ba -slt "$F/menu1.7z" | grep '^Path = ' | xargs)" = "Path = f1.txt Path = f2.txt"
rm -rf "$F/good" "$F/menu1.7z"
DESC="GUI: Open archive has a menu of the formats to take it for"
cat "$Q/good.zip" > "$Q/inner.bin"; { head -c 5000 /dev/zero; cat "$Q/inner.bin"; } > "$F/blob.bin"
check menu as1 "$F/" --keys "@rclick:blob.bin,Down,Right,Down,Right"
check test "$(paste -sd' ' "$X")" = "* # #:e 7z zip cab rar"
check menu as2 "$F/" --keys "@rclick:blob.bin,Down,Right,Down,Right,Down,Return,@wait,@list:$L"; check grep -q '[.]zip	' "$L"
check menu as3 "$F/" --keys "@rclick:good.zip,Down,Right,Down,Right,Down,Down,Down,Down,Return,@wait,@list:$L"; check grep -q '^[*]*f3.txt	' "$L"
check menu as4 "$F/" --keys "@rclick:good.zip,Down,Right,Down,Right,Down,Down,Down,Return,@wait"; check grep -qF "Cannot open file '$F/good.zip' as archive" "$X"
rm "$F/blob.bin" "$Q/inner.bin"
DESC="GUI: CRC > Test archive : Checksum compares the files a checksum file lists"
(cd "$F" && sha256sum f1.txt f2.txt > ok.sha256 && sha256sum f3.txt | sed 's/f3/f1/' > bad.sha256)
crctest() { menu "$1" "$F/" --select "$2" --keys "Alt+F,Up,Up,Up,Up,Up,Right,Up,Return,@wait"; }
check crctest crc1 ok.sha256; check grep -q "There are no errors" "$X"
check crctest crc2 bad.sha256; check grep -q "CRC failed : f1.txt" "$X"
check menu crc3 "$F/" --select sub --keys "Alt+F,Up,Up,Up,Up,Up,Right"; check grep -qxF "Test archive : Checksum (disabled)" "$X"
rm "$F/ok.sha256" "$F/bad.sha256"
DESC="GUI: the 7-Zip menu's commands work on names that aren't UTF-8"
N=$(printf 'caf\351'); F="$Q/menu-enc"; mkdir -p "$F" "$Q/menu-enc2"; cp "$Q/good.zip" "$F/$N.zip"
check menu e1 "$F/" --keys "Ctrl+A,Shift+F10,Down,Right,Down,Down,Down,Down,Down,Return,@wait"
check grep -q "There are no errors" "$X"
check menu e2 "$F/" --keys "Ctrl+A,Shift+F10,Down,Right,Down,Down,Down,Down,Return,@wait"
check cmp -s "$F/$N/f3.txt" "$Q/in/f3.txt"
rm -rf "$F/$N"
check menu e3 "$F/" --keys "Ctrl+A,Shift+F10,Down,Right,Down,Down,Return,@wait,Return,@wait"
check cmp -s "$F/$N/f3.txt" "$Q/in/f3.txt"
rm -rf "$F/$N"
check menu e4 "$F/" --keys "Ctrl+A,Shift+F10,Down,Right,Down,Down,Down,Return,@wait"
check cmp -s "$F/f3.txt" "$Q/in/f3.txt"
F="$Q/menu-enc2"; cp "$Q/in/f1.txt" "$F/$N.txt"; cp "$Q/in/f2.txt" "$F/"
check menu e5 "$F/" --keys "Ctrl+A,Shift+F10,Down,Right,Down,Down,Return,@wait"
mkdir -p "$Q/menu-enc3"; check "$SEVENZZ" x "$F/menu-enc2.7z" -o"$Q/menu-enc3" -bso0
check cmp -s "$Q/menu-enc3/$N.txt" "$Q/in/f1.txt"; check cmp -s "$Q/menu-enc3/f2.txt" "$Q/in/f2.txt"
F="$Q/menu1"
DESC="GUI: the menu acts on the item clicked, not on the one selected before"
check menu 7 "$F/" --keys "@click:f1.txt,@rclick:f4.txt,D,@wait"
check test "$(files "$F")" = "f1.txt f2.txt f3.txt f5.txt good.zip sub"
DESC="GUI: with Shift or Ctrl held too, in each view"
for m in shift ctrl; do for v in 1 2 3 4; do
  folder "mod-$m$v"
  check menu "$m$v" "$F/" --keys "Ctrl+$v,@click:f1.txt,@$m+rclick:f4.txt,D,@wait"
  check test "$(files "$F")" = "f1.txt f2.txt f3.txt f5.txt"
  check menu "$m$v-all" "$F/" --keys "Ctrl+$v,Ctrl+A,@$m+rclick:f2.txt,D,@wait"
  check test "$(files "$F")" = "*"
done; done
F="$Q/menu1"
DESC="GUI: a right click on one of several selected items keeps them"
check menu 8 "$F/" --keys "@click:f1.txt,Shift+Down,@rclick:f1.txt"
check off "&Split file[.]*"; check off "&Link[.]*"; check on "&Delete"
DESC="GUI: a right click beside the items is for the folder, with nothing selected"
check menu 9 "$F/" --keys "@click:f1.txt,@rclick:"
check off "&Open"; check off "Rena&me"; check off "&Delete"; check on "Create Folder"
check sh -c "! grep -q '^7-Zip' '$X'"
check menu 9b "$F/" --keys "@click:f1.txt,@rclick:,Escape,Delete"
check test -f "$F/f1.txt"
DESC="GUI: Properties in the folder's menu is the folder's, not the focused item's"
check menu 9c "$F/" --keys "@click:f2.txt,@rclick:,R,@wait"
check grep -qxF "Name: $F/" "$X"; check sh -c "! grep -q 'f2[.]txt' '$X'"
check menu 9d "$F/" --keys "@rclick:f2.txt,R,@wait"
check grep -qx 'Name: f2.txt' "$X"
check menu 9e "$F/" --keys "@click:f2.txt,@rclick:,Escape,Alt+Return,@wait"
check grep -qx 'Name: f2.txt' "$X"
DESC="GUI: Shift+F10 shows the menu of the selected item, a folder here"
check menu 10 "$F/" --select sub --keys "Shift+F10"
check on "&Open"; check off "&Split file[.]*"
DESC="GUI: in an archive the menu has no 7-Zip menu, and its commands work"
cp "$Q/good.zip" "$Q/menu.zip"
check menu 11 "$Q/menu.zip" --keys "@rclick:f2.txt"
check sh -c "! grep -q '^7-Zip' '$X'"
check on "&Delete"; check on "Comme&nt[.]*"; check off "&Split file[.]*"; check off "&Link[.]*"
check menu 12 "$Q/menu.zip" --keys "@rclick:f2.txt,D,@wait,Return,@wait"
check sh -c "! '$SEVENZZ' l -ba '$Q/menu.zip' | grep -q f2.txt"
DESC="GUI: in a read-only archive the menu greys out what would change it"
{ printf '!<arch>\n'; printf '%-16s%-12s%-6s%-6s%-8s%-10s`\n' f1.txt/ 0 0 0 100644 7; echo 'file 1'; } > "$Q/ro.a"
check menu 13 "$Q/ro.a" --keys "@wait,@rclick:f1.txt"
check off "&Delete"; check off "Rena&me"; check off "&Move To[.]*"; check off "Create Folder"; check on "&Copy To[.]*"
DESC="GUI: a command greyed out in the menu keeps its shortcut"
check menu 14 "$F/" --keys "@rclick:,Escape,@click:f3.txt,Delete"
check test ! -e "$F/f3.txt"
# the File menu (MainWindow::UpdateFileMenu)
DESC="GUI: the File menu greys out what a read-only archive can't do"
check menu file1 "$Q/ro.a" --keys "@wait,Ctrl+A,Alt+F"
for i in "&Delete" "Rena&me" "&Move To[.]*" "Create Folder" "Create File" "Comme&nt[.]*" "&Link[.]*"; do check off "$i"; done
check on "&Open"; check on "&Copy To[.]*"; check on "&View"; check on "E&xit"
DESC="GUI: and not in an archive that can be changed"
check menu file2 "$Q/good.zip" --keys "Ctrl+A,Alt+F"
for i in "&Delete" "Rena&me" "&Move To[.]*" "Create Folder" "Comme&nt[.]*"; do check on "$i"; done
DESC="GUI: in a folder with nothing selected, it has what works on the focused item"
mkdir -p "$Q/menu-file" "$Q/menu-none"; cp "$Q/in/f1.txt" "$Q/menu-file/"
check menu file3 "$Q/menu-file/" --keys "Alt+F"
check on "&Open"; check on "&Edit"; check on "Rena&me"; check on "&Split file[.]*"; check off "&Delete"; check on "Comme&nt[.]*"
DESC="GUI: in an empty folder, only what needs no item"
check menu file4 "$Q/menu-none/" --keys "Alt+F"
check off "&Open"; check off "&View"; check off "Rena&me"; check off "&Delete"; check on "Create Folder"; check on "P&roperties"
DESC="GUI: a command greyed out in the File menu keeps its shortcut"
check menu file5 "$Q/menu-file/" --keys "Alt+F,Escape,Escape,@click:f1.txt,Delete,@wait"
check test ! -e "$Q/menu-file/f1.txt"
DESC="GUI: after one Escape the menu bar still has the focus, and the File menu's shortcuts work"
cp "$Q/in/f1.txt" "$Q/menu-file/"
for i in "Alt+F,Escape,F7=Folder name:" "Alt+V,Escape,F7=Folder name:" "Alt+F,Escape,Shift+F4=File Name:" "Alt+F,Escape,F5=Copy to:"; do
  rm -f "$Q/menu-esc.png.txt"
  check menu esc "$Q/menu-file/" --keys "${i%=*}"
  check grep -qxF "${i#*=}" "$X"
done
# Delete is greyed out in the menu: nothing is selected yet
check menu esc2 "$Q/menu-file/" --keys "Alt+F,Escape,Ctrl+A,Delete,@wait"
check test ! -e "$Q/menu-file/f1.txt"

DESC="GUI: Shift+F4 creates a file, as Ctrl+N does"
mkdir -p "$Q/menu-none"
for i in Shift+F4 Ctrl+N; do
  check menu newfile "$Q/menu-none/" --keys "$i"
  check grep -qx "File Name:" "$X"
done
DESC="GUI: Ctrl+W closes the window"
rm -f "$Q/closed.txt"
check menu close "$Q/menu-none/" --keys "Ctrl+W,@wait,@sh:echo > '$Q/closed.txt'"
check test ! -e "$Q/closed.txt"
DESC="GUI: Alt+F1 and Alt+F2 open the folder list of the left and the right panel"
mkdir -p "$Q/pick1/in" "$Q/pick1/other" "$Q/pick2" "$Q/cfg-pick1/7zfm-qt" "$Q/cfg-pick2"; echo 1 > "$Q/pick1/in/one"; echo 2 > "$Q/pick2/two"
pick() { c=$1; shift; env XDG_CONFIG_HOME="$Q/cfg-$c" timeout 60 "$APP" "$Q/pick1/in/" --keys "$1,@list:$Q/pick.txt" --screenshot "$Q/pick.png" >/dev/null 2>&1; }
for i in "Tab,Alt+F1 one" "Alt+F2 two"; do
  printf '[MainWindow]\nNumPanels=2\n\n[Software]\n7-Zip\\FM\\PanelPath1=%s\n' "$Q/pick2/" > "$Q/cfg-pick1/7zfm-qt/7zfm-qt.conf"
  check pick pick1 "${i% *},Escape"
  check grep -q "^[*]*${i#* }	" "$Q/pick.txt"
done
DESC="GUI: with one panel, both are its own; the list's second entry is the folder before"
for i in Alt+F1 Alt+F2; do
  check pick pick2 "@action:up,@wait,$i,Down,Return,@wait"
  check grep -q "^[*]*one	" "$Q/pick.txt"
done

DESC="GUI: the menu and mouse clicks in the icon and list views"
for v in 1 2 3; do
  check menu "v$v" "$Q/in/" --keys "Ctrl+$v,@click:f3.txt,F5"
  check grep -q '^Files: 1 ' "$X"; check grep -q '^  f3.txt$' "$X"
  check menu "w$v" "$Q/in/" --keys "Ctrl+$v,@rclick:f4.txt,C"
  check grep -q '^  f4.txt$' "$X"
done
DESC="GUI: two panels: the menu is the clicked panel's"
check env XDG_CONFIG_HOME="$Q/cfg-two" timeout 60 "$APP" "$Q/in/" --keys "@rclick:f1.txt,C" --screenshot "$Q/menu-two.png"
check grep -qF '  f1.txt' "$Q/menu-two.png.txt"

fi  # menu

if part auto; then
# automatic refresh of a file-system folder (Panel::OnTimer, CFsFolder::WasChanged)
DESC="GUI: files added, deleted and renamed by others show up by themselves"
folder auto
check sel "$F/" --keys "@sleep:1200,@sh:cd '$F' && rm f1.txt && mv f2.txt g2.txt && echo new > h.txt,@sleep:2500,@list:$L" --screenshot "$Q/auto.png"
check test "$(listed)" = "f3.txt f4.txt f5.txt g2.txt h.txt"
DESC="GUI: so does a file that only grows, and the selection stays"
check sel "$F/" --select f4.txt --keys "@sleep:1200,@sh:echo 0123456789 >> '$F/f3.txt',@sleep:2500,@list:$L" --screenshot "$Q/auto2.png"
check grep -q "^f3.txt${TAB}18${TAB}" "$L"
check grep -q "^[*]f4.txt${TAB}7${TAB}" "$L"
check test "$(grep -c '^[*]' "$L")" = 1
DESC="GUI: Auto Refresh in the View menu turns it off and on"
check sel "$F/" --keys "@sleep:1200,Alt+V,Up,Up,Return,@sh:echo 1 > '$F/i.txt',@sleep:2500,@list:$L" --screenshot "$Q/auto3.png"
check sh -c "! grep -q '^i.txt' '$L'"
check sel "$F/" --keys "Alt+V,Up,Up,Return,@sh:echo 1 > '$F/j.txt',@sleep:1500,Alt+V,Up,Up,Return,@sleep:2500,@list:$L" --screenshot "$Q/auto4.png"
check grep -q '^j.txt' "$L"
DESC="GUI: a refresh waits for a dialog, a menu, and a name being edited"
folder auto5
check sel "$F/" --select f2.txt --keys "@sleep:1200,Shift+Delete,@sh:rm '$F/f1.txt',@sleep:2500,Return,@sleep:2500,@list:$L" --screenshot "$Q/auto5.png"
check test "$(files "$F")" = "f3.txt f4.txt f5.txt"; check test "$(listed)" = "f3.txt f4.txt f5.txt"
check sel "$F/" --keys "@rclick:f4.txt,@sh:rm '$F/f3.txt',@sleep:2500,D,@sleep:2500,@list:$L" --screenshot "$Q/auto6.png"
check test "$(files "$F")" = f5.txt; check test "$(listed)" = f5.txt
check sel "$F/" --select f5.txt --keys "F2,@sleep:500,Ctrl+A,@type:re,@sh:echo 1 > '$F/a.txt',@sleep:2500,@type:named,Return,@sleep:2500,@list:$L" --screenshot "$Q/auto7.png"
check test "$(files "$F")" = "a.txt renamed"; check test "$(listed)" = "a.txt renamed"
DESC="GUI: nor does it come between a dialog or a menu and what was chosen there"
folder auto5b
check sel "$F/" --select f2.txt --keys "@sleep:1200,Shift+Delete,@sh:rm '$F/f1.txt',@busy:1100,Return,@sleep:2500,@list:$L" --screenshot "$Q/auto5b.png"
check test "$(files "$F")" = "f3.txt f4.txt f5.txt"; check test "$(listed)" = "f3.txt f4.txt f5.txt"
mkdir -p "$Q/auto5c"
check sel "$F/" --select f4.txt --keys "@sleep:1200,F5,Ctrl+A,@type:$Q/auto5c/,@sh:rm '$F/f3.txt',@busy:1100,Return,@wait,@sleep:2500,@list:$L" --screenshot "$Q/auto5c.png"
check test "$(files "$Q/auto5c")" = f4.txt; check test "$(listed)" = "f4.txt f5.txt"
folder auto5d
check sel "$F/" --keys "@rclick:f2.txt,@sh:rm '$F/f1.txt',@busy:1100,D,@sleep:2500,@list:$L" --screenshot "$Q/auto5d.png"
check test "$(files "$F")" = "f3.txt f4.txt f5.txt"; check test "$(listed)" = "f3.txt f4.txt f5.txt"
DESC="GUI: a refresh leaves a path being typed alone"
mkdir -p "$Q/auto8/typed" && echo 1 > "$Q/auto8/typed/in.txt"
check sel "$Q/auto8/" --keys "Ctrl+L,@type:$Q/auto8/ty,@sh:echo 1 > '$Q/auto8/new.txt',@sleep:2500,@type:ped,Return,@wait,@list:$L" --screenshot "$Q/auto8.png"
check test "$(listed)" = in.txt
DESC="GUI: a refresh leaves the list scrolled where it is"
mkdir -p "$Q/auto10" && (cd "$Q/auto10" && seq -f 'f%03g' 1 200 | xargs touch)
check sel "$Q/auto10/" --keys "@scrollend,@scrolled:$Q/scroll1.txt,@sh:echo 1 > '$Q/auto10/f002',@sleep:2500,@scrolled:$Q/scroll2.txt,@list:$L" --screenshot "$Q/auto10.png"
check grep -q "^f002${TAB}2${TAB}" "$L"
check test "$(cat "$Q/scroll1.txt")" -gt 0 -a "$(cat "$Q/scroll1.txt")" = "$(cat "$Q/scroll2.txt")"
DESC="GUI: a refresh keeps where a Shift selection was started"
for v in 1 3 4; do
  folder "auto11-$v"; back=Shift+Up; [ $v != 1 ] || back=Shift+Left
  check sel "$F/" --keys "Ctrl+$v,@sleep:1200,@click:f2.txt,Shift+End,$back,@sh:echo more >> '$F/f5.txt'; echo 1 > '$F/a.txt'; echo 1 > '$F/f3b.txt',@sleep:2500,Shift+End,@list:$L" --screenshot "$Q/auto11.png"
  check test "$(sed -n 's/^[*]//p' "$L" | cut -f1 | xargs)" = "f2.txt f3.txt f3b.txt f4.txt f5.txt"
  check sel "$F/" --keys "Ctrl+$v,@sleep:1200,@click:f2.txt,Shift+End,$back,@sh:rm '$F/a.txt' '$F/f2.txt',@sleep:2500,@list:$L" --screenshot "$Q/auto11.png"
  check test "$(sed -n 's/^[*]//p' "$L" | cut -f1 | xargs)" = "f3.txt f3b.txt f4.txt"
done
DESC="GUI: a refresh after Ctrl+A keeps the items selected, and not the new one"
folder auto12
check sel "$F/" --keys "@sleep:1200,Ctrl+A,@sh:echo 1 > '$F/a.txt',@sleep:2500,@list:$L" --screenshot "$Q/auto12.png"
check test "$(sed 1d "$L" | cut -f1 | xargs)" = "a.txt *f1.txt *f2.txt *f3.txt *f4.txt *f5.txt"
if [ "$(id -u)" != 0 ]; then
  DESC="GUI: a folder that can't be read says so once"
  mkdir -p "$Q/locked/in"; chmod 0 "$Q/locked/in"
  check sel "$Q/locked/" --select in --keys "Return" --screenshot "$Q/locked1.png"
  check grep -q "Permission denied" "$Q/locked1.png.txt"
  check sel "$Q/locked/" --select in --keys "Return,Escape,@sleep:3500" --screenshot "$Q/locked2.png"
  check test -s "$Q/locked2.png.main.txt" -a ! -e "$Q/locked2.png.txt"
  DESC="GUI: and so does one that can't be read any more"
  chmod 755 "$Q/locked/in"; echo 1 > "$Q/locked/in/f"
  check sel "$Q/locked/in/" --keys "@sleep:1200,@sh:chmod 0 '$Q/locked/in',@sleep:1500" --screenshot "$Q/locked3.png"
  check grep -q "Permission denied" "$Q/locked3.png.txt"; chmod 755 "$Q/locked/in"
  check sel "$Q/locked/in/" --keys "@sleep:1200,@sh:chmod 0 '$Q/locked/in',@sleep:1200,Escape,@sh:chmod 300 '$Q/locked/in'; touch '$Q/locked/in/g',@sleep:9000,@list:$L" --screenshot "$Q/locked4.png"
  check test -s "$Q/locked4.png.main.txt" -a ! -e "$Q/locked4.png.txt"; check test -z "$(listed)"
  chmod 755 "$Q/locked/in"
fi
DESC="GUI: when the folder is deleted, the one above it opens"
check sel "$Q/auto8/typed/" --keys "@sleep:1200,@sh:rm -r '$Q/auto8/typed',@sleep:2500,@list:$L" --screenshot "$Q/auto9.png"
check test "$(listed)" = new.txt; check test ! -e "$Q/auto9.png.txt"

fi  # auto

if part list; then
# F3 on folders (upstream CFSFolder::CalcItemFullSize)
DESC="GUI: F3 shows a folder's size, files and folders"
F="$Q/size"; mkdir -p "$F/big/sub/deep" "$F/other" "$F/out"
head -c 1000 /dev/zero > "$F/big/a"; head -c 200 /dev/zero > "$F/big/sub/b"; head -c 34 /dev/zero > "$F/big/sub/deep/c"
head -c 5000 /dev/zero > "$F/out/x"; ln -s ../out "$F/big/link"; head -c 7 /dev/zero > "$F/other/d"
size() { awk -F '\t' -v n="$1" 'NR == 1 { for (i = 1; i <= NF; i++) { if ($i == "Size") s = i; if ($i == "Folders") d = i; if ($i == "Files") f = i } }
  $1 == n { print $s "/" $d "/" $f }' "$L"; }
check sel "$F/" --select big --keys "F3,@wait,@list:$L" --screenshot "$Q/size.png"
check test "$(size '*big')" = "1 240/2/4"   # the link counts as itself, 6 bytes
check test "$(size other)" = "//"
DESC="GUI: F3 takes every selected folder, and the sizes stay after an automatic refresh"
check sel "$F/" --keys "Ctrl+A,F3,@wait,@sh:echo 1 > '$F/new.txt',@sleep:2500,@list:$L" --screenshot "$Q/size2.png"
check test "$(size '*big') $(size '*other') $(size '*out')" = "1 240/2/4 7/0/1 5 000/0/1"
check grep -q '^new.txt' "$L"
check sel "$F/" --keys "Ctrl+A,F3,@wait,Ctrl+R,@list:$L" --screenshot "$Q/size3.png"
check test "$(size '*big')" = "//"
DESC="GUI: F3 says which folder can't be read, and counts the rest"
if [ "$(id -u)" != 0 ]; then
  chmod 0 "$F/big/sub/deep"
  check sel "$F/" --select big --keys "F3,@wait" --screenshot "$Q/size4.png"
  check grep -qF "$F/big" "$Q/size4.png.txt"; check grep -q "Permission denied" "$Q/size4.png.txt"
  check sel "$F/" --select big --keys "F3,@wait,Escape,@wait,@list:$L" --screenshot "$Q/size5.png"
  check test "$(size '*big')" = "1 206/2/3"
  chmod 755 "$F/big/sub/deep"
fi

# View > Name ... Unsorted. The order is saved, so not in the other tests' settings
DESC="GUI: Ctrl+F3 to Ctrl+F6 sort by name, type, date and size, and again the other way"
F="$Q/sort"; mkdir -p "$F/sub" "$Q/sort2"
sorted() { n=$1; shift; env XDG_CONFIG_HOME="$Q/cfg-sort$n" timeout 60 "$APP" "$@" >/dev/null 2>&1; }
head -c 100 /dev/zero > "$F/a.zip"; head -c 300 /dev/zero > "$F/b.txt"; head -c 200 /dev/zero > "$F/c.gz"
touch -d '2024-01-02' "$F/a.zip"; touch -d '2024-01-01' "$F/b.txt"; touch -d '2024-01-03' "$F/c.gz"
while read -r k want; do
  check sorted 1 "$F/" --keys "$k,@list:$L" --screenshot "$Q/sort.png"
  check test "$(listed)" = "$want"
  rm -rf "$Q/cfg-sort1"
done <<'K'
Ctrl+F3 sub c.gz b.txt a.zip
Ctrl+F4 sub c.gz b.txt a.zip
Ctrl+F4,Ctrl+F4 sub a.zip b.txt c.gz
Ctrl+F5 sub c.gz a.zip b.txt
Ctrl+F5,Ctrl+F5 sub b.txt a.zip c.gz
Ctrl+F6 sub b.txt c.gz a.zip
Ctrl+F6,Ctrl+F6 sub a.zip c.gz b.txt
K
DESC="GUI: Unsorted is the archive's own order, kept by a refresh and the next time"
python3 -I -c 'import sys, zipfile
with zipfile.ZipFile(sys.argv[1], "w") as z:
    for n in ("f3.txt", "f1.txt", "f2.txt"): z.writestr(n, n)' "$Q/order.zip"
check sorted 2 "$Q/order.zip" --keys "@list:$L" --screenshot "$Q/sort.png"
check test "$(listed)" = "f1.txt f2.txt f3.txt"
check sorted 2 "$Q/order.zip" --keys "Ctrl+F7,Ctrl+R,@list:$L" --screenshot "$Q/sort.png"
check test "$(listed)" = "f3.txt f1.txt f2.txt"
check sorted 2 "$Q/order.zip" --keys "@list:$L,Alt+V" --screenshot "$Q/sort.png"
check test "$(listed)" = "f3.txt f1.txt f2.txt"
DESC="GUI: the View menu marks what sorts"
check grep -qx 'Unsorted (checked)' "$Q/sort.png.txt"; check grep -qx 'Name' "$Q/sort.png.txt"
check sorted 2 "$Q/order.zip" --keys "Ctrl+F5,Alt+V" --screenshot "$Q/sort.png"
check grep -qx 'Modified (checked)' "$Q/sort.png.txt"; check grep -qx 'Unsorted' "$Q/sort.png.txt"

DESC="GUI: Select by Type takes the files with the focused one's extension, or the folders"
F="$Q/type"; mkdir -p "$F/d1.txt" "$F/d2"; for i in a.txt b.TXT c.zip d.tar.gz e.gz noext1 noext2 x.txt; do echo 1 > "$F/$i"; done
starred() { sed -n 's/^[*]//p' "$L" | cut -f1 | xargs; }
while read -r name k want; do
  check sel "$F/" --keys "@select:$name,$k,@list:$L" --screenshot "$Q/type.png"
  check test "$(starred)" = "$want"
done <<'K'
a.txt Alt+Num++ a.txt x.txt
e.gz Alt+Num++ d.tar.gz e.gz
noext2 Alt+Num++ noext1 noext2
d2 Alt+Num++ d1.txt d2
a.txt Ctrl+A,Alt+Num+- d1.txt d2 b.TXT c.zip d.tar.gz e.gz noext1 noext2
c.zip Shift+Num++ d1.txt d2 a.txt b.TXT c.zip d.tar.gz e.gz noext1 noext2 x.txt
c.zip Shift+Num++,Shift+Num+-
c.zip Num++,@type:*.gz,Return c.zip d.tar.gz e.gz
K
DESC="GUI: it is in the Edit menu"
check sel "$F/" --keys "Alt+E" --screenshot "$Q/type-menu.png"
check grep -qx 'Select by Type' "$Q/type-menu.png.txt"; check grep -qx 'Deselect by Type' "$Q/type-menu.png.txt"

DESC="GUI: Ctrl+C and Ctrl+Insert copy the selected names as text, in the list's order"
for k in Ctrl+C Ctrl+Ins; do
  check sel "$F/" --keys "@select:x.txt,Alt+Num++,$k,@clipboard:$Q/clip.txt" --screenshot "$Q/clip.png"
  check test "$(cat "$Q/clip.txt")" = "$(printf 'a.txt\nx.txt')"
done
DESC="GUI: with nothing selected, Ctrl+C leaves the clipboard alone"
check sel "$F/" --keys "@select:d2,Ctrl+C,Shift+Num+-,Ctrl+C,@clipboard:$Q/clip.txt" --screenshot "$Q/clip.png"
check test "$(cat "$Q/clip.txt")" = d2

# Cancel in the progress window, on a big file with no data
DESC="GUI: Cancel asks first, and No goes on"
mkdir -p "$Q/long"; truncate -s 4G "$Q/long/zero"
check sel "$Q/long/" --action hash:SHA256 --keys "Escape" --screenshot "$Q/ask.png"
check grep -qx 'Are you sure you want to cancel?' "$Q/ask.png.txt"
check sel "$Q/long/" --action hash:SHA256 --keys "Escape,Escape,@wait" --screenshot "$Q/ask-no.png"
check grep -q '^SHA256' "$Q/ask-no.png.txt"
DESC="GUI: and Yes stops it"
check sel "$Q/long/" --action hash:SHA256 --keys "Escape,Y,@wait" --screenshot "$Q/ask-yes.png"
check test ! -e "$Q/ask-yes.png.txt" -a -s "$Q/ask-yes.png.main.txt"
# the progress window, paused on the big file
DESC="GUI: the progress window shows the compressed size and the ratio, both ways"
paused() { n=$1; shift; check sel --keys "@sleep:100,Alt+P,@sleep:300" --screenshot "$Q/$n.png" "$@"; X="$Q/$n.png.txt"; }
value() { grep -A1 -x "$1" "$X" | tail -n 1; }
paused pack a -mx1 "$Q/long/out.7z" "$Q/long/zero"
check grep -qx "&Continue" "$X"
check grep -qx "[0-9 ]* [MK]*B" <<X
$(value "Packed Size:")
X
check test "$(value "Compression ratio:" | tr -d %)" -lt 50
# (PPMd, as some machines unpack 4 GB of LZMA before the pause)
truncate -s 1G "$Q/long/zero1"; "$SEVENZZ" a -bso0 -bsp0 -mx1 -m0=PPMd "$Q/long/zero.7z" "$Q/long/zero1"; rm "$Q/long/zero1"
paused unpack t "$Q/long/zero.7z"
check grep -qx "&Continue" "$X"
check test "$(value "Compression ratio:" | tr -d %)" -lt 50
DESC="GUI: and not for a checksum"
paused nopack h -scrcSHA256 "$Q/long/zero"
check grep -qx "&Continue" "$X"
check sh -c "! grep -q 'Packed Size\|Errors:' '$X'"
if [ "$(id -u)" != 0 ]; then
  DESC="GUI: errors show in the progress window as they come"
  mkdir -p "$Q/long/e"; echo 1 > "$Q/long/e/a1"; echo 2 > "$Q/long/e/a2"; chmod 000 "$Q"/long/e/a?; ln "$Q/long/zero" "$Q/long/e/zero"
  paused live h -scrcSHA256 "$Q/long/e/a1" "$Q/long/e/a2" "$Q/long/e/zero"
  check grep -qx "&Continue" "$X"
  check test "$(value "Errors:")" = 2
  check grep -q "^1  .*a1" "$X"; check grep -q "^2  .*a2" "$X"
fi
if [ -n "${FAKE_SYSTEMD:-}" ] && command -v dbus-run-session >/dev/null 2>&1; then
  DESC="GUI: Background lowers the program's share of the processor, and Foreground gives it back"
  rm -f "$Q/sd.txt"
  check env FAKE_SYSTEMD_LOG="$Q/sd.txt" dbus-run-session -- sh -c '"$0" & sleep 0.5; timeout 60 "$@" >/dev/null 2>&1; r=$?; kill $!; exit $r' "$FAKE_SYSTEMD" \
    "$APP" "$Q/long/" --select zero --action hash:SHA256 --keys "Alt+P,Alt+B,@sleep:200,Alt+F,@sleep:200,Alt+B,@sleep:200,Alt+C,@wait,@wait" --screenshot "$Q/prio.png"
  check test "$(sed 's/ PIDs=[^ ]*//; s/ .*[.]scope / /' "$Q/sd.txt" | xargs -n100)" = "StartTransientUnit CPUWeight=1 IOWeight=1 Slice=app.slice Description=7zfm-qt SetUnitProperties CPUWeight=100 IOWeight=100 SetUnitProperties CPUWeight=1 IOWeight=1 SetUnitProperties CPUWeight=100 IOWeight=100"
fi
rm -rf "$Q/long"

DESC="GUI: each panel has a status bar: what is selected, and the focused item's size and time"
F="$Q/status"; mkdir -p "$F/sub" "$Q/cfg-status/7zfm-qt"; head -c 12345 /dev/zero > "$F/a"; echo 1 > "$F/b"
touch -d '2024-03-05 06:07:08 UTC' "$F/a"; touch -d '2023-01-02 03:04:05 UTC' "$F/b"
printf '[MainWindow]\nNumPanels=2\n\n[Software]\n7-Zip\\FM\\PanelPath1=%s\n' "$Q/in/" > "$Q/cfg-status/7zfm-qt/7zfm-qt.conf"
status() { env TZ=UTC XDG_CONFIG_HOME="$Q/cfg-status" timeout 60 "$APP" "$F/" "$@" --screenshot "$Q/status.png" >/dev/null 2>&1; X="$Q/status.png.main.txt"; }
check status --keys "Escape"
check grep -qx '3 object(s)' "$X"; check grep -qx '7 object(s)' "$X"
check status --select b --keys "Shift+Up"
check grep -qx '2 / 3 object(s) selected' "$X"; check grep -qx '12 347' "$X"; check grep -qx '12 345' "$X"
check grep -qx '2024-03-05 06:07' "$X"; check grep -qx '7 object(s)' "$X"
check status --select b --keys "Tab,Ctrl+A"
check grep -qx '1 / 3 object(s) selected' "$X"; check grep -qx '7 / 7 object(s) selected' "$X"
check grep -qx '2023-01-02 03:04' "$X"
DESC="GUI: and it follows the file"
check status --select b --keys "@sleep:1200,@sh:echo 0123456789 > '$F/b'; touch -d '2022-01-02 03:04:05 UTC' '$F/b',@sleep:2500"
check grep -qx '2022-01-02 03:04' "$X"; check test "$(grep -cx 11 "$X")" = 2

DESC="GUI: Right Ctrl+Shift+digit sets a favorite, and Right Ctrl+digit opens it"
mkdir -p "$Q/fav/1" "$Q/fav/2"; echo 1 > "$Q/fav/1/one"; echo 2 > "$Q/fav/2/two"
fav() { env XDG_CONFIG_HOME="$Q/cfg-fav" timeout 60 "$APP" "$@" --screenshot "$Q/fav.png" >/dev/null 2>&1; }
check fav "$Q/fav/1/" --keys "@rctrl+shift:1"
check fav "$Q/fav/2/" --keys "@rctrl+shift:0,@rctrl:1,@list:$L"
check test "$(listed)" = one
check fav "$Q/fav/1/" --keys "@rctrl:0,@list:$L"
check test "$(listed)" = two
DESC="GUI: the menu's entry opens the folder it shows, when another window has set another one"
mkdir -p "$Q/cfg-fav2/7zfm-qt"; cp "$Q/cfg-fav/7zfm-qt/7zfm-qt.conf" "$Q/cfg-fav2/7zfm-qt/"
check fav "$Q/fav/2/" --keys "@rctrl+shift:1"
cp "$Q/cfg-fav/7zfm-qt/7zfm-qt.conf" "$Q/fav/changed.conf"; cp "$Q/cfg-fav2/7zfm-qt/7zfm-qt.conf" "$Q/cfg-fav/7zfm-qt/"
check fav "$Q/fav/" --keys "@sh:sleep 1; cp '$Q/fav/changed.conf' '$Q/cfg-fav/7zfm-qt/7zfm-qt.conf',Alt+1,@list:$L"
check test "$(listed)" = one
cp "$Q/cfg-fav2/7zfm-qt/7zfm-qt.conf" "$Q/cfg-fav/7zfm-qt/"
DESC="GUI: one that isn't set does nothing, and the left Ctrl still changes the view"
check fav "$Q/fav/1/" --keys "@rctrl:2,@list:$L"
check test "$(listed)" = one
check fav "$Q/fav/2/" --keys "@rctrl:1,Ctrl+1,Alt+V" --screenshot "$Q/fav.png"
check grep -qE '^&?Lar&?ge Icons \(checked\)$' "$Q/fav.png.txt"

# drops on the panels (ui/PanelDrop.cpp)
D="$Q/drop"; mkdir -p "$Q/cfg-drop/7zfm-qt"
printf '[MainWindow]\nNumPanels=2\n\n[Software]\n7-Zip\\FM\\PanelPath1=%s\n' "$D/two/" > "$Q/cfg-drop/7zfm-qt/7zfm-qt.conf"
# dropped <how|target|files> [keys]: panels at one/ and two/, files in ext/
dropped() {
  rm -rf "$D" "$Q"/drop.png*; mkdir -p "$D/one/sub/deep" "$D/two/sub2" "$D/ext"
  echo x > "$D/ext/x.txt"; echo y > "$D/ext/y.txt"; echo a > "$D/one/a.txt"; echo b > "$D/two/b.txt"
  env XDG_CONFIG_HOME="$Q/cfg-drop" timeout 60 "$APP" "$D/one/" ${3:+--select "$3"} --keys "@drop:$1${2:+,$2}" --screenshot "$Q/drop.png" >/dev/null 2>&1
}
XY="$D/ext/x.txt;$D/ext/y.txt"
inarc() { "$SEVENZZ" l -ba -slt "$1" | sed -n 's/^Path = //p' | xargs; }
DESC="GUI: files from another program become an archive in the panel's folder"
check dropped "||$XY" "@wait,Return,@wait"
check test "$(inarc "$D/one/ext.7z")" = "x.txt y.txt"
check test "$(files "$D/ext")" = "x.txt y.txt" -a ! -e "$D/one/x.txt"
DESC="GUI: or in the folder they are dropped on, in the other panel too"
check dropped "|sub|$D/ext/x.txt" "@wait,Return,@wait"
check test "$(inarc "$D/one/sub/x.7z")" = "x.txt"
check dropped "|other/sub2|$D/ext/x.txt" "@wait,Return,@wait"
check test "$(inarc "$D/two/sub2/x.7z")" = "x.txt"
DESC="GUI: with Ctrl they are copied, with Shift moved"
check dropped "ctrl|sub|$XY" "@wait"
check test "$(files "$D/one/sub")" = "deep x.txt y.txt" -a "$(files "$D/ext")" = "x.txt y.txt"
check dropped "shift||$XY" "@wait"
check test "$(files "$D/one")" = "a.txt sub x.txt y.txt" -a "$(files "$D/ext")" = "*"
DESC="GUI: a drag with the right button asks"
check dropped "right|sub|$XY"
check test "$(xargs < "$Q/drop.png.txt")" = "Copy Move Add to archive... Cancel"
check dropped "right|sub|$XY" "Down,Down,Return,@wait"
check test "$(files "$D/one/sub")" = "deep x.txt y.txt" -a "$(files "$D/ext")" = "*"
check dropped "right|sub|$XY" "Escape,@wait"
check test "$(files "$D/one/sub")" = "deep" -a "$(files "$D/ext")" = "x.txt y.txt"
DESC="GUI: the right button shows an item's menu when it is released, and not after a drag"
rpress() { rm -f "$Q"/drop.png*; env XDG_CONFIG_HOME="$Q/cfg-drop" timeout 60 "$APP" "$D/one/" --keys "$1:a.txt" --screenshot "$Q/drop.png" >/dev/null 2>&1; }
check rpress @rpress
check grep -qx '&Open' "$Q/drop.png.txt"
check rpress @rdrag
check test ! -e "$Q/drop.png.txt" -a -s "$Q/drop.png.main.txt"
DESC="GUI: the other panel's files are copied, to a folder in it too"
check dropped "|other/|@selected" "@wait" a.txt
check test "$(files "$D/two")" = "a.txt b.txt sub2" -a -e "$D/one/a.txt"
check dropped "shift|other/sub2|@selected" "@wait" a.txt
check test "$(files "$D/two/sub2")" = "a.txt" -a ! -e "$D/one/a.txt"
DESC="GUI: and a panel's own to a folder in it, but not to where they are or into themselves"
check dropped "|sub|@selected" "@wait" a.txt
check test "$(files "$D/one/sub")" = "a.txt deep"
check dropped "||@selected" "@wait" a.txt
check test ! -e "$Q/drop.png.txt" -a "$(files "$D/one")" = "a.txt sub"
check dropped "|sub|@selected" "@wait" sub
check test ! -e "$Q/drop.png.txt" -a "$(files "$D/one/sub")" = "deep"
DESC="GUI: beside the panels an archive is made, in the other panel's folder for our own files"
check dropped "|@window|$D/ext/x.txt" "@wait,Return,@wait"
check test "$(inarc "$D/one/x.7z")" = "x.txt"
check dropped "|@window|@selected" "@wait,Return,@wait" a.txt
check test "$(inarc "$D/two/a.7z")" = "a.txt"
DESC="GUI: a folder's address may end with a slash"
"$SEVENZZ" a -bso0 "$Q/beside.7z" "$Q/in/f1.txt"; mkdir -p "$Q/beside/dir"; echo 1 > "$Q/beside/dir/f"
check sel "$Q/beside.7z/" --keys "@drop:|@window|$Q/beside/dir/,@wait,Return,@wait" --screenshot "$Q/drop.png"
check test "$(inarc "$Q/beside/dir.7z")" = "dir dir/f" -a "$(files "$Q/beside/dir")" = f
DESC="GUI: a drag marks the folder under the mouse, also when the list scrolls"
mkdir -p "$Q/many"; (cd "$Q/many" && mkdir $(seq 100 139) && touch $(seq 200 239))
mark() { rm -f "$Q/mark.txt"; check sel "$Q/many/" --keys "$1,@dropmark:$Q/mark.txt" --screenshot "$Q/drop.png"; }
mark "@drop:hover|105|$Q/in/f1.txt"
check grep -q '^105 ' "$Q/mark.txt"
mark "@drop:hover|105|$Q/in/f1.txt,@scrollend"
check test ! -s "$Q/mark.txt"
mark "End,@drop:hover|235|$Q/in/f1.txt,Home"
check grep -q '^1[0-3][0-9] ' "$Q/mark.txt"
DESC="GUI: the address bar is the panel's folder"
check dropped "ctrl|@address|$D/ext/x.txt" "@wait"
check test -e "$D/one/x.txt"
DESC="GUI: an archive's items go to a folder in the other panel, or into a new archive"
arcdrop() {
  dropped "ctrl||$D/ext/x.txt"; "$SEVENZZ" a -bso0 "$D/in.7z" "$D/ext"
  env XDG_CONFIG_HOME="$Q/cfg-drop" timeout 60 "$APP" "$D/in.7z/ext/" --select y.txt --keys "@drop:$1,$2" --screenshot "$Q/drop.png" >/dev/null 2>&1
}
check arcdrop "|other/sub2|@selected" "@wait"
check test "$(files "$D/two/sub2")" = "y.txt"
check arcdrop "|@window|@selected" "@wait,Return,@wait"
check test "$(inarc "$D/two/y.7z")" = "y.txt"

DESC="GUI: the View menu has the times from the day to the nanosecond, and UTC"
F="$Q/time"; mkdir -p "$F"; echo 1 > "$F/t"; touch -d '2024-03-05 06:07:08.123456789 UTC' "$F/t"
stamps() { k=$1; check env TZ=UTC-9 timeout 60 "$APP" "$F/" --keys "${k:+$k,}@list:$L" --screenshot "$Q/time.png"
  T1=$(awk -F '\t' 'NR == 1 { for (i = 1; i <= NF; i++) if ($i == "Modified") m = i } $1 == "t" { print $m }' "$L"); }
M="Alt+V,Up,Up,Up,Up,Up,Up,Up,Up,Right"
stamps ""; check test "$T1" = "2024-03-05 15:07"
stamps "$M,Return"; check test "$T1" = "2024-03-05"
stamps "$M,Down,Down,Return"; check test "$T1" = "2024-03-05 15:07:08"
stamps "$M,Down,Down,Down,Return"; check test "$T1" = "2024-03-05 15:07:08.1234567"
stamps "$M,Down,Down,Down,Down,Return"; check test "$T1" = "2024-03-05 15:07:08.123456789"
stamps "$M,Up,Return"; check test "$T1" = "2024-03-05 06:07Z"
stamps "$M,Down,Down,Return,$M,Up,Return,Ctrl+R"; check test "$T1" = "2024-03-05 06:07:08Z"

DESC="7zG: rn renames an item"
cp "$Q/good.zip" "$Q/rn.zip"
check run rn "$Q/rn.zip" f1.txt new.txt
check sh -c "'$SEVENZZ' e -so '$Q/rn.zip' new.txt 2>/dev/null | grep -qx 'file 1'"

fi  # list

if part flat; then
# the flat view of a file-system folder (CFsFolder::LoadDir)
# tree <name>: a new folder $F with folders in it. $F/a/up is a link to $F.
tree() {
  F="$Q/$1"; mkdir -p "$F/a/deep/er" "$F/b"; echo top > "$F/top.txt"; echo AAA > "$F/a/x.txt"; echo BBB > "$F/b/x.txt"
  echo deep > "$F/a/deep/er/z.txt"; cp "$Q/flat.zip" "$F/b/"; [ "${2:-}" = nolink ] || ln -s .. "$F/a/up"
}
inflat() { n=$1; shift; rm -f "$L" "$Q/fl-$n.png.txt"; sel "$F/" --action flat --screenshot "$Q/fl-$n.png" --keys "@wait,$@"; }
# the list as "folder/name", selected ones with a '*'
paths() { sed 1d "$L" | awk -F '\t' '{ s = sub(/^[*]/, "", $1) ? "*" : ""; print s $2 $1 }' | LC_ALL=C sort | xargs; }
DESC="GUI: Flat View lists all that is below a folder, with its path, and doesn't follow links"
tree flat-list
check inflat list "@list:$L"
check test "$(paths)" = "a a/deep a/deep/er a/deep/er/z.txt a/up a/x.txt b b/flat.zip b/x.txt top.txt"
DESC="GUI: it is in the View menu, and turns off again"
check inflat menu "Alt+V"
check grep -qE '^&?Flat View \(checked\)$' "$Q/fl-menu.png.txt"
check sel "$F/" --keys "Alt+V" --screenshot "$Q/fl-off.png"
check grep -qE '^&?Flat View$' "$Q/fl-off.png.txt"
check inflat off "@select:b/x.txt,Alt+V,Down,Down,Down,Down,Down,Down,Down,Down,Down,Return,@wait,@wait,@list:$L"
check test "$(listed)" = "a b top.txt"
DESC="GUI: the list of drives has none"
check sel / --action up --keys "@wait,Alt+V" --screenshot "$Q/fl-root.png"
check grep -qE '^&?Flat View \(disabled\)$' "$Q/fl-root.png.txt"
DESC="GUI: archives and folders have a flat view each, and Up from an archive goes back to the folder's"
check inflat arc "@select:b/flat.zip,Return,@wait,@list:$Q/fl-arc.txt,@action:up,@wait,@wait,@list:$L"
check test "$(sed 1d "$Q/fl-arc.txt" | cut -f1 | xargs)" = "a b"
check sh -c "grep -q '^[*]flat.zip	b/' '$L'"
check sel "$F/b/flat.zip" --action flat --keys "@wait,@list:$Q/fl-arc.txt,@action:up,@wait,@list:$L" --screenshot "$Q/fl-arc2.png"
check test "$(sed 1d "$Q/fl-arc.txt" | cut -f1 | xargs)" = "a b x.txt x.txt"
check test "$(listed)" = "flat.zip x.txt"
DESC="GUI: the one for archives is kept for the next start, in its panel, and the one for folders isn't"
saved() { env XDG_CONFIG_HOME="$Q/fl-saved" timeout 60 "$APP" "$@" >/dev/null 2>&1; }
check saved "$Q/flat.zip" --action flat --keys "@wait,@close" --screenshot "$Q/fl-saved.png"
check saved "$Q/flat.zip" --keys "@wait,@list:$L,Alt+V" --screenshot "$Q/fl-saved.png"
check test "$(listed)" = "a b x.txt x.txt"
check grep -qE '^&?Flat View \(checked\)$' "$Q/fl-saved.png.txt"
check grep -q 'FlatViewArc1=0' "$Q/fl-saved/7zfm-qt/7zfm-qt.conf"
check saved "$F/" --action flat --keys "@wait,@close" --screenshot "$Q/fl-saved.png"
check saved "$F/" --keys "@wait,@list:$L" --screenshot "$Q/fl-saved.png"
check test "$(listed)" = "a b top.txt"
DESC="GUI: a folder opened from it is flat too"
check inflat enter "@select:a/deep,Return,@wait,@wait,@list:$L"
check test "$(paths)" = "er er/z.txt"
if [ "$(id -u)" != 0 ]; then
  DESC="GUI: in the flat view, a folder that can't be read is listed, and so is the rest"
  tree flat-locked; chmod 000 "$F/a/deep"
  check inflat locked "@list:$L"
  chmod 755 "$F/a/deep"
  check test "$(paths)" = "a a/deep a/up a/x.txt b b/flat.zip b/x.txt top.txt"
fi

DESC="GUI: in the flat view, copying everything copies each file once, in its folder"
tree flat-copy; mkdir "$Q/flat-out1"
check inflat copy "Ctrl+A,F5,Ctrl+A,@type:$Q/flat-out1/,Return,@wait,@wait"
check test ! -e "$Q/fl-copy.png.txt"
check diff -r --no-dereference "$F" "$Q/flat-out1"
DESC="GUI: a file is copied without the folders above it, and one of the same name is asked about"
mkdir "$Q/flat-out2"
check inflat copy2 "@select:b/x.txt,F5,Ctrl+A,@type:$Q/flat-out2/,Return,@wait,@wait"
check grep -qx BBB "$Q/flat-out2/x.txt"
check inflat copy3 "@select:a/x.txt,F5,Ctrl+A,@type:$Q/flat-out2/,Return,@wait,@wait"
check grep -q "already contains" "$Q/fl-copy3.png.txt"
DESC="GUI: in the flat view, moving everything moves each file once"
tree flat-move; cp -a "$F" "$Q/flat-ref"; mkdir "$Q/flat-out3"
check inflat move "Ctrl+A,F6,Ctrl+A,@type:$Q/flat-out3/,Return,@wait,@wait"
check test ! -e "$Q/fl-move.png.txt" -a -z "$(ls -A "$F")"
check diff -r --no-dereference "$Q/flat-ref" "$Q/flat-out3"
DESC="GUI: in the flat view, a drag has each file once"
mkdir "$Q/flat-drag"
check sel "$Q/flat-copy/" --action flat --keys "@wait,Ctrl+A,@action:dnduri:$Q/flat-drag" --screenshot "$Q/fl-drag.png"
check test "$(sed 's|.*/||' "$Q/flat-drag/urls.txt" | sort | xargs)" = "a b top.txt"
DESC="GUI: in the flat view, a checksum takes each file once"
tree flat-crc nolink
check inflat crc "Ctrl+A,@action:hash:CRC32,@wait,@wait"
check grep -qx "Files: 5" "$Q/fl-crc.png.txt"
check inflat crc2 "@select:b/x.txt,@action:hash:CRC32,@wait,@wait"
check grep -qx "Name: b/x.txt" "$Q/fl-crc2.png.txt"
DESC="GUI: in the flat view, Add stores each file once"
check inflat add "Ctrl+A,@action:add,Return,@wait,@wait"
check test "$("$SEVENZZ" l -ba -slt "$F/flat-crc.7z" | sed -n 's/^Path = //p' | LC_ALL=C sort | xargs)" = "a a/deep a/deep/er a/deep/er/z.txt a/x.txt b b/flat.zip b/x.txt top.txt"

DESC="GUI: and so does Add in the 7-Zip menu"
tree flat-menu nolink
check inflat menuadd "Ctrl+A,@rclick:top.txt,Down,Return,Down,Down,Return,@wait,@wait"
check test ! -e "$Q/fl-menuadd.png.txt"
check test "$("$SEVENZZ" l -ba -slt "$F/flat-menu.7z" | sed -n 's/^Path = //p' | LC_ALL=C sort | xargs)" = "a a/deep a/deep/er a/deep/er/z.txt a/x.txt b b/flat.zip b/x.txt top.txt"

DESC="GUI: in the flat view, Delete takes the item chosen of two with the same name"
tree flat-del
check inflat del "@select:a/x.txt,Delete,@wait,@wait"
check test ! -e "$F/a/x.txt" -a -e "$F/b/x.txt" -a ! -e "$Q/fl-del.png.txt"
DESC="GUI: in the flat view, a folder and what is in it are deleted together, without an error"
check inflat del2 "Ctrl+A,Delete,@wait,@wait"
check test -z "$(ls -A "$F")" -a ! -e "$Q/fl-del2.png.txt"
tree flat-del
check inflat del3 "Ctrl+A,Shift+Delete,@wait,Alt+Y,@wait,@wait"
check test -z "$(ls -A "$F")" -a ! -e "$Q/fl-del3.png.txt"
check test -e "$Q/flat-list/top.txt"  # not through the link
DESC="GUI: in the flat view, a renamed item stays in its folder, and selected"
tree flat-ren
check inflat ren "@select:b/x.txt,@action:rename:y.txt,@wait,@wait,@list:$L"
check test "$(cat "$F/b/y.txt")" = BBB -a ! -e "$F/b/x.txt"
check test "$(paths | xargs -n1 | grep '^[*]')" = "*b/y.txt"
DESC="GUI: in the flat view, Shift+F5 copies next to the item"
check inflat same "@select:b/y.txt,Shift+F5,Ctrl+A,Right,Backspace,Backspace,Backspace,Backspace,@type:2.txt,Return,@wait,@wait"
check grep -qx BBB "$F/b/y2.txt"
DESC="GUI: in the flat view, Split and Combine work in the file's folder"
echo "twelve bytes" > "$F/a/big"; cp "$F/a/big" "$Q/flat-big"
check inflat split "@select:a/big,@action:split,Tab,Tab,Ctrl+A,@type:5,Return,@wait,@wait"
check test "$(cd "$F" && echo a/big.* big.*)" = "a/big.001 a/big.002 a/big.003 big.*"
rm "$F/a/big"
check inflat comb "@select:a/big.001,@action:combine,Return,@wait,@wait"
check cmp -s "$Q/flat-big" "$F/a/big"
DESC="GUI: in the flat view, F3 shows the size of a folder below"
check inflat size "@select:a/deep,F3,@wait,@wait,@list:$L"
check grep -q "^[*]deep	a/	5	" "$L"

DESC="GUI: in the flat view, changes in the folders below show up, also in new ones"
tree flat-auto
check inflat auto "@select:b/x.txt,@sh:echo 1 > '$F/a/deep/er/new',@sleep:2500,@sh:mkdir '$F/b/nd',@sleep:2500,@sh:echo 1 > '$F/b/nd/in',@sleep:2500,@list:$L"
check test "$(paths)" = "*b/x.txt a a/deep a/deep/er a/deep/er/new a/deep/er/z.txt a/up a/x.txt b b/flat.zip b/nd b/nd/in top.txt"
DESC="GUI: but not in a tree with many folders, until Refresh"
F="$Q/flat-many"; mkdir -p "$F"; (cd "$F" && seq 1 1100 | xargs mkdir)
check inflat many "@sh:echo 1 > '$F/7/new',@sleep:2500,@list:$Q/fl-many.txt,Ctrl+R,@wait,@wait,@list:$L"
check sh -c "! grep -q '^[*]*new	' '$Q/fl-many.txt' && grep -q '^[*]*new	7/' '$L'"
if [ -n "${SLOW_OPENDIR:-}" ]; then
  slow() { rm -f "$L" "$Q/fl-slow.png.txt"; check env LD_PRELOAD="$SLOW_OPENDIR" timeout 60 "$APP" "$F/" --action flat --keys "@sleep:1200,$1" --screenshot "$Q/fl-slow.png" 2>/dev/null; }
  DESC="GUI: a scan that takes long shows its progress"
  F="$Q/slow-tree"; mkdir -p "$F"; (cd "$F" && seq 1 300 | xargs mkdir && echo 1 > 300/last)
  slow "@sleep:100"
  check grep -q "^Scanning" "$Q/fl-slow.png.txt"
  DESC="GUI: and can be stopped, which turns the flat view off"
  slow "Escape,@sleep:300,Alt+Y,@wait,@wait,@list:$L,Alt+V"
  check test "$(wc -l < "$L")" = 301
  check grep -qE '^&?Flat View$' "$Q/fl-slow.png.txt"
  DESC="GUI: or goes on"
  slow "Escape,@sleep:300,Alt+N,@sleep:7000,@wait,@list:$L"
  check grep -q "^[*]*last	300/" "$L"
fi

DESC="GUI: two panels: Diff from a flat view takes the file of the same name in one that isn't"
mkdir -p "$Q/fl-cfg/7zfm-qt" "$Q/fl-other"; printf '#!/bin/sh\nprintf "%%s\\n" "$@" > "%s"\n' "$Q/fl-diff.txt" > "$Q/fl-differ"; chmod +x "$Q/fl-differ"
printf '[MainWindow]\nNumPanels=2\n\n[Software]\n7-Zip\\FM\\PanelPath1=%s\n7-Zip\\FM\\Diff=%s\n' "$Q/fl-other/" "$Q/fl-differ" > "$Q/fl-cfg/7zfm-qt/7zfm-qt.conf"
echo 2 > "$Q/fl-other/x.txt"
tree flat-diff
cp -r "$Q/fl-cfg" "$Q/fl-cfg2"
check env XDG_CONFIG_HOME="$Q/fl-cfg" timeout 60 "$APP" "$F/" --action flat --keys "@wait,@select:b/x.txt,Alt+F,F,@wait" --screenshot "$Q/fl-diff.png"
check test "$(cat "$Q/fl-diff.txt")" = "$(printf '%s\n' "$F/b/x.txt" "$Q/fl-other/x.txt")"
DESC="GUI: two panels: each has its own flat view"
cp -r "$Q/fl-cfg2" "$Q/fl-cfg3"
check env XDG_CONFIG_HOME="$Q/fl-cfg3" timeout 60 "$APP" "$F/" --action flat --keys "@wait,Tab,Alt+V" --screenshot "$Q/fl-two.png"
check grep -qE '^&?Flat View$' "$Q/fl-two.png.txt"
check env XDG_CONFIG_HOME="$Q/fl-cfg3" timeout 60 "$APP" "$F/" --action flat --keys "@wait,Tab,Tab,Alt+V" --screenshot "$Q/fl-two.png"
check grep -qE '^&?Flat View \(checked\)$' "$Q/fl-two.png.txt"
DESC="GUI: two panels: Diff takes the file of the same path if the other is flat too"
check env XDG_CONFIG_HOME="$Q/fl-cfg2" timeout 60 "$APP" "$F/" --action flat --keys "@wait,@select:b/x.txt,Tab,@action:flat,@wait,Tab,Alt+F,F,@wait" --screenshot "$Q/fl-diff.png"
check test "$(cat "$Q/fl-diff.txt")" = "$(printf '%s\n' "$F/b/x.txt" "$Q/fl-other/b/x.txt")"
fi  # flat

if part tools; then
# a library with a method, a format and a checksum (tests/plugins), in
# Codecs/ next to a copy of the program
if [ -n "${TEST_PLUGIN:-}" ]; then
  G="$WORK/plugin"; mkdir -p "$G/app/Codecs/sub" "$G/out"; cp "$APP" "$G/app/7zfm-qt"; cp "$TEST_PLUGIN" "$G/app/Codecs/plugin.so"
  echo junk > "$G/app/Codecs/bad.so"; seq 1 200 > "$G/n.txt"; printf PLUGTESTinside > "$G/p.plug"
  plug() { timeout 60 "$G/app/7zfm-qt" "$@" 2>"$G/err.txt"; }
  DESC="Libraries: their method compresses and extracts, in 7zG's commands"
  check plug a -m0=XorTest "$G/x.7z" "$G/n.txt"
  check sh -c "'$SEVENZZ' t '$G/x.7z' 2>&1 | grep -q 'Unsupported Method'"
  check plug x "-o$G/out" "$G/x.7z"; check cmp -s "$G/n.txt" "$G/out/n.txt"
  DESC="Libraries: one that can't be loaded is only reported"
  check grep -q "^7zfm-qt: .*/bad.so: " "$G/err.txt"; check sh -c "! grep -q plugin.so '$G/err.txt'"
  DESC="Libraries: the window reads and changes archives with their method"
  check plug "$G/x.7z" --action test --keys @wait --screenshot "$G/1.png"
  check sh -c "! grep -q 'Unsupported' '$G/1.png.txt'"
  check plug "$G/x.7z" --action rename:m.txt --keys @wait --screenshot "$G/2.png"
  check test "$("$SEVENZZ" l -ba -slt "$G/x.7z" | grep -c '^Path = m.txt\|^Method = 3F7E5701')" = 2
  check plug "$G/x.7z" --action "copy" --keys "Ctrl+A,@type:$G/out/,Return,@wait" --screenshot "$G/3.png"
  check cmp -s "$G/n.txt" "$G/out/m.txt"
  DESC="Libraries: their format opens"
  check plug "$G/p.plug" --action copy --keys "@list:$G/list,Ctrl+A,@type:$G/out/,Return,@wait" --screenshot "$G/4.png"
  check grep -q '^[*]*plugged.txt' "$G/list"; check test "$(cat "$G/out/plugged.txt")" = inside
  DESC="Libraries: their checksum"
  check plug --keys @wait --screenshot "$G/5.png" h -scrcSumTest "$G/n.txt"
  check grep -q "^SumTest" "$G/5.png.txt"
  DESC="Libraries: making and reading a .tar.gz doesn't load them again"
  loads() { LD_DEBUG=files LD_DEBUG_OUTPUT="$G/$1" plug a "-t$1" "$G/t.$1" "$G/n.txt"; cat "$G/$1".* | grep -c 'file=.*/bad\.so .*dynamically loaded'; }
  N="$(loads 7z)"; check test "$N" -gt 0; check test "$(loads tgz)" = "$N"
  DESC="Libraries: without one, the archive has an unsupported method"
  check run "$G/x.7z" --action test --keys @wait --screenshot "$G/6.png"
  check grep -q "Unsupported compression method" "$G/6.png.txt"
fi

# as upstream, the window starts a process for these and stays free
# (ui/ShellCommand.cpp: RunOperation); elsewhere the tests run them in the
# window's own, to see the dialogs
P="$WORK/proc"; mkdir -p "$P/d" "$P/other"; echo o > "$P/other/o.txt"
echo a > "$P/d/a.txt"; echo b > "$P/d/b \"b\" b.txt"; echo c > "$P/d/$(printf 'c\351.txt')"
proc() { k=$1; shift; rm -f "$P"/*.png*; env Z7QT_TEST_PROCESS="--keys $k --screenshot $P/child.png" timeout 60 "$APP" "$@" --screenshot "$P/win.png" >/dev/null 2>&1; }
until_file() { i=0; while [ ! -e "$1" ] && [ $i -lt 100 ]; do sleep 0.1; i=$((i + 1)); done; [ -e "$1" ]; }
DESC="GUI: Add runs in a process of its own, and the window goes on meanwhile"
check proc "@sleep:3000,Return" "$P/d/" --keys "Ctrl+A,@action:add,@wait,@action:up,@wait,@select:other,Return,@wait,@list:$P/list"
check grep -q '^[*]*o.txt' "$P/list"; check test ! -e "$P/d/d.7z"
DESC="GUI: and after the window has gone"
check until_file "$P/d/d.7z"
check test "$("$SEVENZZ" l -ba "$P/d/d.7z" | wc -l)" = 3
DESC="GUI: the list shows the new archive by itself"
rm "$P/d/d.7z"
check proc Return "$P/d/" --keys "Ctrl+A,@action:add,@sleep:4000,@list:$P/list"
check grep -q '^d.7z' "$P/list"
DESC="GUI: so do Extract and Test"
check proc Return "$P/d/" --select d.7z --keys "@action:extract,@sleep:2000"
check test "$(ls "$P/d/d" | wc -l)" = 3
check proc @wait "$P/d/" --select d.7z --action test --keys "@sleep:2500"
check grep -q "There are no errors" "$P/child.png.txt"; check test ! -e "$P/win.png.txt"
DESC="GUI: and dropped files, but not an archive's, which are temp files"
check proc Return "$P/other/" --keys "@drop:||$P/d/a.txt,@sleep:2500"
check test -e "$P/other/a.7z"
rm "$P/other/a.7z"
check proc Return "$P/d/d.7z" --select a.txt --keys "@drop:|@window|@selected,@wait" --screenshot "$P/win.png"
check grep -q "Archive &format" "$P/win.png.txt"; check test ! -e "$P/child.png"
DESC="GUI: and the benchmark"
check proc @sleep:300 "$P/d/" --action benchmark --keys "@sleep:2500"
check until_file "$P/child.png.txt"
check grep -q "Dictionary size" "$P/child.png.txt"; check test ! -e "$P/win.png.txt"

# ---- RAR (test4.rar is a generated store-only RAR4; the rest need 'rar') ----
R="$WORK/rar"
same_tree() {  # <dir> <archive> [password]: dir matches content/ and 7zz x
  rm -rf "$R/ref" && "$SEVENZZ" x -y -p"${3:-}" -o"$R/ref" "$2" >/dev/null &&
    diff -r "$FX/content" "$1" >/dev/null && diff -r "$R/ref" "$1" >/dev/null
}
same_docs() { diff -r "$FX/content/docs" "$1" >/dev/null; }
rars=test4
[ -f "$FX/test5.rar" ] && rars="test4 test5 solid"
for a in $rars; do
  DESC="GUI: Extract dialog extracts $a.rar"
  mkdir -p "$R/$a" && cp "$FX/$a.rar" "$R/$a/"
  check run "$R/$a/" --select $a.rar --action extract --keys "Return" --screenshot "$WORK/r-$a.png"
  check same_tree "$R/$a/$a" "$FX/$a.rar"
done

if [ -f "$FX/test5.rar" ]; then
  DESC="GUI: Extract dialog extracts a multi-volume RAR from .part1.rar"
  mkdir -p "$R/vol" && cp "$FX"/vol.part*.rar "$R/vol/"
  check run "$R/vol/" --select vol.part1.rar --action extract --keys "Return" --screenshot "$WORK/r-vol1.png"
  check same_tree "$R/vol/vol" "$FX/vol.part1.rar"

  DESC="GUI: Ctrl+PgDn into vol.part1.rar, F5 copies a file spanning volumes"
  check run "$R/vol/" --select vol.part1.rar --keys "Ctrl+PgDown,@select:docs,F5,Return,@wait,@wait" --screenshot "$WORK/r-vol2.png"
  check same_docs "$R/vol/docs"

  DESC="GUI: encrypted RAR headers ask for a password on open"
  mkdir -p "$R/enc" && cp "$FX/enc.rar" "$R/enc/"
  check run "$R/enc/enc.rar" --keys "@wait" --screenshot "$WORK/r-enc1.png"
  check grep -qi "password" "$WORK/r-enc1.png.txt"

  DESC="GUI: encrypted RAR headers, wrong password: 'Wrong password?' error"
  check run "$R/enc/enc.rar" --keys "@wait,@type:wrong,Return,@wait" --screenshot "$WORK/r-enc2.png"
  check grep -q "Cannot open encrypted archive.*Wrong password" "$WORK/r-enc2.png.txt"

  DESC="GUI: encrypted RAR headers, right password: copy-out reuses it"
  check run "$R/enc/enc.rar" --keys "@wait,@type:secret,Return,@wait,@wait,@select:docs,@action:copy,@wait,Return,@wait,@wait,@wait" --screenshot "$WORK/r-enc3.png"
  check same_docs "$R/enc/docs"

  DESC="GUI: encrypted RAR data: password asked on copy-out"
  mkdir -p "$R/encdata" && cp "$FX/encdata.rar" "$R/encdata/"
  check run "$R/encdata/encdata.rar" --keys "@wait,@select:docs,F5,Return,@wait,@wait,@type:secret,Return,@wait,@wait,@wait" --screenshot "$WORK/r-encdata.png"
  check same_docs "$R/encdata/docs"

  DESC="GUI: Ctrl+PgDn RAR -> FAT image (extracted, no in-place stream), F5 copy-out"
  mkdir -p "$R/nested" && cp "$FX/nested.rar" "$R/nested/"
  check run "$R/nested/" --select nested.rar --keys "Ctrl+PgDown,Ctrl+PgDown,F5,Return,@wait" --screenshot "$WORK/r-nested.png"
  check cmp -s "$R/nested/FATFILE.TXT" "$FX/fatcontent/FATFILE.TXT"
else
  echo "SKIP: GUI RAR5 checks ('rar' not installed)"
fi

# 7zG's command line (src/gui/GUI.cpp)
G="$WORK/7zg"
mkdir -p "$G" && cp -r "$FX/content" "$G/"
DESC="7zG: a creates an archive without a dialog"
check run a "$G/g.7z" "$G/content"
check sh -c "'$SEVENZZ' e -so '$G/g.7z' content/docs/random.bin 2>/dev/null | cmp -s - '$FX/content/docs/random.bin'"

DESC="7zG: x -o extracts, -y overwrites without asking"
check run x "$G/g.7z" "-o$G/out"
check run x "$G/g.7z" "-o$G/out" -y
check cmp -s "$G/out/content/docs/random.bin" "$FX/content/docs/random.bin"

DESC="7zG: x -an -ai! -o*/ extracts several archives into their own folders"
cp "$G/g.7z" "$G/g2.7z"
check run x -an "-ai!$G/g.7z" "-ai!$G/g2.7z" "-o$G/multi/*"
check cmp -s "$G/multi/g2/content/hello.txt" "$FX/content/hello.txt"

DESC="7zG: t reports no errors"
check run --screenshot "$WORK/g-test.png" t "$G/g.7z"
check grep -q "There are no errors" "$WORK/g-test.png.txt"

DESC="7zG: a missing archive name is reported as 7zG reports it"
check run --screenshot "$WORK/g-noname.png" a
check grep -q "Cannot find archive name" "$WORK/g-noname.png.txt"
DESC="7zG: a command-line error includes the offending switch"
check run --screenshot "$WORK/g-switch.png" a -bad-switch
check grep -qF -- "-bad-switch" "$WORK/g-switch.png.txt"

# a single-file format isn't listed unless the input is one existing file
# (upstream UpdateGUI.cpp); the dialog falls back instead of crashing
DESC="7zG: a -ad -tgzip of a missing file opens the dialog without crashing"
check run --keys @wait --screenshot "$WORK/g-gzmissing.png" a -ad -tgzip "$G/x.gz" "$G/nosuchfile.txt"
check grep -q "Archive &format:" "$WORK/g-gzmissing.png.txt"
DESC="7zG: a -ad -tgzip of a folder opens the dialog without crashing"
check run --keys @wait --screenshot "$WORK/g-gzdir.png" a -ad -tgzip "$G/x.gz" "$G/content"

# compressed tar in one step (src/formats/TarCompound.cpp), read back with
# upstream's 7zz and tar
for t in tgz tbz2 txz tzst; do
  DESC="7zG: a -t$t creates a compressed tar"
  check run a -t$t "$G/c" "$G/content"
  check sh -c "'$SEVENZZ' e -so '$G'/c.tar.* 2>/dev/null | tar -xOf - content/docs/random.bin | cmp -s - '$FX/content/docs/random.bin'"
  DESC="7zG: a -t$t adds to an existing compressed tar"
  printf 'added\n' > "$G/added.txt"
  check run a -t$t "$G/c" "$G/added.txt"
  check sh -c "'$SEVENZZ' e -so '$G'/c.tar.* 2>/dev/null | tar -tf - | grep -qx added.txt"
  check sh -c "'$SEVENZZ' e -so '$G'/c.tar.* 2>/dev/null | tar -xOf - content/hello.txt | cmp -s - '$FX/content/hello.txt'"
  rm -f "$G"/c.tar.* "$G/added.txt"
done

# '\' in the paths of a zip made on Unix (src/formats/WinPathZip.cpp): shown
# as folders, with a notice bar whose Revert keeps them as names
B="$WORK/backslash"
mkdir -p "$B"
python3 -I -c '
import sys, zipfile
with zipfile.ZipFile(sys.argv[1], "w") as z:
    for name, data in (("weird\\name.txt", b"unix\n"), ("plain.txt", b"p\n")):
        i = zipfile.ZipInfo(name); i.create_system = 3; i.external_attr = 0o644 << 16
        z.writestr(i, data)
' "$B/u.zip"
DESC="GUI: a zip made on Unix with '\\' in its paths shows the notice"
check run "$B/u.zip" --screenshot "$WORK/bs1.png"
check grep -q "Backslashes" "$WORK/bs1.png.main.txt"
DESC="GUI: Revert keeps them as names (Ctrl+A, F5 copies 'weird\\name.txt' out)"
check run "$B/u.zip" --action click:z7qtNoticeRevert --keys "Ctrl+A,F5,Return" --screenshot "$WORK/bs2.png"
check grep -qx unix "$B/weird\\name.txt"
check sh -c "test -f '$WORK/bs2.png.main.txt' && ! grep -q Backslashes '$WORK/bs2.png.main.txt'"
DESC="GUI: closing the notice hides it"
check run "$B/u.zip" --action click:z7qtNoticeClose --screenshot "$WORK/bs3.png"
check sh -c "test -f '$WORK/bs3.png.main.txt' && ! grep -q Backslashes '$WORK/bs3.png.main.txt'"
DESC="GUI: no notice for a zip made on Windows"
check run "$FX/vhdx-in-zip.zip" --screenshot "$WORK/bs4.png"
check sh -c "test -f '$WORK/bs4.png.main.txt' && ! grep -q Backslashes '$WORK/bs4.png.main.txt'"

# 7-Zip's language files (src/core/LangUtils.cpp, data/lang): upstream's own
# dialogs (here the compress dialog, drawn by Q32) in the desktop's language,
# or the one set in Options; the files from the source tree
L="$WORK/lang"
mkdir -p "$L/cfg-en/7zfm-qt" "$L/cfg-fr/7zfm-qt"
printf '[Software]\n7-Zip\\Lang=-\n' > "$L/cfg-en/7zfm-qt/7zfm-qt.conf"
printf '[Software]\n7-Zip\\Lang=fr\n' > "$L/cfg-fr/7zfm-qt/7zfm-qt.conf"
lang_dialog() {  # lang_dialog <name> <LANGUAGE> [XDG_CONFIG_HOME]: the compress dialog's text
  Z7QT_LANG_DIR="$SRC/data/lang" LANGUAGE=$2 XDG_CONFIG_HOME=${3:-$WORK/cfg} timeout 60 "$APP" \
    --keys "@wait" --screenshot "$L/$1.png" a -ad -tzstd "$L/x.zst" "$FX/content/hello.txt" >/dev/null 2>&1
  test -s "$L/$1.png.txt"
}
DESC="Language: an English desktop gets English"
check lang_dialog en en
check grep -qxF 'Compression &level:' "$L/en.png.txt"
DESC="Language: a German desktop gets 7-Zip's German"
check lang_dialog de de
check grep -qxF '&Kompressionsstärke:' "$L/de.png.txt"
DESC="Language: zh_TW gets Traditional Chinese, with a mnemonic the English label lacks"
check lang_dialog zh zh_TW
check grep -qxF '壓縮層級(&L):' "$L/zh.png.txt"
check grep -qxF '參數(&P):' "$L/zh.png.txt"
DESC="Language: Options' choice wins over the desktop's (French on a German desktop)"
check lang_dialog fr de "$L/cfg-fr"
check grep -qxF 'N&iveau de compression :' "$L/fr.png.txt"
DESC="Language: Options' English (-) wins over the desktop's"
check lang_dialog en2 de "$L/cfg-en"
check grep -qxF 'Compression &level:' "$L/en2.png.txt"
DESC="Language: 7zfm-qt's own strings (the notice bar, the status bar) in Traditional Chinese"
check sh -c "Z7QT_LANG_DIR='$SRC/data/lang' LANGUAGE=zh_TW timeout 60 '$APP' '$B/u.zip' --screenshot '$L/zh-main.png' >/dev/null 2>&1 && grep -qxF '在此壓縮檔的路徑中發現反斜線 (\\)，因此將其顯示為資料夾。' '$L/zh-main.png.main.txt' && grep -qxF '2 個物件' '$L/zh-main.png.main.txt'"
DESC="Language: a Qt-written dialog (Properties) takes 7-Zip's German"
check sh -c "Z7QT_LANG_DIR='$SRC/data/lang' LANGUAGE=de timeout 60 '$APP' '$B/u.zip' --select plain.txt --action properties --screenshot '$L/de-prop.png' >/dev/null 2>&1 && grep -qxF 'Kopieren' '$L/de-prop.png.txt'"
DESC="Language: File's Open Inside * and #, Tools' Benchmark 2 follow their base command (zh_TW)"
check sh -c "Z7QT_LANG_DIR='$SRC/data/lang' LANGUAGE=zh_TW timeout 60 '$APP' '$B/u.zip' --keys 'Alt+F' --screenshot '$L/zh-file.png' >/dev/null 2>&1 && grep -qxF '在內部開啟 *' '$L/zh-file.png.txt' && grep -qxF '在內部開啟 #' '$L/zh-file.png.txt'"
check sh -c "Z7QT_LANG_DIR='$SRC/data/lang' LANGUAGE=zh_TW timeout 60 '$APP' '$B/u.zip' --keys 'Alt+T' --screenshot '$L/zh-tools.png' >/dev/null 2>&1 && grep -qxF '效能測試 2' '$L/zh-tools.png.txt'"
# Qt's own buttons, from Qt's translations when they are installed
QT_TR=$( (/usr/lib/qt6/bin/qtpaths --query QT_INSTALL_TRANSLATIONS || qtpaths6 --query QT_INSTALL_TRANSLATIONS) 2>/dev/null | head -n 1)
# (KDE's platform theme has its own button texts, in the desktop's
# language, so these runs use Qt's generic one)
if [ -n "$QT_TR" ] && [ -f "$QT_TR/qtbase_de.qm" ]; then
  DESC="Language: Qt's own buttons in German too"
  check sh -c "Z7QT_LANG_DIR='$SRC/data/lang' LANGUAGE=de QT_QPA_PLATFORMTHEME=generic timeout 60 '$APP' '$B/u.zip' --select plain.txt --action properties --screenshot '$L/de-prop2.png' >/dev/null 2>&1 && grep -qxE '&?Schließen' '$L/de-prop2.png.txt'"
else
  echo "SKIP: Qt's own buttons in German (Qt's translations not installed)"
fi
# Options > Language (upstream LangPage.cpp): the choice applies at once,
# as upstream's does (MainWindow::Retranslate)
opts() {  # opts <name> <keys on the Language page> [--select item]: Options, then the main window
  n=$1; k=$2; shift 2
  mkdir -p "$L/o-$n"
  env Z7QT_LANG_DIR="$SRC/data/lang" XDG_CONFIG_HOME="$L/o-$n" QT_QPA_PLATFORMTHEME=generic timeout 60 "$APP" \
    "$B/u.zip" "$@" --action options --keys "Ctrl+Tab,Ctrl+Tab,Ctrl+Tab,Tab,$k" --screenshot "$L/o-$n.png" >/dev/null 2>&1
}
DESC="Options: the Language page shows the chosen language's translators"
check opts page "@type:German,@wait"
check grep -q '^de : ' "$L/o-page.png.txt"
check grep -qxF '9.07 : Joachim Henke' "$L/o-page.png.txt"
DESC="Options: German applies at once to the menus, toolbar and status bar, and is saved"
check opts de "@type:German,Return,@wait,@wait"
check grep -qxF 'Hinzufügen' "$L/o-de.png.main.txt"
check grep -q 'Objekt(e)' "$L/o-de.png.main.txt"
check grep -qxF '7-Zip\Lang=de' "$L/o-de/7zfm-qt/7zfm-qt.conf"
DESC="Options: Traditional Chinese applies at once to the notice bar too"
check opts zh "@type:Chinese T,Return,@wait,@wait"
check grep -qxF '在此壓縮檔的路徑中發現反斜線 (\)，因此將其顯示為資料夾。' "$L/o-zh.png.main.txt"
check grep -qxF '還原' "$L/o-zh.png.main.txt"
DESC="Options: back to English (-) at once"
check opts zh "Home,Return,@wait,@wait"
check grep -qxF 'Add' "$L/o-zh.png.main.txt"
check grep -qxF '7-Zip\Lang=-' "$L/o-zh/7zfm-qt/7zfm-qt.conf"
if [ -n "$QT_TR" ] && [ -f "$QT_TR/qtbase_de.qm" ]; then
  DESC="Options: Qt's own buttons switch to German at once"
  check opts qt "@type:German,Return,@wait,@wait,Alt+Return,@wait" --select plain.txt
  check grep -qxE '&?Schließen' "$L/o-qt.png.txt"
fi
DESC="Options: Return and Esc on a page press OK and Cancel (the page doesn't keep them)"
check sh -c "XDG_CONFIG_HOME='$L/o-ret' timeout 60 '$APP' '$B/u.zip' --action options --keys 'Tab,Down,Return,@wait' --screenshot '$L/o-ret.png' >/dev/null 2>&1 && test -s '$L/o-ret.png.main.txt' && ! test -e '$L/o-ret.png.txt'"
check sh -c "XDG_CONFIG_HOME='$L/o-esc' timeout 60 '$APP' '$B/u.zip' --action options --keys 'Tab,Escape,@wait' --screenshot '$L/o-esc.png' >/dev/null 2>&1 && test -s '$L/o-esc.png.main.txt' && ! test -e '$L/o-esc.png.txt'"

DESC="Language: no language files, English"
check sh -c "Z7QT_LANG_DIR='$L/none' LANGUAGE=de timeout 60 '$APP' --keys @wait --screenshot '$L/none.png' a -ad -tzstd '$L/x.zst' '$FX/content/hello.txt' >/dev/null 2>&1 && grep -qxF 'Compression &level:' '$L/none.png.txt'"

# plain .zst (src/formats/ZstdHandler.cpp, libzstd), read back with 7zz
DESC="7zG: a -tzstd compresses one file"
cp "$FX/content/docs/random.bin" "$G/z.bin"
check run a -tzstd -mx9 "$G/z.bin.zst" "$G/z.bin"
check sh -c "'$SEVENZZ' e -so '$G/z.bin.zst' 2>/dev/null | cmp -s - '$FX/content/docs/random.bin'"
DESC="7zG: a -tzstd on an existing .zst replaces its file"
cp "$FX/content/hello.txt" "$G/z.bin"
check run a -tzstd "$G/z.bin.zst" "$G/z.bin"
check sh -c "'$SEVENZZ' e -so '$G/z.bin.zst' 2>/dev/null | cmp -s - '$FX/content/hello.txt'"
rm -f "$G/z.bin" "$G/z.bin.zst"

# the file managers' menu commands (src/ui/ShellCommand.cpp)
M="$WORK/menu"
mkdir -p "$M" && cp -r "$FX/content" "$M/"
DESC="Menu: Add to \"content.7z\" without a dialog"
check run --add-7z "$M/content"
check sh -c "'$SEVENZZ' e -so '$M/content.7z' content/docs/random.bin 2>/dev/null | cmp -s - '$FX/content/docs/random.bin'"

DESC="Menu: Add to \"content.zip\": several items take their folder's name"
check run --add-zip "$M/content/hello.txt" "$M/content/docs"
check sh -c "'$SEVENZZ' l '$M/content/content.zip' 2>/dev/null | grep -q 'docs/lorem.txt'"

DESC="Menu: Extract to \"content/\" drops the duplicate folder"
mkdir -p "$M/x" && cp "$M/content.7z" "$M/x/"
check run --extract-to "$M/x/content.7z"
check cmp -s "$M/x/content/docs/random.bin" "$FX/content/docs/random.bin"

DESC="Menu: Extract Here"
mkdir -p "$M/h" && cp "$M/content.7z" "$M/h/"
check run --extract-here "$M/h/content.7z"
check cmp -s "$M/h/content/hello.txt" "$FX/content/hello.txt"

DESC="Menu: Extract files... through the extract dialog"
mkdir -p "$M/d" && cp "$M/content.7z" "$M/d/"
check run --keys "Return,@wait" --screenshot "$WORK/m-extract.png" --extract "$M/d/content.7z"
check cmp -s "$M/d/content/content/hello.txt" "$FX/content/hello.txt"

DESC="Menu: extracting a folder asks for files"
check run --screenshot "$WORK/m-dir.png" --extract "$M/content"
check grep -q "select one or more files" "$WORK/m-dir.png.txt"

DESC="Menu: Test archive reports no errors"
check run --screenshot "$WORK/m-test.png" --test "$M/content.7z"
check grep -q "There are no errors" "$WORK/m-test.png.txt"

DESC="Menu: Test archive names the duplicate path"
check run --screenshot "$WORK/m-duplicate.png" --test "$M/content.7z" "$M/content.7z"
check grep -qxF "Duplicate archive path:" "$WORK/m-duplicate.png.txt"
check grep -qxF "$M/content.7z" "$WORK/m-duplicate.png.txt"

DESC="Menu: SHA-256 -> hello.txt.sha256"
check run --hash-file "$M/content/hello.txt"
check sh -c "cd '$M/content' && sha256sum -c --quiet hello.txt.sha256"

DESC="Menu: the CRC SHA result window opens"
check run --screenshot "$WORK/m-hash.png" --hash SHA256 "$M/content/hello.txt"
check test -s "$WORK/m-hash.png"

DESC="Menu: Test archive : Checksum"
check run --screenshot "$WORK/m-sum.png" --hash-test "$M/content/hello.txt.sha256"; check grep -q "There are no errors" "$WORK/m-sum.png.txt"
echo other | sha256sum | sed 's/-$/hello.txt/' > "$M/content/bad.sha256"
check run --screenshot "$WORK/m-sum2.png" --hash-test "$M/content/bad.sha256"; check grep -q "CRC failed : hello.txt" "$WORK/m-sum2.png.txt"
check run --screenshot "$WORK/m-sum3.png" --hash-test "$M/content.7z"; check grep -q "Cannot open the file as \[Hash\] archive" "$WORK/m-sum3.png.txt"
rm "$M/content/hello.txt.sha256" "$M/content/bad.sha256"

DESC="Menu: Compress and email makes the archive and gives it to xdg-email"
XE="$M/mail.txt"; printf '#!/bin/sh\nprintf "%%s\\n" "$@" > "%s"\n${MAILWAIT:+sleep 30}\nexit ${MAILERR:-0}\n' "$XE" > "$WORK/bin/xdg-email"; chmod +x "$WORK/bin/xdg-email"
mailed() { printf '%s\n' --utf8 "$@" | cmp -s - "$XE"; }
mkdir -p "$M/mail"; echo 1 > "$M/mail/a b.txt"; echo 2 > "$M/mail/c.txt"; mkdir "$M/mail/$(printf 'd\344r')"; echo 3 > "$M/mail/$(printf 'd\344r')/f"
check run --add-7z-email "$M/mail/a b.txt"; check mailed --attach "$M/mail/a b.7z"; check sh -c "'$SEVENZZ' l -ba '$M/mail/a b.7z' | grep -q 'a b.txt'"
check run --add-zip-email "$M/mail/a b.txt" "$M/mail/c.txt"; check mailed --attach "$M/mail/mail.zip"
check run --add-7z-email "$M/mail/$(printf 'd\344r')/f"; check mailed --attach "$M/mail/$(printf 'd\344r')/f.7z"
DESC="Menu: Compress and email... takes the name given in the dialog"
check run --keys "Ctrl+A,@type:$M/mail/other.7z,Return,@wait" --screenshot "$WORK/m-mail.png" --add-email "$M/mail/c.txt"; check mailed --attach "$M/mail/other.7z"
rm "$XE"; check run --keys "Escape,@wait" --screenshot "$WORK/m-mail.png" --add-email "$M/mail/c.txt"; check test ! -e "$XE"
DESC="Menu: an e-mail that fails is reported, and the archive stays"
rm -f "$M/mail/c.7z" "$WORK/m-mail.png.txt"; check env MAILERR=3 timeout 60 "$APP" --screenshot "$WORK/m-mail.png" --add-7z-email "$M/mail/c.txt"
check grep -qxF "xdg-email: Error #3" "$WORK/m-mail.png.txt"; check test -s "$M/mail/c.7z"
DESC="Menu: an e-mail program that runs on isn't waited for"
t=$(date +%s); check env MAILWAIT=1 timeout 60 "$APP" --add-7z-email "$M/mail/c.txt"; check test $(($(date +%s) - t)) -lt 15
DESC="7zG: -seml e-mails the archive, to an address if given"
check run a "-seml.me@example.org" "$M/mail/s.7z" "$M/mail/c.txt"; check mailed --to me@example.org --attach "$M/mail/s.7z"; check test -s "$M/mail/s.7z"
(cd "$M/mail" && run a -seml r.zip c.txt); check mailed --attach "$M/mail/r.zip"
rm "$XE"; check run a "$M/mail/n.7z" "$M/mail/c.txt"; check test ! -e "$XE"; rm "$WORK/bin/xdg-email"

DESC="Menu: names that aren't UTF-8, of the file, its folder and the current folder"
N=$(printf 'caf\351'); E="$M/$(printf 'd\344r')"; mkdir -p "$E" && cp "$M/content.7z" "$E/$N.7z"
check run --screenshot "$WORK/m-enc.png" --test "$E/$N.7z"
check grep -q "There are no errors" "$WORK/m-enc.png.txt"
check run --extract-to "$E/$N.7z"
check cmp -s "$E/$N/content/hello.txt" "$FX/content/hello.txt"
(cd "$E" && run --add-zip "$N.7z") || true
check sh -c "'$SEVENZZ' t \"\$1\" >/dev/null" sh "$E/${N}_2.zip"
DESC="7zG: and on its command line"
check run x "$E/$N.7z" -o"$E/o$N"
check cmp -s "$E/o$N/content/hello.txt" "$FX/content/hello.txt"
DESC="GUI: and as the archive to open"
check run "$E/$N.7z" --keys "@list:$M/list.txt" --screenshot "$WORK/m-enc2.png"
check grep -q "^content" "$M/list.txt"
DESC="Menu: a missing file is reported"
check run --screenshot "$WORK/m-missing.png" --test "$M/nothing.7z"
check grep -qxF "Cannot find file: $M/nothing.7z" "$WORK/m-missing.png.txt"
DESC="Menu: so is an empty name, which isn't the current folder"
mkdir -p "$M/e/cur" && echo 1 > "$M/e/cur/f"
for i in --add-7z --add-zip --hash-file; do
  (cd "$M/e/cur" && run --screenshot "$WORK/m-empty.png" $i "") || true
  check grep -q "^Cannot find file:" "$WORK/m-empty.png.txt"
  rm -f "$WORK/m-empty.png.txt"
done
check test "$(cd "$M/e" && find . -type f)" = ./cur/f
DESC="GUI: and as the folder to open it is none"
(cd "$M/e/cur" && run "" --keys "@list:$M/list.txt" --screenshot "$WORK/m-empty2.png") || true
check sh -c "! grep -q '^[*]*f	' '$M/list.txt'"

# installers open at the files they hold, not at their launcher's sections
I="$WORK/setup"
mkdir -p "$I" && cp "$SRC/tests/data/game/inno6-setup.exe" "$SRC/tests/data/game/issetup-xor.exe" "$I/"
DESC="GUI: an Inno Setup setup.exe opens at its files (F5 copies app/ out)"
check run "$I/inno6-setup.exe" --keys "F5,Return" --screenshot "$WORK/is1.png"
check diff -r "$SRC/tests/data/game/tree" "$I/app"
DESC="GUI: an InstallShield setup.exe opens at its files (F5 copies data/ out)"
check run "$I/issetup-xor.exe" --keys "F5,Return" --screenshot "$WORK/is2.png"
check diff -r "$SRC/tests/data/game/tree/data" "$I/data"

# a UPX-packed executable extracts as the one upx -d makes (only with upx)
if command -v upx >/dev/null 2>&1; then
  U="$WORK/upx"
  mkdir -p "$U/in" && cp "$SMOKE" "$U/in/packed.exe"
  upx -q -q -q "$U/in/packed.exe" >/dev/null 2>&1
  upx -d -q -q -q -o "$U/unpacked" "$U/in/packed.exe" >/dev/null 2>&1
  DESC="GUI: Extract on a UPX-packed executable gives the unpacked one"
  check run "$U/in/" --select packed.exe --action extract --keys "Return" --screenshot "$WORK/upx.png"
  check cmp -s "$U/in/packed/packed.exe" "$U/unpacked"
else
  echo "SKIP: GUI UPX (upx not installed)"
fi

# a file larger than the free space is asked about before it is written
# (core/FreeSpace.h; Z7QT_FREE_SPACE stands in for the volume's)
S="$WORK/space"
mkdir -p "$S/in" "$S/keep" "$S/fits" && head -c 200000 /dev/urandom > "$S/in/big.bin" && echo small > "$S/in/a.txt"
(cd "$S/in" && "$SEVENZZ" a -bd ../s.7z a.txt big.bin >/dev/null 2>&1)
space() { n=$1; free=$2; shift 2; Z7QT_FREE_SPACE=$free run --screenshot "$S/$n.png" "$@"; }
DESC="Free space: a file that doesn't fit is asked about, and not yet created"
check space ask 100000 --keys "@wait,@wait" x "$S/s.7z" "-o$S/o1"
check grep -qF "There may not be enough free space for this file." "$S/ask.png.txt"
check grep -qF "Free Space: 100000 bytes" "$S/ask.png.txt"
check test ! -e "$S/o1/big.bin"
# (a canceled 7zG command exits with 255)
canceled() { r=0; "$@" || r=$?; [ $r = 255 ]; }
DESC="Free space: Cancel (the default) leaves no part of the file"
check canceled space cancel 100000 --keys "@wait,@wait,Return,@wait" x "$S/s.7z" "-o$S/o2"
check test ! -e "$S/o2/big.bin"
DESC="Free space: Continue extracts it anyway"
check space go 100000 --keys "@wait,@wait,Alt+C,@wait" x "$S/s.7z" "-o$S/o3"
check cmp -s "$S/in/big.bin" "$S/o3/big.bin"
DESC="Free space: Cancel keeps the file that would be replaced"
echo old > "$S/keep/big.bin"
check canceled space keep 100000 --keys "@wait,@wait,Return,@wait" x "$S/s.7z" "-o$S/keep" -aoa
check grep -qx old "$S/keep/big.bin"
DESC="Free space: what a replaced file gives back counts"
head -c 200000 /dev/zero | tr '\0' x > "$S/fits/big.bin"
check space fits 100000 --keys "@wait,@wait" x "$S/s.7z" "-o$S/fits" -aoa
check cmp -s "$S/in/big.bin" "$S/fits/big.bin"
DESC="Free space: nothing is asked when the file fits"
check space room 200000 --keys "@wait,@wait" x "$S/s.7z" "-o$S/o4"
check cmp -s "$S/in/big.bin" "$S/o4/big.bin"

fi  # tools

DESC="GUI: temp folders are removed on exit"
check sh -c "[ -z \"\$(find '$WORK/cache' -mindepth 2 -maxdepth 3 -name '7zO*' 2>/dev/null)\" ]"
exit $fail
