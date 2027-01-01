#!/bin/sh
# CTest driver: builds fixtures, then checks in-place nested opening.
#   run_smoke.sh <core_smoke binary> <fixtures dir> <source dir>
set -eu
S=$1; FX=$2; SRC=$3
"$SRC/tests/make_fixtures.sh" "$FX" >/dev/null 2>&1 || "$SRC/tests/make_fixtures.sh" "$FX"
cd "$FX"
fail=0
check() { if "$@"; then echo "PASS: $DESC"; else echo "FAIL: $DESC"; fail=1; fi; }

DESC="Rar and Rar5 handlers are registered"
check sh -c "'$S' formats | grep -qx Rar && '$S' formats | grep -qx Rar5"

# The registry (kNumArcsMax in src/core/LoadCodecs.cpp) drops formats past
# its size without a word: when it is full, double it
DESC="the format registry has room (else double kNumArcsMax in src/core/LoadCodecs.cpp)"
# (Hash is listed too, but isn't one of them)
check sh -c "[ \$('$S' formats | grep -vx Hash | wc -l) -lt 144 ]"

# 7-Zip's language files (data/lang): each loads as upstream's CLang does
DESC="language files: all $(ls "$SRC"/data/lang/*.txt | wc -l) load as upstream reads them"
check python3 -I "$SRC/tests/check_lang.py" -q "$SRC/data/lang/en.ttt" "$SRC"/data/lang/*.txt
DESC="language files: 7zfm-qt's own strings load, with all of en.ttt's"
check sh -c "! python3 -I '$SRC/tests/check_lang.py' '$SRC/data/lang/7zfm-qt/en.ttt' '$SRC'/data/lang/7zfm-qt/*.txt | grep -v ' (100%)\$'"

# the .desktop file and the file managers' menu entries (tools/gen-menus.py)
# take their names from the same files
M="$FX/menus"
rm -rf "$M"
DESC="menu entries and .desktop file: written in every language"
check python3 -I "$SRC/tools/gen-menus.py" "$SRC/data/7zfm-qt.desktop" "$SRC/data/lang" "$M"
check grep -qxF 'Name[zh_TW]=解壓縮至此' "$M/kio/7zfm-qt-archive.desktop"
check grep -qxF 'Name[de]=7-Zip: Entpacken nach "*/"' "$M/nemo/7zfm-qt-extract-to.nemo_action"
check grep -qxF 'Name[sr@latin]=Dodaj u "*.7z"' "$M/fma/7zfm-qt-add-7z.desktop"
check grep -qxF 'GenericName[zh_TW]=壓縮公用程式' "$M/applications/7zfm-qt.desktop"
check grep -qxF 'Comment[zh_CN]=打开任何压缩包、磁盘映像或分区' "$M/applications/7zfm-qt.desktop"
DESC="menu entries: a translation's '\\' is escaped and its '&' mnemonic dropped"
check grep -qxF 'Name[az]=Burada Açmaq\\Çeşidləmək' "$M/kio/7zfm-qt-archive.desktop"
check grep -qxF 'Name[eu]=Gehitu artxibora...' "$M/kio/7zfm-qt-add.desktop"
DESC="menu entries: Open archive as a format, and testing a checksum file"
check grep -qxF 'X-KDE-Submenu[de]=7-Zip: Öffnen' "$M/kio/7zfm-qt-open-as.desktop"
check grep -qxF 'X-KDE-RequiredNumberOfUrls=1' "$M/kio/7zfm-qt-open-as.desktop"
check grep -qxF 'Exec=7zfm-qt %f "-t#:e"' "$M/kio/7zfm-qt-open-as.desktop"
check grep -q '^ItemsList=7zfm-qt-open;7zfm-qt-menu-open-as;' "$M/fma/7zfm-qt-menu.desktop"
check grep -qxF 'Exec=7zfm-qt --hash-test %F' "$M/kio/7zfm-qt-hash.desktop"
check grep -qxF 'Name[de]=Archiv überprüfen : Prüfsumme' "$M/fma/7zfm-qt-hash-test.desktop"
DESC="menu entries: Compress and email"
check grep -qxF 'Name[de]=Archivieren in "*.7z" und versenden' "$M/fma/7zfm-qt-add-7z-email.desktop"
check grep -qxF 'Exec=7zfm-qt --add-email %F' "$M/kio/7zfm-qt-add.desktop"
check test "$(ls "$M"/nemo | grep -c email)" = 1
DESC="menu entries: none for mng and mng2, which have no locale name"
check sh -c "! grep -rq '\\[mng' '$M'"
if command -v desktop-file-validate >/dev/null 2>&1; then
  DESC="the generated .desktop file is valid"
  check desktop-file-validate "$M/applications/7zfm-qt.desktop"
fi

for img in disk.img disk.vhdx disk.vmdk disk.qcow2; do
  DESC="$img lists GPT partitions"
  check sh -c "'$S' ls $img | grep -q '0.fat.fat' && '$S' ls $img | grep -q '1.linux.img'"
  DESC="$img: ext4 file read in place is byte-identical"
  check sh -c "'$S' cat $img 1.linux.img/docs/random.bin | cmp -s - content/docs/random.bin"
  DESC="$img: FAT32 file read in place"
  check sh -c "'$S' cat $img 0.fat.fat/FATFILE.TXT | cmp -s - fatcontent/FATFILE.TXT"
done

DESC="deep path inside ext4 inside VHDX"
check sh -c "'$S' cat disk.vhdx 1.linux.img/deep/a/b/c/leaf.txt | cmp -s - content/deep/a/b/c/leaf.txt"

# The PeaZip regression: opening a ~20 GiB partition must not touch its data.
DESC="opening the 20 GiB ext4 partition inside VHDX takes < 1 s"
check sh -c "s=\$(date +%s%N); '$S' ls disk.vhdx 1.linux.img >/dev/null; e=\$(date +%s%N); [ \$(( (e - s) / 1000000 )) -lt 1000 ]"

# Zip has no IInArchiveGetStream upstream either; 7zFM extracts such items
# (to RAM when small). core_smoke reports that as exit code 3.
DESC="stored zip entry has no in-place stream (same as Windows 7zFM)"
check sh -c "'$S' ls vhdx-in-zip.zip disk.vhdx >/dev/null 2>&1; [ \$? -eq 3 ]"

DESC="xz -> tar -> FAT chain opens in place"
check sh -c "'$S' cat small-fat.tar.xz small-fat.tar/small-fat.img/FATFILE.TXT | cmp -s - fatcontent/FATFILE.TXT"

# Raw CD images (src/formats/CdImage.cpp), with the FAT image as data track
python3 -I "$SRC/tests/make_cdimage.py" small-fat.img cd
DESC="CD .bin + .cue lists its tracks"
check sh -c "'$S' ls cd/cd.bin | cut -f3 | tr '\\n' ' ' | grep -qx 'Track01.iso Track02.wav Track03.wav '"
DESC="CD data track opens in place"
check sh -c "'$S' cat cd/cd.bin Track01.iso/FATFILE.TXT | cmp -s - fatcontent/FATFILE.TXT"
DESC="CD audio tracks read as WAV, pregap left out"
check sh -c "'$S' cat cd/cd.bin Track02.wav | tail -c +45 | cmp -s - cd/cd-track2.pcm && '$S' cat cd/cd.bin Track03.wav | tail -c +45 | cmp -s - cd/cd-track3.pcm"
DESC="MODE2 CD with no .cue opens straight to its files"
check sh -c "'$S' ls cd/mode2.bin | grep -q FATFILE.TXT"
DESC="CD with no .cue: audio found after the data track"
check sh -c "'$S' ls cd/bad.bin | cut -f3 | tr '\\n' ' ' | grep -qx 'Track01.iso Track02.wav '"
DESC="CD: a damaged data sector fails its EDC check"
check sh -c "rm -rf cd/x && '$S' x cd/bad.bin cd/x 2>&1 | grep -q 'Track01.iso: operation result 3'"
DESC="CD: an intact image extracts without errors"
check sh -c "rm -rf cd/x && '$S' x cd/cd.bin cd/x >/dev/null"

# The other disc image formats (src/formats/disc), from the same CD
python3 -I "$SRC/tests/make_discimages.py" small-fat.img cd
for img in cd/nrg.nrg cd/cdi.cdi cd/mds.mds cd/mds.mdf cd/gdi.gdi cd/ccd.ccd cd/ccd.img cd/multi.cue; do
  DESC="$img lists its tracks"
  check sh -c "'$S' ls '$img' | cut -f3 | tr '\\n' ' ' | grep -qx 'Track01.iso Track02.wav Track03.wav '"
  DESC="$img: data track opens in place"
  check sh -c "'$S' cat '$img' Track01.iso/FATFILE.TXT | cmp -s - fatcontent/FATFILE.TXT"
  DESC="$img: audio tracks read as WAV"
  check sh -c "'$S' cat '$img' Track02.wav | tail -c +45 | cmp -s - cd/cd-track2.pcm && '$S' cat '$img' Track03.wav | tail -c +45 | cmp -s - cd/cd-track3.pcm"
done
for img in cd/cso.cso cd/zso.zso cd/gc.ciso cd/isz.isz; do
  DESC="$img opens at its files"
  check sh -c "'$S' cat '$img' FATFILE.TXT | cmp -s - fatcontent/FATFILE.TXT"
