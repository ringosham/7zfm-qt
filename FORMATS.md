# Additional supported formats

Below are the list of additional formats supported that differs from the original 7-Zip. All of them are extract only unless otherwise specified.

## Archives

| Format | Name | Notes |
| ------ | ---- | ----------- |
| zstd | ZStandard compression | Write support for .zst and .tar.zst. Updating a .zst replaces its file, as with .gz and .xz |
| lzip | Lzip decompression | |
| lz4 | LZ4 decompression (.lz4, .tar.lz4) | Also the legacy format, as in Linux kernel images. Not files that need a dictionary |
| asar | Electron application archives (.asar) | Files kept beside it in the .asar.unpacked folder are included, SHA-256 checked |
| ACE | WinAce ACE 1.0 / 2.0 | Solid, self-extracting and encrypted (Blowfish) archives; .c00 volumes |
| StuffIt | StuffIt 1.5 to 8 (.sit) and StuffIt X (.sitx), also self-extracting (.sea, .exe) and in MacBinary (.bin) or AppleSingle | A file's resource fork comes out as `._name` beside it, in AppleDouble form as macOS writes it. Password protected .sit. Not encrypted .sitx, .sitx with recovery data, or files StuffIt X recompressed as JPEG |


## Filesystems

| Format | Name | Notes |
| ------ | ---- | ----------- |
| SquashFS | SquashFS with LZ4 compression | 7-Zip reads the other compression methods |
| EROFS | EROFS images (.erofs, .img), as in Android system partitions | LZ4, LZMA, Deflate and ZSTD compression. Not files kept on a second device |
| exFAT | exFAT filesystem | Expecting raw partition files or block device |
| Btrfs | Btrfs volumes, as a partition, block device or image | zlib, LZO and ZSTD compression. Subvolumes and snapshots show as folders; older snapshots are left empty if there are over 2 million files. Data is checked against its checksums. For volumes on several disks, only what is on this one can be read |
| XFS | XFS volumes, as a partition, block device or image | Versions 4 and 5. Not files on a separate realtime device |
| LVM | LVM2 physical volumes (Linux logical volumes), as a partition, block device or image | Upstream support seems to be half finished. The entire LVM needs to be a single file or partition for it to open. RAID, thin, cached and snapshot volumes are listed but not supported. On a running system, open them from /dev/mapper instead |
| ext2 / ext3 / ext4 | Extended file systems | Remains the same as upstream with some fixes, no support for fscrypt encrypted volumes/directories. Encrypted files are listed under encrypted names. Decryption is not supported |
| LUKS | Linux unified key setup encrypted volumes | Recognized only. Decryption is not supported |
| FAT | FAT12 / FAT16 / FAT32 (.img, .ima, floppy images) | Write support. Long names (VFAT) with Windows-style 8.3 names. FAT partitions within images are not supported. |

## Disk images

| Format | Name | Notes |
| ------ | ---- | ----------- |
| payload.bin | Android A/B update (payload.bin in an OTA zip) | Shows the partitions as images, SHA-256 checked. Full updates only: an incremental one needs the old partitions |
| CHD | MAME CHD (Compressed Hunks of Data) | |
| CSO | PlayStation Portable CSO (Compressed ISO) | |
| ISZ | UltraISO ISZ (Inflated ISO) | |
| MDS/MDF | Alcohol 120% MDS/MDF (Master Data Sector/Mini Disc Format) | |
| DAA | PowerISO DAA (Direct Access Archive) | Versions 0x100 and 0x110, split .partNN.daa volumes, password protected |
| GBI | gBurner image | Same format as DAA, also split and password protected |
| UIF | MagicISO UIF (Universal Image Format) | ISO images, and mixed-mode CD images (BIN/CUE, MDS, NRG) as the image file with its sheet. Also password protected |
| GameCube | GameCube discs (.iso, .gcm) | Not Wii discs, which are encrypted |
| CISO | GameCube / Wii compact ISO (.ciso) | Equivalent to CSO. A GameCube disc opens at its files, a Wii disc at the image |
| RVZ / WIA | Dolphin and Wiimms ISO Tools images (.rvz, .wia) | Same as above. Wii discs come out encrypted, as they were |
| GCZ | Dolphin GCZ (.gcz) | Same as above |
| WBFS | Wii Backup File System (.wbfs, .wbf1 ...) | Same as above. The image ends at the last block stored |
| CHD (GameCube / Wii) | GameCube / Wii discs in a CHD (chdman createdvd) | Equivalent to CHD. A GameCube disc opens at its files, a Wii disc at the image |
| E01 | EnCase / FTK Imager forensic images (.E01, .E02 ...) and SMART (.s01) | Opens at the disk's partitions. Chunk checksums, MD5 and SHA-1 checked. Not .Ex01 or .L01 |
| ISO | Standard ISO 9660 | Adding write support while preserving old bootable discs (Joliet/Rock Ridge). UDF remains readonly |


