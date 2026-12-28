# Test images

Images that no script here can write; `tests/run_smoke.sh` checks what they
hold. The CHDs were made by MAME's `chdman` 0.276 (Debian `mame-tools`).

- `cd.chd`: `chdman createcd` of `make_cdimage.py`'s `cd.cue`, with a 4 MiB
  FAT image holding `HDFILE.TXT` ("hello from a CHD hard disk") as the data
  track (codecs cdlz, cdzl, cdfl).
- `dvd.chd`, `dvd-zstd.chd`: `chdman createdvd` of an ISO holding
  `numbers.txt` (`seq 1 100000`) and `hello.txt` (lzma, zlib, huff, flac;
  and zstd).
- `hd.chd`: `chdman createhd` of the same FAT image.
- `exfat.img.xz`: an 8 MiB exFAT volume (`mkfs.exfat -c 4K -L TESTVOL`)
  filled through Linux's exfat driver with guestfish: `numbers.txt`
  (`seq 1 30000`), nested folders, 200 files in `many/`, an empty file and
  folder, names longer than 15 characters, in CJK and with an emoji,
  `frag1.bin` and `frag2.bin` appended to in turn (so in FAT chains), and
  `prealloc.bin` (fallocate 100000, then "start" written: zeros past its
  valid data length). `exfat.sha256` lists every file's checksum, made from
  the source files, not from this reader.
- `lzip/`: made by lzip 1.25 (Debian `lzip`). `seq.txt.lz` is `seq 1 30000`
  at `-9`; `multi.txt.lz` is two members (its first 100000 bytes, then the
  rest with a 64 KiB dictionary) concatenated; `empty.lz` an empty file;
  `hello.tar.lz` a tar of `lzip-hello.txt` ("hello from a tar.lz").
- `lz4/`: made by lz4 1.10 (Debian and Arch `lz4`) from `seq 1 30000`:
  `seq.txt.lz4` as it comes, `options.txt.lz4` with `-9 --content-size -B4
  -BD -BX`, `legacy.txt.lz4` with `-l`; `frames.txt.lz4` a frame of its first
  100000 bytes, a skippable frame and a legacy one of the rest;
  `empty.lz4`; `hello.tar.lz4` a tar of `lz4-hello.txt`. `tree-lz4.squashfs`
  and `tree-lz4hc.squashfs`: `mksquashfs game/tree -comp lz4`, and `-Xhc`.
- `asar/`: `asar pack app app.asar --unpack "*.node"` (`@electron/asar`
  4.3.4) of `game/tree`, a link `tree/data/link` to `sub/text.txt`, an
  executable `run.sh` and `native/addon.node`.
- `erofs/`: made by mkfs.erofs 1.9.4 (Arch `erofs-utils`), then xz, of the
  tree in `tree.tar.xz` (by `tar`, not from this reader): text, random data
  and zeros, a sparse file, tails under a block, a link and a hard link.
  `plain`; `chunks` `--chunksize=4096`; `lz4` `-zlz4hc -C16384
  -Eztailpacking`; `lz4-old` `-zlz4hc -Elegacy-compress`; `lzma` `-zlzma
  -C65536 -Efragments,dedupe`; `deflate` `-zdeflate -C8192`; `zstd` `-zzstd
  -C65536 -Eall-fragments`; `extents` `-E48bit -zzstd -C65536`; `extfrag`
  `-E48bit,fragments,dedupe -zlz4hc -C65536`; `metabox` `-m4096 -zlz4hc`;
  `metabox48` `-E48bit,fragments -m4096 -zzstd -C65536`; `zdir` `--zD=1
  -zlz4hc`. `lz4-ancient` is `lz4-old` with each cluster's padding moved
  after its data by a script, as before Linux 5.4 (mkfs no longer writes it).
- `btrfs/`: made by `tests/make_btrfs.sh` with Linux's own Btrfs (btrfs-progs
  7.3), then xz, and `tree.sha256`, their files' SHA-256 as Linux reads them:
  text compressed with each method, partly overwritten, punched or reflinked,
  random data, sparse, preallocated and `chattr +C` files, links, and
  subvolumes with snapshots. `dup`: two copies of everything; `nodes4k`: mixed
  4 KiB nodes, BLAKE2; `nodes64k`: 64 KiB nodes, SHA-256; `raid0`: one of two
  devices, XXH64; `inuse`: copied while mounted, `late.txt` only in its log.
- `encrypted/`: `fscrypt.img.xz`, a 4 MiB ext4 volume by Linux's own ext4
  (in a VM, by `guestfish` and `xfs_io set_encpolicy`): `plain/p.txt`, and in
  the encrypted `enc` two short files, two with names of 200 letters, a
  link, and one in a folder.
- `gamecube/`: made by `dolphin-tool` 2503 and Wiimms ISO Tools 3.01a
  (Debian `dolphin-emu`, `wit`) from the disc `make_gcdisc.py` writes:
  `gc.rvz` (LZMA2, 32 KiB blocks), `gc-bzip2.wia`, `gc.gcz`, `gc-purge.wia`
  and `gc.wbfs` (both xz-compressed here); `pad.rvz` (Zstandard, 128 KiB) of
  its `pad` form. `wii.rvz` and `wii.wia` (LZMA) are a disc `wit` composed of
  made-up files, fake signed, its partition moved to 0x50000 and some of its
  bytes changed; the test has the SHA-256 of the image they were made from.
- `ewf/`: a 3 MiB disk (`disk.raw`) with a FAT12 partition holding
  `hello.txt` and `seq 1 20000`, by libewf 20140816 (Debian `ewf-tools`):
  `disk.E01` (`ewfacquirestream -c best -d sha1`), `set.E01` to `.E04` (`-c
  none -S 1048576`), `smart.s01` (`ewfexport`, SMART format).
- `xfs/`: made by `tests/make_xfs.sh` with Linux's own XFS (xfsprogs 7.3),
  then xz, and `tree.sha256.xz`, their files' SHA-256 as Linux reads them:
  text, random data, sparse and preallocated files, one in 700 fragments,
  hard and symbolic links, and folders of each layout. `v5`: the defaults;
  `v5small`: 1 KiB blocks and 4 KiB folder blocks; `v4`: version 4, 512-byte
  blocks, no file types in folders; `rt`: `rt/file` is on a realtime device;
  `inuse`: copied while mounted, `new.txt` only in its log.
- `lvm/`: made by `tests/make_lvm.sh` with Linux's own LVM (lvm2 2.03.16,
  Ubuntu 24.04), then xz, and the logical volumes' SHA-256 as Linux reads
  them. `one`: group `test-vg` on one disk, with `root` (ext4, in three
  pieces), a striped volume, a snapshot, a thin pool and volume, and a RAID1;
  its metadata goes around the end of its area. `pair1` and `pair2`: group
  `pair` on two disks, the list of volumes only on the first. `alone`: a disk
  in no group.
- `zst/hello.txt.zst`: made by zstd 1.5.7 (`zstd -19`) from `hello.txt`
  ("hello from zstd"), the archive the .zst update tests start from.