done
DESC="ECM: sectors rebuilt with their EDC and ECC"
# the output isn't sector-aligned after its literal bytes: past the data
# track, a CD reader sees the rest as audio, whole sectors of it
n=$(( $(stat -c %s cd/ecm.bin) / 2352 - 40 ))
tail -c +$((40 * 2352 + 1)) cd/ecm.bin | head -c $((n * 2352)) > cd/ecm-rest.expected
check sh -c "'$S' cat cd/ecm.bin.ecm Track01.iso | cmp -s -n 81920 - small-fat.img && '$S' cat cd/ecm.bin.ecm Track02.wav | tail -c +45 | cmp -s - cd/ecm-rest.expected"
DESC="zisofs file decompresses"
check sh -c "'$S' cat cd/file.zisofs file.zisofs | cmp -s - cd/file.plain"
# CHDs made by chdman (tests/data/README.md)
DESC="CHD CD (cdlz, cdzl, cdfl): tracks, data and audio"
check sh -c "'$S' cat '$SRC/tests/data/cd.chd' Track01.iso/HDFILE.TXT | grep -qx 'hello from a CHD hard disk' && '$S' cat '$SRC/tests/data/cd.chd' Track02.wav | tail -c +45 | cmp -s - cd/cd-track2.pcm && '$S' cat '$SRC/tests/data/cd.chd' Track03.wav | tail -c +45 | cmp -s - cd/cd-track3.pcm"
seq 1 100000 > cd/numbers.txt
for chd in dvd dvd-zstd; do
  DESC="CHD $chd opens at its files"
  check sh -c "'$S' cat '$SRC/tests/data/$chd.chd' numbers.txt | cmp -s - cd/numbers.txt"
done
DESC="CHD hard disk opens at its file system"
check sh -c "'$S' cat '$SRC/tests/data/hd.chd' HDFILE.TXT | grep -qx 'hello from a CHD hard disk'"

# exFAT (src/formats/ExFatHandler.cpp): an image written by Linux's exfat
# driver, with long and non-BMP names, FAT chains and NoFatChain files, a
# file preallocated past its valid length (tests/data/README.md)
xz -dc "$SRC/tests/data/exfat.img.xz" > exfat.img
DESC="exFAT: every file extracts byte-identical"
check sh -c "rm -rf exfat-out && '$S' x exfat.img exfat-out >/dev/null && cd exfat-out && sha256sum -c --quiet '$SRC/tests/data/exfat.sha256' && test -d 'empty dir'"
DESC="exFAT partition of an MBR disk opens in place"
rm -f exfat-disk.img && truncate -s 10M exfat-disk.img
printf 'label: dos\nstart=2048, type=7\n' | sfdisk -q exfat-disk.img
dd if=exfat.img of=exfat-disk.img bs=512 seek=2048 conv=notrunc status=none
check sh -c "'$S' cat exfat-disk.img deep/a/b/c/leaf.txt | grep -qx deep"

# lzip (src/formats/LzipHandler.cpp), files made by lzip 1.25
seq 1 30000 > lzip-seq.txt
for f in seq multi; do
  DESC="lzip: $f.txt.lz decompresses"
  check sh -c "rm -rf lzip-out && '$S' x '$SRC/tests/data/lzip/$f.txt.lz' lzip-out >/dev/null && cmp -s lzip-out/$f.txt lzip-seq.txt"
done
DESC="lzip: an empty file decompresses"
check sh -c "rm -rf lzip-out && '$S' x '$SRC/tests/data/lzip/empty.lz' lzip-out >/dev/null && test -f lzip-out/empty && ! test -s lzip-out/empty"
DESC="lzip: a damaged file is an error"
python3 -I -c 'import sys; b = bytearray(open(sys.argv[1], "rb").read()); b[len(b) // 2] ^= 0x10; open(sys.argv[2], "wb").write(b)' "$SRC/tests/data/lzip/seq.txt.lz" lzip-bad.txt.lz
check sh -c "rm -rf lzip-out; '$S' x lzip-bad.txt.lz lzip-out >/dev/null 2>&1; [ \$? -ne 0 ]"