## Executables and setup files

| Format | Name | Notes |
| ------ | ---- | ----------- |
| Inno Setup | Inno Setup installers (setup.exe) | Versions 1.2.10 to 6.x, GOG's setup-N.bin slices, passwords (not Inno 6.4's encryption) |
| InstallShield | InstallShield cabinets (data1.hdr, dataN.cab) | Versions 5 to 2015 and later |
| InstallShield 3 | InstallShield 3 archives (.z, _SETUP.LIB, DATA.1 ...) | Also disk sets split over DATA.1, DATA.2 ... |
| InstallShield setup | Single-file InstallShield setup.exe, Developer 7 and later | The .msi, data1.cab and other files it carries, which open in turn. Also InstallShield 10.5's layout without a signature |
| UPX | UPX-packed executables (.exe, .dll, ELF) | Requires `upx` to be  installed. Extraction is called in separate process. |

## Game engine archives

| Format | Name | Notes |
| ------ | ---- | ----------- |
| Unity | Unity bundles (.unity3d, .bundle) and serialized files (.assets, level0) | Objects by type: textures as TGA/DDS, TextAssets as text, sounds as FSB banks, the rest raw |
| Unreal pak | Unreal Engine .pak | Versions 1 to 11. Hex key required for AES decryption. Oodle-compressed files (Kraken, Mermaid, Selkie, Leviathan, LZNA, Bitknit, LZB16) too. IoStore (.utoc/.ucas) isn't read |
| Godot pck | Godot engine packs (.pck), also inside a game's .exe | Hex key required for decryption |
| RPA | Ren'Py archives (.rpa, .rpi) | RPA-3.0, 2.0 and 1.0 |
| RGSS | RPG Maker XP / VX / VX Ace (.rgssad, .rgss2a, .rgss3a) | |
| RPGMV | RPG Maker MV / MZ encrypted files (.rpgmvp, .png_ ...) | Images decrypt by themselves; audio with a key found before, or asked |
| DxArchive | WOLF RPG Editor (.wolf) and other DxLib games (.dxa) | Versions 1 to 4 and 6; usually no password needed, else asked. Not WOLF RPG Editor 3's version 8 |
| XP3 | KiriKiri archives (.xp3), also inside a game's .exe | Files a game encrypts its own way come out as stored |
| VPK | Valve Source engine packs (.vpk) | Versions 1 and 2. Open the _dir.vpk; the numbered files must be beside it. Not Titanfall's or Apex Legends' |
| Quake pak | Quake, Quake II, Half-Life (.pak) and SiN | |
| WAD | Doom engine (IWAD, PWAD) and Quake / Half-Life textures (WAD2, WAD3) | Maps, sprites and flats show as folders. Contents come out as stored |
| BSA / BA2 | Bethesda archives, Morrowind to Starfield | BA2 textures get their DDS header back, as DirectXTex writes it |

These already open as the formats they are made of: id Tech 3 `.pk3`, LÖVE `.love` and zip-based `.phar` (zip); Unity `.unitypackage` and `.ipk` (gzip, then the tar inside).

