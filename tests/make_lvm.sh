#!/bin/sh
# Makes the volumes in tests/data/lvm with Linux's own LVM, in a small VM
# (guestfish, from libguestfs, which needs lvm2 installed), so without root:
#   tests/make_lvm.sh <new folder>
# with a list of the logical volumes' SHA-256, as Linux reads them. The tests
# use the volumes kept there; this is to make them again.
set -eu
mkdir "$1"
cd "$1"

cat > vm.sh <<'S'
D=/sysroot; M=/tmp/m; mkdir -p $M
for m in dm-snapshot dm-thin-pool dm-raid raid1 dm-cache dm-cache-smq; do modprobe $m; done
C='global/thin_check_executable="" global/cache_check_executable="" activation/monitoring=0 allocation/raid_stripe_all_devices=0'
# every 4 KB says where it belongs
fill() { local i n=$(($(blockdev --getsize64 /dev/$1) / 4096)); for ((i = 1; i <= n; i++)); do printf '%-4095s\n' $1:$i; done > /dev/$1; }
sum() { for v; do echo "$(sha256sum < /dev/$v | cut -d' ' -f1)  ${v#*/}.img" >> $D/${v%/*}.sha256; done; }
set -e
# one disk. The odd extent size isn't a power of 2; the small metadata area
# is written until the text goes around its end
pvcreate --metadatasize 60k --dataalignment 64k /dev/sdb
vgcreate -s 384k test-vg /dev/sdb
lvcreate -y -L 6m -n root test-vg; lvcreate -y -L 3m -n data_1 test-vg; lvextend -L +3m test-vg/root; lvcreate -y -L 3m -n b.c+d test-vg; lvextend -L +3m test-vg/root
mkfs.ext4 -q /dev/test-vg/root; mount /dev/test-vg/root $M; echo hello > $M/hello.txt; seq 1 200000 > $M/numbers.txt; umount $M
fill test-vg/data_1; fill test-vg/b.c+d
lvcreate -y --alloc anywhere -i 2 -I 64k -L 6m -n striped test-vg; fill test-vg/striped
lvcreate -y -s -L 1536k -n snap test-vg/data_1; echo changed > /dev/test-vg/data_1
lvcreate -y --config "$C" --type thin-pool -L 6m --poolmetadatasize 3m --poolmetadataspare n -n pool test-vg || true
lvcreate -y --config "$C" -V 20m --thinpool pool -n thin test-vg || true
lvcreate -y --config "$C" --alloc anywhere --type raid1 -m 1 --nosync -L 3m -n mirror test-vg || true
lvcreate -y -an -Zn -L 768k -n off test-vg
i=0; while :; do
  lvchange -q --addtag "tag_$i" test-vg/striped > /dev/null; i=$((i+1))
  set -- $(dd if=/dev/sdb iflag=direct bs=4096 skip=1 count=1 status=none | od -An -tu8 -j 32 -N 24)
  [ $(($2 + $3)) -le $1 ] || break
done
echo "$i changes; the text is at $2, size $3, in $1"
sum test-vg/root test-vg/data_1 test-vg/b.c+d test-vg/striped
# two disks; the second has no list of volumes
pvcreate --metadatasize 60k --dataalignment 64k /dev/sdc /dev/sdd; vgcreate -s 256k pair /dev/sdc /dev/sdd
pvchange --metadataignore y /dev/sdd
lvcreate -y -L 2m -n first pair /dev/sdc; lvcreate -y -L 2m -n second pair /dev/sdd; lvcreate -y -L 2m -n both pair /dev/sdc; lvextend -L +2m pair/both /dev/sdd; lvcreate -y -i 2 -I 64k -L 2m -n striped pair
for v in first second both striped; do fill pair/$v; done; sum pair/first
# in no group
pvcreate --metadatasize 60k --dataalignment 64k /dev/sde
lvs -a -o name,attr,segtype,devices,seg_count; pvs -o +mda_count,mda_used_count,pe_start
sync; vgchange -an test-vg pair
S
DISKS="one pair1 pair2 alone"
truncate -s 200M res.img
truncate -s 64M one.img
truncate -s 16M pair1.img pair2.img alone.img
{
  echo "add res.img format:raw"
  for d in $DISKS; do echo "add $d.img format:raw"; done
  echo run; echo "mkfs ext4 /dev/sda"; echo "mount /dev/sda /"; echo "upload vm.sh /vm.sh"
  echo 'debug sh "bash /sysroot/vm.sh > /sysroot/log.txt 2>&1; tail -c 6000 /sysroot/log.txt"'
  for f in test-vg pair; do echo "download /$f.sha256 $f.sha256"; done
} > vm.txt
LIBGUESTFS_BACKEND=direct timeout 200 guestfish -f vm.txt
for d in $DISKS; do
  xz -9e -T0 -k -c $d.img > $d.pv.xz
done
