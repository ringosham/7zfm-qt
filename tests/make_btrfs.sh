#!/bin/sh
# Makes the volumes in tests/data/btrfs with Linux's own Btrfs, in a small VM
# (guestfish, from libguestfs), so without root:
#   tests/make_btrfs.sh <output dir>
# Each comes with a list of its files' SHA-256, as Linux reads them. The
# tests use the volumes kept there; this is to make them again.
set -eu
OUT=$1
mkdir -p "$OUT"
cd "$OUT"

cat > vm.sh <<'S'
D=/sysroot; M=/tmp/m; mkdir -p $M
rnd() { head -c $2 /dev/zero | openssl enc -aes-128-ctr -pass pass:$1 -nosalt -pbkdf2 2>/dev/null; }
fill() {
  cd $M
  mkdir dir many links; : > empty; echo hello > hello.txt; seq 1 300 > inline.txt; rnd 1 4096 > block
  for c in zstd lzo zlib; do : > $c.txt; btrfs property set $c.txt compression $c; seq 1 60000 > $c.txt
    : > $c-small.txt; btrfs property set $c-small.txt compression $c; seq 1 300 > $c-small.txt; done
  seq 1 30000 > text.txt; rnd 2 70000 > random
  truncate -s 3M sparse; echo middle | dd of=sparse bs=1 seek=1000000 conv=notrunc status=none
  fallocate -l 100000 prealloc; echo start | dd of=prealloc conv=notrunc status=none
  : > nocow; chattr +C nocow 2>/dev/null; seq 1 5000 > nocow; sync
  cp --reflink=always zstd.txt reflink; echo changed | dd of=reflink bs=1 seek=200000 conv=notrunc status=none; sync
  rnd 3 10000 | dd of=lzo.txt bs=1000 seek=150 conv=notrunc status=none; fallocate -p -o 40000 -l 90000 zlib.txt
  i=0; while [ $i -lt 150 ]; do echo $i > many/file-$i; i=$((i+1)); done
  echo linked > links/a; ln links/a links/b; ln links/a dir/c; ln -s hello.txt link; ln -s sub/deep dir/dead
  chmod 755 hello.txt; touch -d '2026-03-04 05:06:07.89 UTC' text.txt
  btrfs -q subvolume create sub; mkdir sub/in; echo sub > sub/in/a.txt; ln sub/in/a.txt sub/in/b.txt; echo old > sub/changed.txt
  btrfs -q subvolume create sub/in/nested; echo nested > sub/in/nested/n.txt
  mkdir snaps; btrfs -q subvolume snapshot -r sub snaps/first; sync
  echo new > sub/changed.txt; echo more > sub/later.txt; btrfs -q subvolume snapshot -r sub snaps/second; sync
  echo newest > sub/changed.txt
  btrfs -q subvolume create gone; echo gone > gone/x; sync; btrfs -q subvolume delete gone; sync
}
one() { # name "devices" "mkfs options"
  mkfs.btrfs -q -f $3 $2; btrfs -q device scan; mount -t btrfs ${2%% *} $M
  (fill); sync
  (cd $M; find . -type f | LC_ALL=C sort | xargs sha256sum) > $D/$1.sha256
  [ $1 != inuse ] || { echo late > $M/late.txt; sync -d $M/late.txt; dd if=${2%% *} of=$D/inuse.img bs=1M conv=sparse status=none; }
  umount $M; }
set -e
one dup /dev/sdb "-L Test -d dup -m dup"
one nodes4k /dev/sdc "-M -n 4096 --csum blake2"
one nodes64k /dev/sdd "-n 65536 --csum sha256 -m single"
one raid0 "/dev/sde /dev/sdf" "-d raid0 -m raid1 --csum xxhash"
one inuse /dev/sdg "-M -n 4096"
S
DISKS="dup nodes4k nodes64k raid0 raid0-2 inuse0"
truncate -s 900M res.img
for d in $DISKS; do rm -f $d.img; truncate -s 300M $d.img; done
{
  echo "add res.img format:raw"
  for d in $DISKS; do echo "add $d.img format:raw"; done
  echo run; echo "mkfs ext4 /dev/sda"; echo "mount /dev/sda /"; echo "upload vm.sh /vm.sh"
  echo 'debug sh "bash /sysroot/vm.sh > /sysroot/log.txt 2>&1; tail -c 2000 /sysroot/log.txt"'
  for f in dup nodes4k nodes64k raid0 inuse; do echo "download /$f.sha256 $f.sha256"; done
  echo "download /inuse.img inuse.img"
} > vm.txt
LIBGUESTFS_BACKEND=direct timeout 120 guestfish -f vm.txt
for d in dup nodes4k nodes64k raid0 inuse; do
  xz -9e -T0 -k -c $d.img > $d.btrfs.xz
done
