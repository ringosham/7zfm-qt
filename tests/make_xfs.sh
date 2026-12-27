#!/bin/sh
# Makes the volumes in tests/data/xfs with Linux's own XFS, in a small VM
# (guestfish, from libguestfs), so without root:
#   tests/make_xfs.sh <new folder>
# with a list of their files' SHA-256, as Linux reads them. The tests use the
# volumes kept there; this is to make them again.
set -eu
mkdir "$1"
cd "$1"

cat > vm.sh <<'S'
D=/sysroot; M=/tmp/m; mkdir -p $M; modprobe xfs
rnd() { head -c $2 /dev/zero | openssl enc -aes-128-ctr -pass pass:$1 -nosalt -pbkdf2 2>/dev/null; }
fill() {
  cd $M
  mkdir -p dir/deep many links few long moved; : > empty; echo hello > hello.txt; seq 1 30000 > text.txt; rnd 1 70000 > random
  truncate -s 3M sparse; echo middle | dd of=sparse bs=1 seek=1000000 conv=notrunc status=none
  fallocate -l 100000 prealloc; echo start | dd of=prealloc conv=notrunc status=none
  a=; i=0; while [ $i -lt 700 ]; do a="$a -c 'pwrite -q -S $((i%250+1)) $((i*8192)) 600'"; i=$((i+1)); done; eval xfs_io -f $a fragments
  cp --reflink=auto text.txt reflink; echo changed | dd of=reflink bs=1 seek=70000 conv=notrunc status=none
  i=0; while [ $i -lt 150 ]; do echo $((i%10)) > many/file-$i; i=$((i+1)); done
  # a folder with gaps: every third file leaves it
  L=$(printf '%0200d' 7); (cd long; seq -f "$L-%g" 1 900 | xargs touch; seq -f "$L-%g" 2 3 900 | xargs mv -t ../moved)
  echo 1 > few/one; echo 2 > few/two; mkdir few/dir
  echo linked > links/a; ln links/a links/b; ln links/a dir/c; ln -s hello.txt link; ln -s $(printf '%0800d' 5) dir/longlink
  chmod 755 hello.txt; touch -d '2026-03-04 05:06:07.89 UTC' text.txt
}
sums() { (cd $M; find . -type f | LC_ALL=C sort | xargs sha256sum) > $D/$1.sha256; }
one() { mkfs.xfs -q -f $3 $2; mount -t xfs $2 $M; (fill); sync; sums $1; umount $M; }
set -e
one v5 /dev/sdb "-L Test"
one v5small /dev/sdc "-b size=1024 -n size=4096"
one v4 /dev/sdd "-m crc=0,finobt=0 -b size=512 -n ftype=0"
# in use: new.txt is only in the log
mkfs.xfs -q -f /dev/sde; mount /dev/sde $M; echo old > $M/old.txt; umount $M
mount /dev/sde $M; echo new > $M/new.txt; sync -d $M/new.txt; dd if=/dev/sde of=$D/inuse.img bs=1M conv=sparse status=none; umount $M
mkfs.xfs -q -f -r rtdev=/dev/sdg /dev/sdf; mount -o rtdev=/dev/sdg /dev/sdf $M; echo plain > $M/plain.txt; mkdir $M/rt; xfs_io -c 'chattr +t' $M/rt; echo data > $M/rt/file; umount $M
S
DISKS="v5 v5small v4 log rt rtdev"
truncate -s 1500M res.img
for d in $DISKS; do truncate -s 320M $d.img; done
{
  echo "add res.img format:raw"
  for d in $DISKS; do echo "add $d.img format:raw"; done
  echo run; echo "mkfs ext4 /dev/sda"; echo "mount /dev/sda /"; echo "upload vm.sh /vm.sh"
  echo 'debug sh "bash /sysroot/vm.sh > /sysroot/log.txt 2>&1; tail -c 2000 /sysroot/log.txt"'
  for f in v5 v5small v4; do echo "download /$f.sha256 $f.sha256"; done
  echo "download /inuse.img inuse.img"
} > vm.txt
LIBGUESTFS_BACKEND=direct timeout 200 guestfish -f vm.txt
for d in v5 v5small v4 rt inuse; do
  xz -9e -T0 -k -c $d.img > $d.xfs.xz
done