# LZ4 (src/formats/Lz4Handler.cpp), files made by lz4 1.10
seq 1 30000 > lz4-seq.txt
L4="$SRC/tests/data/lz4"
rm -rf lz4-in && mkdir lz4-in && cp "$L4"/*.lz4 lz4-in/
# a Linux kernel image is a legacy frame and its unpacked size
(cat "$L4/legacy.txt.lz4"; printf '\000\000\000\002') > lz4-in/kernel.txt.lz4
for f in seq options legacy kernel frames; do
  DESC="LZ4: $f.txt.lz4 decompresses"
  check sh -c "rm -rf lz4-out && '$S' x lz4-in/$f.txt.lz4 lz4-out >/dev/null && cmp -s lz4-out/$f.txt lz4-seq.txt"
done
DESC="LZ4: the size is shown when the frame has it"
check sh -c "'$S' ls '$L4/options.txt.lz4' | cut -f2 | grep -qx \$(wc -c < lz4-seq.txt)"
DESC="LZ4: an empty file decompresses"
check sh -c "rm -rf lz4-out && '$S' x '$L4/empty.lz4' lz4-out >/dev/null && test -f lz4-out/empty && ! test -s lz4-out/empty"
DESC="LZ4: damaged, cut and dictionary files are errors (CRC, unexpected end, unsupported)"
python3 -I -c 'import sys
b = open(sys.argv[1], "rb").read()
d = bytearray(b); d[len(d) // 2] ^= 0x10; open("lz4-bad.lz4", "wb").write(d)
open("lz4-cut.lz4", "wb").write(b[:len(b) // 2])
# the header of a frame that needs dictionary 7
open("lz4-dict.lz4", "wb").write(bytes.fromhex("04224d186550070000001a") + b[7:])
d = bytearray(b); d[-1] ^= 1; open("lz4-crc.lz4", "wb").write(d)' "$L4/seq.txt.lz4"
check sh -c "! '$S' t lz4-bad.lz4 >/dev/null 2>&1"
check sh -c "'$S' t lz4-cut.lz4 2>&1 | grep -q 'result 5'"
check sh -c "'$S' t lz4-crc.lz4 2>&1 | grep -q 'result 3'"
check sh -c "'$S' t lz4-dict.lz4 2>&1 | grep -q 'result 1'"
DESC="SquashFS: LZ4 blocks (mksquashfs -comp lz4, and -Xhc)"
for f in lz4 lz4hc; do
  check sh -c "rm -rf lz4-out && '$S' x '$L4/tree-$f.squashfs' lz4-out >/dev/null && diff -r '$SRC/tests/data/game/tree' lz4-out"
done

# Electron archives (src/formats/AsarHandler.cpp), packed by @electron/asar
AS="$SRC/tests/data/asar"
DESC="asar: extracts, with the file kept beside it, the link and the executable bit; SHA-256 checked"
check sh -c "rm -rf asar-out && '$S' x '$AS/app.asar' asar-out >/dev/null && grep -qx native asar-out/native/addon.node && test -x asar-out/run.sh && ! test -x asar-out/tree/readme.txt && [ \"\$(readlink asar-out/tree/data/link)\" = sub/text.txt ] && rm asar-out/tree/data/link && diff -r '$SRC/tests/data/game/tree' asar-out/tree"
DESC="asar: without its .unpacked folder, only that file is missing"
check sh -c "mkdir -p asar-lone && cp '$AS/app.asar' asar-lone/ && '$S' t asar-lone/app.asar > asar.log 2>&1; grep -q 'native/addon.node: operation result 4' asar.log && grep -q 'errors: 1$' asar.log"
DESC="asar: a changed byte fails its SHA-256"
python3 -I -c 'import sys; b = bytearray(open(sys.argv[1], "rb").read()); b[-5] ^= 1; open("asar-bad.asar", "wb").write(b)' "$AS/app.asar"
check sh -c "'$S' t asar-bad.asar 2>&1 | grep -q 'result 3'"

# EROFS images (src/formats/ErofsHandler.cpp), made by mkfs.erofs: one for
# each way of storing files
mkdir -p erofs-in erofs-want
xz -dc "$SRC/tests/data/erofs/tree.tar.xz" | tar -xf - -C erofs-want
for f in plain chunks lz4 lz4-old lz4-ancient lzma deflate zstd extents extfrag metabox metabox48 zdir; do
  xz -dc "$SRC/tests/data/erofs/$f.erofs.xz" > erofs-in/$f.erofs
  DESC="EROFS: $f image extracts"
  check sh -c "rm -rf erofs-out && '$S' x erofs-in/$f.erofs erofs-out >/dev/null && diff -r erofs-want erofs-out"
done
DESC="EROFS: the link, the hard link, the executable bit and the time are kept"
check sh -c "[ \"\$(readlink erofs-out/dir/link)\" = sub/again.txt ] && test erofs-out/hello.txt -ef erofs-out/dir/hard && test -x erofs-out/hello.txt && ! test -x erofs-out/text.txt && [ \$(stat -c %Y erofs-out/text.txt) = 1772600767 ]"
DESC="EROFS: damaged compressed data is an error"
python3 -I -c 'b = bytearray(open("erofs-in/zstd.erofs", "rb").read())
i = b.index(bytes.fromhex("28b52ffd")); b[i + 4] |= 8; open("erofs-bad.erofs", "wb").write(b)'
check sh -c "'$S' t erofs-bad.erofs 2>&1 | grep -q 'result 2'"

# Btrfs volumes (src/formats/BtrfsHandler.cpp), by tests/make_btrfs.sh
mkdir -p btrfs
for f in dup nodes4k nodes64k raid0 inuse; do
  xz -dc "$SRC/tests/data/btrfs/$f.btrfs.xz" > btrfs/$f.img
done
SUMS="$SRC/tests/data/btrfs/tree.sha256"
for f in dup nodes4k nodes64k inuse; do
  DESC="Btrfs: $f: every file is as Linux reads it, also in subvolumes and snapshots"
  check sh -c "rm -rf btrfs/$f && '$S' x btrfs/$f.img btrfs/$f >/dev/null && cd btrfs/$f && sha256sum --quiet -c '$SUMS' && [ \$(find . -type f | wc -l) = \$(wc -l < '$SUMS') ]"
done
DESC="Btrfs: links, the executable bit and the time are kept; hard links stay in their subvolume"
check sh -c "cd btrfs/dup && [ \"\$(readlink link)\" = hello.txt ] && test links/a -ef dir/c && [ \$(stat -c %h sub/in/a.txt) = 2 ] && test -x hello.txt && [ \$(stat -c %Y text.txt) = 1772600767 ] && ! test -e gone"
DESC="Btrfs: with one device of two, what is on the other is unavailable, the rest is right"
check sh -c "'$S' x btrfs/raid0.img btrfs/raid0 > btrfs/raid0.log 2>&1; grep -q 'random: operation result 4' btrfs/raid0.log && ! grep 'operation result [^4]' btrfs/raid0.log && cd btrfs/raid0 && sha256sum -c '$SUMS' 2>/dev/null | grep -c OK | grep -qx \$((\$(wc -l < '$SUMS') - \$(grep -c 'operation result' ../raid0.log)))"
# the first of the two copies of each tree node and of a file's data, and
# then both copies of the data
python3 -I - "btrfs/dup/random" <<'PY'
import sys
d = bytearray(open("btrfs/dup.img", "rb").read()); r = open(sys.argv[1], "rb").read()[4096:4160]
fsid = bytes(d[0x10020:0x10030]); seen = set(); pos = 0x100000
while (pos := d.find(fsid, pos + 1)) >= 0:
    if (pos - 32) % 4096 == 0 and pos - 32 != 0x4000000:
        addr = bytes(d[pos + 16:pos + 24])
        if addr not in seen:
            seen.add(addr); d[pos + 200] ^= 1
i = d.find(r); d[i] ^= 1
d[0x10000 + 0x300] ^= 1
open("btrfs/copy2.img", "wb").write(d)
j = d.find(r); d[j] ^= 1
open("btrfs/bad.img", "wb").write(d)
PY
DESC="Btrfs: the second copy is read when the first is damaged, the superblock's too"
check sh -c "rm -rf btrfs/copy2 && '$S' x btrfs/copy2.img btrfs/copy2 >/dev/null && cd btrfs/copy2 && sha256sum --quiet -c '$SUMS'"
DESC="Btrfs: with both copies damaged, the file fails its checksum, and only it"
check sh -c "'$S' t btrfs/bad.img > btrfs/bad.log 2>&1; grep -q 'random: operation result 3' btrfs/bad.log && grep -q 'errors: 1$' btrfs/bad.log"
DESC="Btrfs: over the limit, older snapshots are left empty, and the subvolume in use isn't"
check sh -c "[ \"\$(Z7QT_BTRFS_MAX_ITEMS=1 '$S' cat btrfs/dup.img sub/changed.txt)\" = newest ] && [ -z \"\$(Z7QT_BTRFS_MAX_ITEMS=1 '$S' ls btrfs/dup.img snaps/first)\" ] && [ \"\$('$S' cat btrfs/dup.img snaps/first/changed.txt)\" = old ]"

# XFS volumes (src/formats/XfsHandler.cpp), by tests/make_xfs.sh
mkdir -p xfs
for f in v5 v5small v4 rt inuse; do
  xz -dc "$SRC/tests/data/xfs/$f.xfs.xz" > xfs/$f.img
done
xz -dc "$SRC/tests/data/xfs/tree.sha256.xz" > xfs/tree.sha256
for f in v5 v5small v4; do
  DESC="XFS: $f: every file is as Linux reads it"
  check sh -c "rm -rf xfs/$f && '$S' x xfs/$f.img xfs/$f >/dev/null && cd xfs/$f && sha256sum --quiet -c ../tree.sha256 && [ \$(find . -type f | wc -l) = \$(wc -l < ../tree.sha256) ]"
  DESC="XFS: $f: links, the executable bit and the time are kept"
  check sh -c "cd xfs/$f && [ \"\$(readlink link)\" = hello.txt ] && [ \$(readlink dir/longlink | wc -c) = 801 ] && test links/a -ef dir/c && [ \$(stat -c %h links/b) = 3 ] && test -x hello.txt && [ \$(stat -c %Y text.txt) = 1772600767 ]"
done
DESC="XFS: a file on a realtime device is unavailable, the others extract"
check sh -c "'$S' t xfs/rt.img > xfs/rt.log 2>&1; grep -q 'rt/file: operation result 4' xfs/rt.log && grep -q 'errors: 1$' xfs/rt.log && [ \$('$S' cat xfs/rt.img plain.txt) = plain ]"
# the inode of random (found by its size) with one bit changed
python3 -I - <<'PY'
d = bytearray(open("xfs/v5.img", "rb").read()); size = (70000).to_bytes(8, "big")
for o in range(0, len(d), 512):
    if d[o:o + 2] == b"IN" and d[o + 56:o + 64] == size and d[o + 2] >> 4 == 8:
        d[o + 190] ^= 1
open("xfs/bad.img", "wb").write(d)
PY
DESC="XFS: a file whose inode fails its checksum is an error, and only it"
check sh -c "'$S' t xfs/bad.img > xfs/bad.log 2>&1; grep -q 'random: operation result 2' xfs/bad.log && grep -q 'errors: 1$' xfs/bad.log"

# LVM (src/formats/LvmHandler.cpp), by tests/make_lvm.sh
mkdir -p lvm
for f in one pair1 pair2 alone; do
  xz -dc "$SRC/tests/data/lvm/$f.pv.xz" > lvm/$f.img
done
cp "$SRC"/tests/data/lvm/*.sha256 lvm/
DESC="LVM: linear, extended and striped volumes are as Linux reads them"
check sh -c "rm -rf lvm/one; '$S' x lvm/one.img lvm/one > lvm/one.log 2>&1; cd lvm/one && sha256sum --quiet -c ../test-vg.sha256"
DESC="LVM: a snapshot, a thin pool and volume, and a RAID1 are unsupported; hidden parts aren't listed"
check sh -c "[ \$(grep -cE '^(snap|pool|thin|mirror).img: operation result 1$' lvm/one.log) = 4 ] && grep -q '^files: 9, errors: 4$' lvm/one.log"
DESC="LVM: the ext4 in a volume opens in place"
check sh -c "[ \"\$('$S' cat lvm/one.img root.img/hello.txt)\" = hello ] && [ \"\$('$S' cat lvm/one.img root.img/numbers.txt | tail -n 1)\" = 200000 ]"
DESC="LVM: volumes that need another disk are unavailable, the others extract"
check sh -c "rm -rf lvm/pair; '$S' x lvm/pair1.img lvm/pair > lvm/pair.log 2>&1; [ \$(grep -cE '^(second|both|striped).img: operation result 4$' lvm/pair.log) = 3 ] && grep -q 'errors: 3$' lvm/pair.log && cd lvm/pair && sha256sum --quiet -c ../pair.sha256"

# encrypted volumes, which aren't decrypted (src/formats/ExtHandler.cpp,
# LuksVolume.cpp)
xz -dc "$SRC/tests/data/encrypted/fscrypt.img.xz" > fscrypt.img
DESC="ext4: with an encrypted folder, the volume opens and the other files are read"
check sh -c "'$S' cat fscrypt.img plain/p.txt | grep -qx 'plain text'"
DESC="ext4: encrypted files are unsupported, not extracted as they are; long names are kept apart"
check sh -c "'$S' t fscrypt.img > fscrypt.log 2>&1; [ \$(grep -c 'enc/.*: operation result 1 (encrypted)' fscrypt.log) = 6 ] && [ \$(cut -d: -f1 fscrypt.log | grep '^enc/' | sort -u | wc -l) = 6 ] && grep -q 'errors: 6$' fscrypt.log"
DESC="LUKS: versions 1 and 2 are recognized, other versions aren't"
printf 'LUKS\272\276\000\001' > luks1.img; printf 'LUKS\272\276\000\002' > luks2.img; printf 'LUKS\272\276\000\003' > luks3.img
for i in 1 2 3; do head -c 4096 /dev/zero >> luks$i.img; done
check sh -c "'$S' ls luks1.img && '$S' ls luks2.img && ! '$S' ls luks3.img 2>/dev/null"

# Android updates (src/formats/AndroidPayload.cpp), by tests/make_payload.py
mkdir -p payload
python3 -I "$SRC/tests/make_payload.py" payload erofs-in/lz4.erofs
DESC="payload.bin: partitions extract (stored, xz, bzip2, zeros, out of order, holes)"
check sh -c "rm -rf payload-out && '$S' x payload/payload.bin payload-out >/dev/null && for n in boot system vbmeta vendor; do cmp payload-out/\$n.img payload/\$n.want || exit 1; done"
DESC="payload.bin: an EROFS partition opens in place"
check sh -c "'$S' cat payload/payload.bin vendor.img/dir/tail.txt | cmp - erofs-want/dir/tail.txt"
DESC="payload.bin: a changed byte fails the partition's SHA-256"
check sh -c "'$S' t payload/damaged.bin 2>&1 | grep -q 'boot.img: operation result 3'"
DESC="payload.bin: an incremental update's patched partitions are unsupported, the others extract"
check sh -c "rm -rf payload-out && '$S' x payload/delta.bin payload-out > payload.log 2>&1; grep -q 'system.img: operation result 1' payload.log && grep -q 'errors: 1$' payload.log && cmp payload-out/boot.img payload/boot.want"

# GameCube and Wii discs (src/formats/disc/DiscGameCube.cpp, DiscNintendo.cpp):
# containers by dolphin-tool and wit of the disc tests/make_gcdisc.py writes
GC="$SRC/tests/data/gamecube"
mkdir -p gcdisc
python3 -I "$SRC/tests/make_gcdisc.py" gcdisc/gc.iso
python3 -I "$SRC/tests/make_gcdisc.py" gcdisc/pad.iso pad
cp "$GC"/*.rvz "$GC"/*.wia "$GC"/*.gcz gcdisc/
for f in gc-purge.wia gc.wbfs; do xz -dc "$GC/$f.xz" > gcdisc/$f; done
DESC="GameCube: a disc's files extract"
check sh -c "rm -rf gc-out && '$S' x gcdisc/gc.iso gc-out >/dev/null && diff -r gcdisc/gc.iso.tree gc-out"
# image() <file> <item>: the image a container holds, on stdout
image() { CORE_SMOKE_FORMAT='*' "$S" cat "$1" "$2"; }
for f in gc.rvz gc-bzip2.wia gc-purge.wia gc.gcz; do
  DESC="GameCube: $f holds the same image, and opens at its files"
  image gcdisc/$f "${f%.*}.iso" > gcdisc/out.iso || :
  check cmp -s gcdisc/out.iso gcdisc/gc.iso
  check sh -c "'$S' cat gcdisc/$f files/data/a.bin | cmp -s - gcdisc/gc.iso.tree/files/data/a.bin"
done
DESC="GameCube: an RVZ's packed padding is made again"
image gcdisc/pad.rvz pad.iso > gcdisc/out.iso || :
check cmp -s gcdisc/out.iso gcdisc/pad.iso
DESC="WBFS: the image, in whole blocks; also split"
image gcdisc/gc.wbfs gc.iso | head -c $(wc -c < gcdisc/gc.iso) > gcdisc/out.iso || :
check cmp -s gcdisc/out.iso gcdisc/gc.iso
mkdir -p gcdisc/split
head -c 2500000 gcdisc/gc.wbfs > gcdisc/split/gc.wbfs
rm -f gcdisc/split/gc.wbf1
check sh -c "! '$S' t gcdisc/split/gc.wbfs >/dev/null 2>&1"
tail -c +2500001 gcdisc/gc.wbfs > gcdisc/split/gc.wbf1
check sh -c "'$S' cat gcdisc/split/gc.wbfs files/z/last.txt | cmp -s - gcdisc/gc.iso.tree/files/z/last.txt"
# with changed bytes in the partition, so hashes that aren't the data's
for f in wii.rvz wii.wia; do
  DESC="Wii: $f gives the encrypted disc back (hashes, exceptions, padding)"
  check sh -c "[ \"\$(CORE_SMOKE_FORMAT='*' '$S' cat gcdisc/$f wii.iso | sha256sum | cut -d' ' -f1)\" = 8cc3ad68928027938d49fae00c5591fcd483acd7b4c4ddebb2c10b989d943562 ]"
done
DESC="GCZ: a changed byte fails its block's checksum"
python3 -I -c 'b = bytearray(open("gcdisc/gc.gcz", "rb").read()); b[-9] ^= 1; open("gcdisc/bad.gcz", "wb").write(b)'
check sh -c "CORE_SMOKE_FORMAT='*' '$S' t gcdisc/bad.gcz 2>&1 | grep -q 'result 2'"

# forensic images (src/formats/disc/DiscEwf.cpp), by libewf's tools
EW="$SRC/tests/data/ewf"
mkdir -p ewf ewf/part
cp "$EW"/*.?01 ewf/
for f in set.E01 set.E02 set.E03 set.E04 disk.raw; do xz -dc "$EW/$f.xz" > ewf/$f; done
for f in disk.E01 set.E01 smart.s01; do
  DESC="E01: $f holds the disk, and its MD5 is right"
  image ewf/$f "${f%.*}.img" > ewf/out.raw || :
  check cmp -s ewf/out.raw ewf/disk.raw
  check sh -c "CORE_SMOKE_FORMAT='*' '$S' t ewf/$f >/dev/null 2>&1"
done
DESC="E01: opens at the disk's partition"
check sh -c "'$S' ls ewf/disk.E01 | grep -q 'hello.txt'"
DESC="E01: a missing file of the set is unavailable data"
cp ewf/set.E01 ewf/set.E02 ewf/part/
check sh -c "CORE_SMOKE_FORMAT='*' '$S' t ewf/part/set.E01 2>&1 | grep -q 'result 4'"
DESC="E01: a damaged table is read from its copy; a damaged chunk and a wrong MD5 are errors"
python3 -I -c '
import struct, zlib
d = open("ewf/disk.E01", "rb").read()
def save(name, *at):
    b = bytearray(d)
    for i in at: b[i] ^= 1
    return b
t = d.index(b"table\0") + 76 + 24 + 8
open("ewf/table.E01", "wb").write(save("table", t))
open("ewf/tables.E01", "wb").write(save("tables", t, d.index(b"table2\0") + 76 + 24 + 8))
h = d.index(b"hash\0") + 76
b = save("md5", h); b[h + 32:h + 36] = struct.pack("<I", zlib.adler32(bytes(b[h:h + 32])))
open("ewf/md5.E01", "wb").write(b)'
check sh -c "CORE_SMOKE_FORMAT='*' '$S' t ewf/table.E01 >/dev/null 2>&1"
check sh -c "CORE_SMOKE_FORMAT='*' '$S' t ewf/tables.E01 2>&1 | grep -q 'result 2'"
check sh -c "CORE_SMOKE_FORMAT='*' '$S' t ewf/md5.E01 2>&1 | grep -q 'result 3'"

# zip paths with '\' (src/formats/WinPathZip.cpp): folders, also when made
# on Unix, where the panel says so and can keep them as names (its Revert;
# CORE_SMOKE_KEEP_BACKSLASHES=1 here)
python3 -I -c '
import sys, zipfile
def add(z, name, data, system):
    i = zipfile.ZipInfo(name); i.create_system = system
    i.external_attr = 0x20 if system == 0 else (0o644 << 16)
    z.writestr(i, data)
with zipfile.ZipFile(sys.argv[1], "w") as z:
    add(z, "dir\\sub\\file.txt", b"win\n", 0)
    add(z, "dir\\other.txt", b"win2\n", 0)
with zipfile.ZipFile(sys.argv[2], "w") as z:
    add(z, "weird\\name.txt", b"unix\n", 3)
' winpath.zip unixpath.zip
DESC="zip made on Windows: '\\' separates folders"
check sh -c "'$S' ls winpath.zip dir | cut -f3 | tr '\\n' ' ' | grep -qx 'sub other.txt '"
DESC="zip made on Windows: extracts into folders"
check sh -c "rm -rf winpath-out && '$S' x winpath.zip winpath-out >/dev/null && grep -qx win winpath-out/dir/sub/file.txt"
DESC="zip made on Windows: no notice, and kept names don't change it"
check sh -c "[ \$('$S' backslashes winpath.zip) = none ] && CORE_SMOKE_KEEP_BACKSLASHES=1 '$S' ls winpath.zip dir | cut -f3 | tr '\\n' ' ' | grep -qx 'sub other.txt '"
DESC="zip made on Unix: '\\' separates folders, with the notice"
check sh -c "[ \$('$S' backslashes unixpath.zip) = unix ] && '$S' ls unixpath.zip weird | cut -f3 | grep -qx name.txt"
DESC="zip made on Unix: kept, '\\' is part of the name (extracted too)"
check sh -c "CORE_SMOKE_KEEP_BACKSLASHES=1 '$S' ls unixpath.zip | cut -f3 | grep -qxF 'weird\\name.txt' && rm -rf unixpath-out && CORE_SMOKE_KEEP_BACKSLASHES=1 '$S' x unixpath.zip unixpath-out >/dev/null && grep -qx unix 'unixpath-out/weird\\name.txt'"
DESC="zip made on Unix: kept names stay kept after an update reopens it"
printf 'added\n' > unixpath-added.txt
check sh -c "cp unixpath.zip unixpath-upd.zip && CORE_SMOKE_KEEP_BACKSLASHES=1 '$S' add unixpath-upd.zip '' \"\$PWD/unixpath-added.txt\" | grep -qxF 'weird\\name.txt' && '$S' ls unixpath-upd.zip weird | cut -f3 | grep -qx name.txt"

# names Windows can't store (src/core/WinFsNames.cpp): kept on Linux file
# systems, replaced as Windows 7-Zip does on FAT, exFAT, NTFS and SMB
python3 -I -c '
import sys, zipfile
with zipfile.ZipFile(sys.argv[1], "w") as z:
    for n in ["weird\\name.txt", "a:b.txt", "q?.txt", "CON.txt", "trail.", "dir:x/inner.txt"]:
        i = zipfile.ZipInfo(n); i.create_system = 3; i.external_attr = 0o644 << 16
        z.writestr(i, b"x\n")
' winnames.zip
DESC="Linux destination: names kept"
check sh -c "rm -rf winnames-posix && Z7QT_WINDOWS_NAMES=0 '$S' x winnames.zip winnames-posix >/dev/null && test -f 'winnames-posix/a:b.txt' && test -f 'winnames-posix/trail.' && test -f 'winnames-posix/dir:x/inner.txt'"
DESC="Windows destination: names made storable, as Windows 7-Zip does"
check sh -c "rm -rf winnames-win && CORE_SMOKE_KEEP_BACKSLASHES=1 Z7QT_WINDOWS_NAMES=1 '$S' x winnames.zip winnames-win >/dev/null && cd winnames-win && test \"\$(find . -type f | LC_ALL=C sort | tr '\\n' ' ')\" = './_CON.txt ./a_b.txt ./dir_x/inner.txt ./q_.txt ./trail_ ./weird_name.txt '"
DESC="FAT and SMB mounts keep Windows' rules"
check sh -c "awk '{for (i = 1; i <= NF; i++) if (\$i == \"-\") { print \$5, \$(i + 1); break }}' /proc/self/mountinfo | while read -r m t; do case \$t in vfat|exfat|ntfs3|cifs) [ \"\$('$S' fstype \"\$m\")\" = windows ] || exit 1;; ext4|tmpfs|btrfs|xfs) [ \"\$('$S' fstype \"\$m\")\" = posix ] || exit 1;; esac; done"

# RAR: listing and full extraction through the Agent, compared with the
# source tree and with upstream 7zz (built from the same sources).
# test4.rar is store-only (rar 7.x cannot write RAR4); the rest need 'rar'.
SEVENZZ=$(dirname "$S")/7zz
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
rar_x() {  # rar_x <archive> [password]: Agent and 7zz extraction match content/
  rm -rf "$T/a" "$T/z"
  CORE_SMOKE_PASSWORD=${2:-} "$S" x "$1" "$T/a" >/dev/null || return 1
  "$SEVENZZ" x -y -p"${2:-}" -o"$T/z" "$1" >/dev/null || return 1
  diff -r content "$T/a" >/dev/null && diff -r "$T/z" "$T/a" >/dev/null
}
rar_ls() {
  "$S" ls "$@" > "$T/ls" && grep -qx 'F	30	hello.txt' "$T/ls" && grep -q '^D.*	docs$' "$T/ls"
}
rar_type() { "$SEVENZZ" l -slt "$1" | grep -qx "Type = $2"; }

DESC="RAR4 (generated, stored) is opened by the Rar handler"
check rar_type test4.rar Rar
DESC="RAR4 listing"
check rar_ls test4.rar
DESC="RAR4 extraction"
check rar_x test4.rar

if [ -f test5.rar ]; then
  DESC="RAR5 is opened by the Rar5 handler"
  check rar_type test5.rar Rar5
  for a in test5.rar solid.rar vol.part1.rar; do
    DESC="$a listing"
    check rar_ls $a
    DESC="$a extraction"
    check rar_x $a
  done
  DESC="solid.rar is solid"
  check sh -c "'$SEVENZZ' l -slt solid.rar | grep -qx 'Solid = +'"
  DESC="vol.part1.rar opens all 3 volumes"
  check sh -c "'$SEVENZZ' l vol.part1.rar | grep -qx 'Volumes = 3' && '$S' ls vol.part1.rar docs | grep -qx 'F	3000000	random.bin'"

  DESC="encrypted headers: no password -> open fails"
  check sh -c "! '$S' ls enc.rar >/dev/null 2>&1"
  DESC="encrypted headers: wrong password -> open fails"
  check sh -c "! CORE_SMOKE_PASSWORD=wrong '$S' ls enc.rar >/dev/null 2>&1"
  DESC="encrypted headers: listing with password"
  check sh -c "CORE_SMOKE_PASSWORD=secret '$S' ls enc.rar | grep -qx 'F	30	hello.txt'"
  DESC="encrypted headers: extraction with password"
  check rar_x enc.rar secret
  DESC="encrypted data: listed without password"
  check rar_ls encdata.rar
  DESC="encrypted data: extraction without password fails"
  check sh -c "rm -rf '$T/n'; ! '$S' x encdata.rar '$T/n' >/dev/null 2>&1"
  DESC="encrypted data: wrong password reports errors"
  check sh -c "rm -rf '$T/n'; ! CORE_SMOKE_PASSWORD=wrong '$S' x encdata.rar '$T/n' >/dev/null 2>&1"
  DESC="encrypted data: extraction with password"
  check rar_x encdata.rar secret
else
  echo "SKIP: RAR5 fixtures ('rar' not installed)"
fi

# Game archives (src/formats/game), made by tests/make_gamearchives.py: each
# holds the files in tests/data/game/tree
G="$SRC/tests/data/game"
same_tree() {  # same_tree <archive> [password]
  rm -rf "$T/g"
  if [ $# -ge 2 ]; then
    CORE_SMOKE_PASSWORD=$2 "$S" x "$1" "$T/g" >/dev/null 2>&1 || return 1
  else
    "$S" x "$1" "$T/g" >/dev/null 2>&1 || return 1
  fi
  diff -r "$G/tree" "$T/g" >/dev/null
}
GODOT_KEY=000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f
for f in godot3.pck godot4.pck godot44.pck godot4-game.exe; do
  DESC="Godot: $f extracts"
  check same_tree "$G/$f"
done
DESC="Godot: encrypted pack with its key"
check same_tree "$G/godot4-enc.pck" $GODOT_KEY
DESC="Godot: encrypted pack without a key doesn't open"
check sh -c "! '$S' ls '$G/godot4-enc.pck' >/dev/null 2>&1"
DESC="Godot: encrypted pack with a wrong key doesn't open"
check sh -c "! CORE_SMOKE_PASSWORD=ff$(echo $GODOT_KEY | cut -c3-) '$S' ls '$G/godot4-enc.pck' >/dev/null 2>&1"

for f in renpy3.rpa renpy3-p5.rpa renpy2.rpa renpy1.rpi; do
  DESC="Ren'Py: $f extracts"
  check same_tree "$G/$f"
done

for f in Game.rgssad Game.rgss3a; do
  DESC="RPG Maker: $f extracts"
  check same_tree "$G/$f"
done
DESC="RPG Maker MV: an image decrypts (key from its PNG header)"
check sh -c "'$S' cat '$G/mv/www/img/pictures/pic.rpgmvp' pic.png | cmp -s - '$G/tree-png.png'"
DESC="RPG Maker MZ: an image decrypts (key from its PNG header)"
check sh -c "'$S' cat '$G/mv-nokey/pic.png_' pic.png | cmp -s - '$G/tree-png.png'"
DESC="RPG Maker MZ: audio with the key typed in"
check sh -c "CORE_SMOKE_PASSWORD=d41d8cd98f00b204e9800998ecf8427e '$S' cat '$G/mv-nokey/song.ogg_' song.ogg | cmp -s - '$G/tree-ogg.ogg'"
DESC="RPG Maker MZ: audio without a key doesn't open"
check sh -c "! '$S' ls '$G/mv-nokey/song.ogg_' >/dev/null 2>&1"

# DxLib archives (src/formats/game/DxArchive.cpp), WOLF RPG Editor's .wolf:
# the key read back from the header (versions 6 and 1), DxLib's default key,
# a password; packed files, and a Shift-JIS name
dx_tree() {  # dx_tree <archive> [password]
  rm -rf "$T/dx"
  CORE_SMOKE_PASSWORD=${2:-} "$S" x "$1" "$T/dx" >/dev/null 2>&1 || return 1
  printf 'WOLF RPG \343\202\250\343\203\207\343\202\243\343\202\277\343\203\274\n' | cmp -s - "$T/dx/日本語.txt" || return 1
  rm "$T/dx/日本語.txt" && diff -r "$G/tree" "$T/dx" >/dev/null
}
for f in dxlib-v6.wolf dxlib-v1.dxa dxlib-v4-default.dxa; do
  DESC="DxLib: $f extracts"
  check dx_tree "$G/$f"
done
DESC="DxLib: an archive with a password extracts with it"
check dx_tree "$G/dxlib-v2-password.wolf" wolfpass
DESC="DxLib: an archive with a password doesn't open with a wrong one"
check sh -c "! CORE_SMOKE_PASSWORD=wrong '$S' ls '$G/dxlib-v2-password.wolf' >/dev/null 2>&1"

for f in valve1.vpk valve2_dir.vpk quake.pak sin.pak; do
  DESC="Valve and id: $f extracts"
  check same_tree "$G/$f"
done
DESC="Valve: a .vpk without its archives keeps what it has itself"
check sh -c "mkdir -p '$T/v' && cp '$G/valve2_dir.vpk' '$T/v/' && '$S' t '$T/v/valve2_dir.vpk' > '$T/v.log' 2>&1; grep -q 'data/numbers.bin: operation result 4' '$T/v.log' && grep -q 'errors: 2$' '$T/v.log'"
DESC="Doom: maps, sprites and flats are folders"
check sh -c "rm -rf '$T/g' && '$S' x '$G/doom.wad' '$T/g' >/dev/null 2>&1 && cd '$T/g' && [ \"\$(find . -type f | LC_ALL=C sort | tr '\n' ' ')\" = './DEMO1 ./F_START/F1_START/STEP1 ./F_START/SKY ./MAP01/BEHAVIOR ./MAP01/LINEDEFS ./MAP01/THINGS ./MAP02/LINEDEFS ./MAP02/THINGS ./MAP03/TEXTMAP ./MAP03/ZNODES ./PLAYPAL ./S_START/STEP1 ./S_START/VILE[1 ' ] && grep -qx 'things 2' MAP02/THINGS && grep -qx 'a flat' F_START/F1_START/STEP1"
DESC="Half-Life: a WAD3 lists its textures"
check sh -c "'$S' cat '$G/halflife.wad' '{FENCE.mip' | grep -qx see-through"

for f in kirikiri.xp3 kirikiri-plain.xp3 kirikiriz.xp3 kirikiri-game.exe; do
  DESC="KiriKiri: $f extracts"
  check same_tree "$G/$f"
done
DESC="KiriKiri: a damaged file fails its Adler-32"
python3 -I -c 'import sys; d=bytearray(open(sys.argv[1],"rb").read()); i=d.find(bytes(range(40,60))); d[i]^=0xFF; open(sys.argv[2],"wb").write(d)' "$G/kirikiri.xp3" "$T/bad.xp3"
check sh -c "rm -rf '$T/b'; ! '$S' x '$T/bad.xp3' '$T/b' >/dev/null 2>&1"

for f in morrowind.bsa oblivion.bsa skyrim.bsa skyrim-stored.bsa skyrimse.bsa fallout4.ba2 starfield.ba2; do
  DESC="Bethesda: $f extracts"
  check same_tree "$G/$f"
done
DESC="Bethesda: a BA2 texture gets its DDS header back"
check sh -c "'$S' cat '$G/fallout4-textures.ba2' textures/stone.dds | cmp -s - '$G/tree-stone.dds'"
for t in normal_n sky bc7; do
  DESC="Bethesda: BA2 texture $t.dds gets DirectXTex's header (legacy BC5, an RGBA8 cubemap, DX10 for BC7)"
  check sh -c "'$S' cat '$G/fallout4-formats.ba2' textures/$t.dds | cmp -s - '$G/tree-$t.dds'"
done

for f in unity-lz4.unity3d unity-lzma.unity3d unity/sharedassets0.assets; do
  DESC="Unity: $f gives its TextAsset"
  check sh -c "'$S' cat '$G/$f' TextAsset/readme.txt | cmp -s - '$G/tree/readme.txt'"
  DESC="Unity: $f gives its texture as TGA (from the .resS)"
  check sh -c "'$S' cat '$G/$f' Texture2D/pixels.tga | cmp -s - '$G/tree-pixels.tga'"
done
DESC="Unity: a bundle's serialized file opens by its header"
check sh -c "'$S' ls '$G/unity-lz4.unity3d' Files/CAB-0123456789abcdef | grep -q TextAsset"

# made by repak (trumank/repak): every pak version, each compression it writes
for f in unreal-v1.pak unreal-v3-zlib.pak unreal-v5-zlib.pak unreal-v7-gzip.pak unreal-v8a-zlib.pak \
    unreal-v8b-zlib.pak unreal-v9-zstd.pak unreal-v11.pak unreal-v11-zlib.pak unreal-v11-lz4.pak; do
  DESC="Unreal: $f extracts"
  check same_tree "$G/$f"
done

# Oodle blocks (src/formats/game/Oodle.cpp), cut from oozextract's test
# streams: each codec (Kraken, Mermaid, Selkie, Leviathan, LZNA, Bitknit,
# LZB16), restarts, a one-symbol Huffman table and a file of two blocks;
# version 3 names Oodle by flag 4
for f in unreal-v8b-oodle.pak unreal-v3-oodle.pak; do
  DESC="Unreal: $f's Oodle blocks decode"
  check sh -c "rm -rf '$T/o' && '$S' x '$G/$f' '$T/o' >/dev/null 2>&1 && cd '$T/o' && for x in \$(find . -type f | sed 's|^[.]/||'); do grep -q \"  \$x\$\" '$G/unreal-oodle.sha256' || exit 1; done && sha256sum -c --ignore-missing --quiet '$G/unreal-oodle.sha256'"
done
DESC="Unreal: a damaged Oodle block is a data error"
check sh -c "cp '$G/unreal-v8b-oodle.pak' '$T/bad.pak' && printf '\\377\\377\\377\\377' | dd of='$T/bad.pak' bs=1 seek=300 conv=notrunc 2>/dev/null && '$S' t '$T/bad.pak' 2>&1 | grep -q 'errors: [1-9]'"

DESC="Inno Setup: a 6.0 installer (LZMA and stored chunks) extracts, checksums checked"
check sh -c "rm -rf '$T/inno'; '$S' x '$G/inno6-setup.exe' '$T/inno' >/dev/null 2>&1 && diff -r '$G/tree' '$T/inno/app' >/dev/null"
DESC="core_smoke t tests without writing"
check sh -c "'$S' t '$G/inno6-setup.exe' | grep -q 'errors: 0'"

DESC="InstallShield: a version 6 cabinet (deflate and obfuscated files, a chain of links) extracts, MD5s checked"
check same_tree "$G/installshield/data1.cab"
for f in data1.cab data2.cab; do
  DESC="InstallShield: version 5 cabinets with whole deflate streams, a file split over them ($f)"
  check same_tree "$G/installshield5/$f"
done

# InstallShield setup.exe (src/formats/installer/ISSetup.cpp): the files
# after the launcher, plain, XORed both ways and compressed, in both record
# layouts, and InstallShield 10.5's text records (with a CodeView block first)
for f in issetup-plain.exe issetup-xor.exe issetup-stream.exe issetup-stream4.exe issetup-text.exe issetup-text-nb10.exe; do
  DESC="InstallShield setup: $f extracts"
  check same_tree "$G/$f"
done

# InstallShield 3 (src/formats/installer/InstallShield3.cpp): made from the
# tree by InstallShield 3.0's ICOMP.EXE, the split sets by its SPLIT.EXE, with
# a file of their own (noise.bin stored, words.txt compressed) running over
# the volumes
I3="$G/installshield3"
for f in tree.z tree-fast.z tree-stored.z; do
  DESC="InstallShield 3: $f extracts"
  check same_tree "$I3/$f"
done
for f in stored.1:noise.bin stored.3:noise.bin stored.5:noise.bin packed.1:words.txt packed.2:words.txt; do
  DESC="InstallShield 3: the split set ${f%%:*} belongs to extracts"
  check sh -c "rm -rf '$T/g'; '$S' x '$I3/${f%%:*}' '$T/g' >/dev/null 2>&1 && cd '$T/g' && grep '${f#*:}' '$I3/extra.sha256' | sha256sum -c >/dev/null && rm '${f#*:}' && diff -r '$G/tree' '$T/g' >/dev/null"
done
DESC="InstallShield 3: a volume without the rest of its set opens with its own files"
check sh -c "rm -rf '$T/i3' && mkdir -p '$T/i3' && cp '$I3/stored.3' '$T/i3/' && '$S' t '$T/i3/stored.3' | grep -q 'errors: 0'"

# PowerISO DAA (src/formats/disc/DiscPowerIso.cpp): made by PowerISO 1.6 for
# Linux (version 0x100) and PowerISO 9.5's piso.exe (0x110, split in 1 MB parts)
DA="$SRC/tests/data/daa"
for f in tree-v100.daa tree-v110.daa; do
  DESC="DAA: $f gives its ISO's files"
  check sh -c "rm -rf '$T/d'; '$S' x '$DA/$f' '$T/d' >/dev/null 2>&1 && diff -r '$G/tree' '$T/d' >/dev/null"
done
DESC="DAA: a split image (.part01.daa, .part02.daa)"
check sh -c "rm -rf '$T/d'; '$S' x '$DA/split.part01.daa' '$T/d' >/dev/null 2>&1 && cd '$T/d' && sha256sum -c '$DA/noise.sha256' >/dev/null"
DESC="DAA: a split image holds split.iso"
check sh -c "CORE_SMOKE_FORMAT='*' '$S' ls '$DA/split.part01.daa' | grep -q '	split.iso$'"
# gBurner GBI: made by gBurner 5.6 (its Convert Image, under wine) from an ISO
# of the tree; tree-password.daa by PowerISO's piso.exe
for f in tree.gbi tree-best.gbi; do
  DESC="GBI: $f gives its ISO's files"
  check sh -c "rm -rf '$T/d'; '$S' x '$DA/$f' '$T/d' >/dev/null 2>&1 && diff -r '$G/tree' '$T/d' >/dev/null"
done
DESC="GBI: a split image (.part01.gbi ...)"
check sh -c "rm -rf '$T/d'; '$S' x '$DA/vol.part01.gbi' '$T/d' >/dev/null 2>&1 && cd '$T/d' && sha256sum -c '$DA/vol-noise.sha256' >/dev/null"
for f in tree-password.gbi:secret "tree-password.daa:Zz9!long password here"; do
  DESC="DAA/GBI: ${f%%:*} with its password"
  check sh -c "rm -rf '$T/d'; CORE_SMOKE_PASSWORD='${f#*:}' '$S' x '$DA/${f%%:*}' '$T/d' >/dev/null 2>&1 && diff -r '$G/tree' '$T/d' >/dev/null"
  DESC="DAA/GBI: ${f%%:*} with a wrong password fails"
  check sh -c "! CORE_SMOKE_PASSWORD=wrong '$S' ls '$DA/${f%%:*}' >/dev/null 2>&1"
done

# MagicISO UIF (src/formats/disc/DiscUif.cpp): written by make_gamearchives.py
# (uif2iso gives the same ISO from each); checked by hand against images made
# by MagicISO 5.5, plain and with a password
for f in magiciso-v1.uif magiciso-v1-password.uif magiciso-v3-lzma-key.uif; do
  DESC="UIF: $f gives its ISO's files"
  check sh -c "rm -rf '$T/d'; CORE_SMOKE_PASSWORD=abcdef '$S' x '$G/$f' '$T/d' >/dev/null 2>&1 && diff -r '$G/tree' '$T/d' >/dev/null"
done
DESC="UIF: the image itself, by Open Inside *"
check sh -c "CORE_SMOKE_FORMAT='*' '$S' ls '$G/magiciso-v1.uif' | grep -q 'magiciso-v1.iso'"
DESC="UIF: a wrong password fails"
check sh -c "! CORE_SMOKE_PASSWORD=wrong '$S' ls '$G/magiciso-v1-password.uif' >/dev/null 2>&1"
# Mixed-mode images, made by MagicISO 5.5's "Compress CD/DVD Image" from the
# CD fixtures (.cue with audio tracks, .nrg, .mds; one with a password): the
# image file and its sheet come back as they were
for f in cue:abc nrg:abc mds:abc password:abcdef; do
  DESC="UIF: the mixed-mode image magiciso-mixed-${f%%:*}.uif gives its image file and sheet"
  check sh -c "rm -rf '$T/u' && mkdir -p '$T/u' && CORE_SMOKE_FORMAT='*' CORE_SMOKE_PASSWORD='${f#*:}' '$S' x '$G/magiciso-mixed-${f%%:*}.uif' '$T/u' >/dev/null 2>&1 && cd '$T/u' && for x in *; do grep -q \"  \$x\$\" '$G/magiciso-mixed.sha256' || exit 1; done && sha256sum -c --ignore-missing --quiet '$G/magiciso-mixed.sha256'"
done
DESC="UIF: a mixed-mode image opens at its tracks"
check sh -c "'$S' ls '$G/magiciso-mixed-cue.uif' | grep -q 'Track02.wav'"

# ISO 9660 updates (src/formats/iso/IsoUpdate.cpp): add, delete and rename in
# images xorriso made (tests/make_isos.sh); upstream 7zz and, if installed,
# libarchive's bsdtar read the results
I="$SRC/tests/data/iso"
mkdir -p "$T/isoadd"
echo "new file" > "$T/isoadd/A new file with a long name.txt"
echo dos > "$T/isoadd/dos.txt"
LONG=$(printf 'L%.0s' $(seq 1 150))" long Rock Ridge name ü.txt"
echo long > "$T/isoadd/$LONG"
iso_update() {  # iso_update <image> <copy> <docs> <sub> <readme>: the changes
  cp "$I/$1" "$T/$2"
  "$S" add "$T/$2" "" "$T/isoadd/A new file with a long name.txt" >/dev/null 2>&1 &&
  "$S" add "$T/$2" "$4" "$T/isoadd/dos.txt" >/dev/null 2>&1 &&
  "$S" del "$T/$2" "$3" >/dev/null 2>&1 &&
  "$S" ren "$T/$2" "$5" "Read Me.txt" >/dev/null 2>&1
}
DESC="ISO: a bad hour in an old volume timestamp doesn't hide the files"
cp "$I/plain.iso" "$T/old.iso"
# The primary volume descriptor's creation time starts at byte 813 (YYYYMMDDHH...).
printf '%s' '-1' | dd of="$T/old.iso" bs=1 seek=$((16 * 2048 + 813 + 8)) conv=notrunc status=none
check sh -c "'$S' cat '$T/old.iso' README.TXT | grep -qx hello"
DESC="ISO: add, delete and rename in a plain ISO 9660 image (8.3 names)"
check iso_update plain.iso u-plain.iso DOCS/NUMBERS.TXT DOCS/SUB README.TXT
DESC="ISO: the plain image's new names are 8.3, contents read back by 7zz"
check sh -c "'$S' ls '$T/u-plain.iso' | cut -f3 | tr '\n' ' ' | grep -qx 'BOOT DOCS A_NEW_FI.TXT READ_ME.TXT ' && '$SEVENZZ' e -so '$T/u-plain.iso' DOCS/SUB/DOS.TXT 2>/dev/null | grep -qx dos && '$SEVENZZ' t '$T/u-plain.iso' >/dev/null"
for f in rr boot; do
  DESC="ISO: add, delete and rename in $f.iso (Rock Ridge and Joliet)"
  check iso_update $f.iso u-$f.iso docs/numbers.txt docs/sub readme.txt
  DESC="ISO: $f.iso's changes read back by us and by 7zz (Rock Ridge), the rest kept"
  check sh -c "'$S' cat '$T/u-$f.iso' 'A new file with a long name.txt' | grep -qx 'new file' && '$S' cat '$T/u-$f.iso' 'Read Me.txt' | grep -qx hello && ! '$S' ls '$T/u-$f.iso' docs | grep -q numbers && '$SEVENZZ' e -so '$T/u-$f.iso' docs/sub/dos.txt 2>/dev/null | grep -qx dos && '$SEVENZZ' e -so '$T/u-$f.iso' docs/sub/deep.txt 2>/dev/null | grep -qx deep && '$SEVENZZ' t '$T/u-$f.iso' >/dev/null"
  DESC="ISO: $f.iso keeps its Rock Ridge symlink and modes"
  check sh -c "'$S' ls '$T/u-$f.iso' docs | grep -q 'link'"
  if command -v bsdtar >/dev/null 2>&1; then
    DESC="ISO: libarchive reads $f.iso's update without errors (Rock Ridge, then Joliet)"
    check sh -c "bsdtar tf '$T/u-$f.iso' 2>&1 | LC_ALL=C sort | tr '\n' ' ' | grep -qx '. A new file with a long name.txt Read Me.txt boot boot/boot.img docs docs/link docs/sub docs/sub/deep.txt docs/sub/dos.txt ' || bsdtar tf '$T/u-$f.iso' 2>&1 | grep -v boot.cat | LC_ALL=C sort | tr '\n' ' ' | grep -qx '. A new file with a long name.txt Read Me.txt boot boot/boot.img docs docs/link docs/sub docs/sub/deep.txt docs/sub/dos.txt '"
    check sh -c "bsdtar --options 'iso9660:!rockridge' -tf '$T/u-$f.iso' 2>&1 | grep -qx 'A new file with a long name.txt'"
  fi
done
DESC="ISO: a bootable image keeps its boot record, catalog and boot image byte for byte"
check python3 -I -c 'import sys
a, b = (open(f, "rb").read() for f in sys.argv[1:3])
cat = int.from_bytes(a[17 * 2048 + 0x47:17 * 2048 + 0x4B], "little")
img = int.from_bytes(a[cat * 2048 + 32 + 8:cat * 2048 + 32 + 12], "little")
same = lambda s, n=1: a[s * 2048:(s + n) * 2048] == b[s * 2048:(s + n) * 2048]
sys.exit(0 if same(17) and same(cat) and same(img, 1) else 1)' "$I/boot.iso" "$T/u-boot.iso"
DESC="ISO: the hybrid image's partition (its own trees) shows the changes, its MBR entry grew"
check sh -c "dd if='$T/u-boot.iso' of='$T/u-boot-part.iso' bs=2048 skip=16 status=none && '$S' cat '$T/u-boot-part.iso' docs/sub/dos.txt | grep -qx dos && python3 -I -c 'import sys
d = open(sys.argv[1], \"rb\").read()
e = d[446:462]
sys.exit(0 if int.from_bytes(e[8:12], \"little\") + int.from_bytes(e[12:16], \"little\") == len(d) // 512 else 1)' '$T/u-boot.iso'"
DESC="ISO: a long Rock Ridge name (continuation area) survives two updates"
check sh -c "cp '$I/rr.iso' '$T/long.iso' && '$S' add '$T/long.iso' '' '$T/isoadd/$LONG' >/dev/null 2>&1 && '$S' add '$T/long.iso' '' '$T/isoadd/dos.txt' >/dev/null 2>&1 && '$S' cat '$T/long.iso' '$LONG' | grep -qx long"
DESC="ISO: an image with UDF isn't changed (read only)"
check sh -c "cp '$I/udf.iso' '$T/u-udf.iso' && ! '$S' add '$T/u-udf.iso' '' '$T/isoadd/dos.txt' >/dev/null 2>&1 && cmp -s '$I/udf.iso' '$T/u-udf.iso'"

# FAT updates (src/formats/fat/FatUpdate.cpp): FAT12, FAT16 and FAT32 images
# that mkfs.fat and mtools make here; fsck.fat and mtools check the results
if command -v mkfs.fat >/dev/null 2>&1 && command -v mcopy >/dev/null 2>&1 && command -v fsck.fat >/dev/null 2>&1; then
  export MTOOLS_SKIP_CHECK=1
  F="$T/fat"
  mkdir -p "$F/src/docs/sub" "$F/add" "$F/many"
  echo hello > "$F/src/README.TXT"
  seq 1 3000 > "$F/src/docs/Long numbers file.txt"
  echo deep > "$F/src/docs/sub/deep.txt"
  head -c 70000 /dev/urandom > "$F/src/docs/random.bin"
  echo "new file" > "$F/add/A new file with a long name.txt"
  echo dos > "$F/add/DOS.TXT"
  echo lower > "$F/add/lower.txt"
  for i in $(seq 1 300); do echo "f$i" > "$F/many/Same prefix name number $i.txt"; done
  fat_update() {  # fat_update <bits> <KiB>: make, change, check
    rm -f "$F/f$1.img" "$F/u$1.img"
    mkfs.fat -C -n "DISK$1" -F "$1" "$F/f$1.img" "$2" >/dev/null &&
    mcopy -s -i "$F/f$1.img" "$F/src/README.TXT" "$F/src/docs" ::/ &&
    cp "$F/f$1.img" "$F/u$1.img" &&
    "$S" add "$F/u$1.img" "" "$F/add/A new file with a long name.txt" "$F/add/DOS.TXT" >/dev/null 2>&1 &&
    "$S" add "$F/u$1.img" docs/sub "$F/add/lower.txt" >/dev/null 2>&1 &&
    "$S" del "$F/u$1.img" docs/random.bin >/dev/null 2>&1 &&
    "$S" ren "$F/u$1.img" README.TXT "Read Me.txt" >/dev/null 2>&1 &&
    fsck.fat -n "$F/u$1.img" >/dev/null 2>&1 &&
    [ "$(mdir -/ -b -i "$F/u$1.img" :: | LC_ALL=C sort | tr '\n' '|')" = "::/A new file with a long name.txt|::/DOS.TXT|::/Read Me.txt|::/docs/|::/docs/Long numbers file.txt|::/docs/sub/|::/docs/sub/deep.txt|::/docs/sub/lower.txt|" ] &&
    rm -rf "$F/x" && mkdir "$F/x" && mcopy -s -n -i "$F/u$1.img" ::/ "$F/x/" 2>/dev/null &&
    cmp -s "$F/x/Read Me.txt" "$F/src/README.TXT" && cmp -s "$F/x/docs/sub/lower.txt" "$F/add/lower.txt" &&
    cmp -s "$F/x/docs/Long numbers file.txt" "$F/src/docs/Long numbers file.txt" &&
    mlabel -s -i "$F/u$1.img" :: | grep -q "DISK$1" &&
    mdir -i "$F/u$1.img" :: | grep -q '^DOS      TXT ' &&
    mdir -i "$F/u$1.img" :: | grep -q '^ANEWFI~1 TXT '
  }
  for b in 12:1440 16:16384 32:40960; do
    DESC="FAT: add, delete and rename in a FAT${b%%:*} image, fsck.fat and mtools agree"
    check fat_update "${b%%:*}" "${b#*:}"
  done
  DESC="FAT: a folder of 300 clashing names grows its directory, short names unique"
  check sh -c "cp '$F/f16.img' '$F/g16.img' && '$S' add '$F/g16.img' docs '$F/many' >/dev/null 2>&1 && fsck.fat -n '$F/g16.img' >/dev/null 2>&1 && [ \$(mdir -/ -b -i '$F/g16.img' ::/docs/many | wc -l) = 300 ] && [ \$(mdir -i '$F/g16.img' ::/docs/many | grep -c '~') = 300 ]"
  DESC="FAT: renaming and deleting folders"
  check sh -c "cp '$F/f16.img' '$F/h16.img' && '$S' ren '$F/h16.img' docs Documents >/dev/null 2>&1 && '$S' del '$F/h16.img' Documents/sub >/dev/null 2>&1 && fsck.fat -n '$F/h16.img' >/dev/null 2>&1 && mdir -/ -b -i '$F/h16.img' :: | LC_ALL=C sort | tr '\n' '|' | grep -qx '::/Documents/|::/Documents/Long numbers file.txt|::/Documents/random.bin|::/README.TXT|'"
  DESC="FAT: a full FAT12 root directory refuses more, the image unchanged"
  check sh -c "mkdir -p '$F/root' && for i in \$(seq 1 230); do echo x > '$F/root/R'\$i.TXT; done && cp '$F/f12.img' '$F/r12.img' && ! '$S' add '$F/r12.img' '' '$F'/root/* >/dev/null 2>&1 && cmp -s '$F/f12.img' '$F/r12.img'"
  DESC="FAT: a full disk refuses a file, the image unchanged"
  check sh -c "head -c 1500000 /dev/urandom > '$F/huge.bin' && cp '$F/f12.img' '$F/d12.img' && ! '$S' add '$F/d12.img' '' '$F/huge.bin' >/dev/null 2>&1 && cmp -s '$F/f12.img' '$F/d12.img'"
else
  echo "SKIP: FAT updates (mkfs.fat, mtools, fsck.fat)"
fi

# .zst updates (src/formats/ZstdHandler.cpp, libzstd): the panel replaces
# the one file, as in .gz and .xz; upstream 7zz and, if installed, zstd
# read the result
Z="$T/zst"
mkdir -p "$Z/new"
cp "$SRC/tests/data/zst/hello.txt.zst" "$Z/"
seq 1 50000 > "$Z/new/hello.txt"
DESC="zst: reads a file zstd made"
check sh -c "'$S' x '$Z/hello.txt.zst' '$Z/out' >/dev/null && grep -qx 'hello from zstd' '$Z/out/hello.txt'"
DESC="zst: copying a file in replaces the content, read back by 7zz"
check sh -c "'$S' add '$Z/hello.txt.zst' '' '$Z/new/hello.txt' >/dev/null 2>&1 && '$SEVENZZ' e -so '$Z/hello.txt.zst' 2>/dev/null | cmp -s - '$Z/new/hello.txt'"
# (only if zstd works: a zstd older than the libzstd beside it refuses to)
if command -v zstd >/dev/null 2>&1 && zstd -dc "$SRC/tests/data/zst/hello.txt.zst" >/dev/null 2>&1; then
  DESC="zst: zstd reads it, with the size and checksum in the frame"
  check sh -c "zstd -dc '$Z/hello.txt.zst' | cmp -s - '$Z/new/hello.txt' && zstd -lv '$Z/hello.txt.zst' 2>&1 | grep -q 'Decompressed Size:.*(288894 B)' && zstd -lv '$Z/hello.txt.zst' 2>&1 | grep -q 'Check: XXH64'"
else
  echo "SKIP: zst read back by zstd (zstd not installed, or not working)"
fi
DESC="zst: a second file or deleting the only one is refused, the archive unchanged"
cp "$Z/hello.txt.zst" "$Z/before.zst"
printf 'other\n' > "$Z/new/other.txt"
check sh -c "! '$S' add '$Z/hello.txt.zst' '' '$Z/new/other.txt' >/dev/null 2>&1 && ! '$S' del '$Z/hello.txt.zst' hello.txt >/dev/null 2>&1 && cmp -s '$Z/before.zst' '$Z/hello.txt.zst'"

# ACE (src/formats/AceHandler.cpp): made by ACE32 2.6, see tests/data/ace/README.md
AC="$SRC/tests/data/ace"
for f in ace10.ace solid.ace; do
  DESC="ACE: $f extracts"
  check sh -c "rm -rf '$T/a'; '$S' x '$AC/$f' '$T/a' >/dev/null 2>&1 && diff -r '$G/tree' '$T/a/tree' >/dev/null"
done
DESC="ACE: delta, x86, picture and sound modes"
check sh -c "rm -rf '$T/a'; '$S' x '$AC/media.ace' '$T/a' >/dev/null 2>&1 && '$S' x '$AC/sound.ace' '$T/a' >/dev/null 2>&1 && cd '$T/a' && sha256sum -c '$AC/media.sha256' >/dev/null"
for f in pass.ace pass-solid.ace; do
  DESC="ACE: $f with its password"
  check sh -c "rm -rf '$T/a'; CORE_SMOKE_PASSWORD=secret '$S' x '$AC/$f' '$T/a' >/dev/null 2>&1 && cmp -s '$G/tree/readme.txt' '$T/a/tree/readme.txt'"
  DESC="ACE: $f with a wrong password fails"
  check sh -c "! CORE_SMOKE_PASSWORD=wrong '$S' t '$AC/$f' >/dev/null 2>&1"
done

# StuffIt (src/formats/stuffit): see tests/data/stuffit/README.md
SI="$SRC/tests/data/stuffit"
# sit_files <dir>: the files are the samples' sources; for ._name, its fork
sit_files() {
  while read -r sum name; do
    case "$name" in
      ._*) got=$(tail -c +83 "$1/$name" | sha256sum) ;;
      *) got=$(sha256sum < "$1/$name") ;;
    esac
    [ "${got%% *}" = "$sum" ] || return 1
  done < "$SI/sources.sha256"
}
for f in classic.sit sit5.sit sitx.sitx; do
  DESC="StuffIt: $f extracts, resource forks as ._name"
  check sh -c "rm -rf '$T/s'; '$S' x '$SI/$f' '$T/s' >/dev/null 2>&1"
  check sit_files "$T/s"
done
for f in classic-password.sit.bin sit5-password.sit; do
  DESC="StuffIt: $f with its password"
  check sh -c "rm -rf '$T/s'; CORE_SMOKE_PASSWORD=password '$S' x '$SI/$f' '$T/s' >/dev/null 2>&1"
  check sit_files "$T/s"
  DESC="StuffIt: $f with a wrong password fails"
  check sh -c "! CORE_SMOKE_PASSWORD=wrong '$S' t '$SI/$f' >/dev/null 2>&1"
done
DESC="StuffIt: win2009.sitx: Iron and RC4 copy extract, the JPEG one is unsupported"
check sh -c "'$S' t '$SI/win2009.sitx' 2>&1 | grep -q 'files: 3, errors: 1' && '$S' cat '$SI/win2009.sitx' sources/testfile.png | sha256sum | grep -q '^$(grep testfile.png "$SI/sources.sha256" | cut -d' ' -f1) '"
seq 1 800 > "$T/seq"
DESC="StuffIt: RLE, LZW, Huffman, LZMW, installer and StuffIt X Deflate"
check sh -c "rm -rf '$T/s'; '$S' x '$SI/methods.sit' '$T/s' >/dev/null 2>&1 && '$S' x '$SI/deflate.sitx' '$T/s' >/dev/null 2>&1 && for f in rle lzw huffman lzmw installer deflate; do cmp -s '$T/seq' \"$T/s/\$f\" || exit 1; done"

# UPX (src/formats/UpxWrap.cpp): only with upx installed
if command -v upx >/dev/null 2>&1; then
  cp "$S" "$T/packed"
  upx -q -q -q "$T/packed" >/dev/null 2>&1
  upx -d -q -q -q -o "$T/unpacked" "$T/packed" >/dev/null 2>&1
  DESC="UPX: a packed executable shows the unpacked one, as upx -d makes it"
  check sh -c "'$S' cat '$T/packed' packed | cmp -s - '$T/unpacked'"
else
  echo "SKIP: UPX (upx not installed)"
fi

exit $fail
