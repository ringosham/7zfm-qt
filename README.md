# 7zfm-qt

An unofficial Qt 6 native port of the Windows 7-Zip File Manager (7zFM) for Linux purely for personal use.

> [!CAUTION]
> Fully vibecoded software with minimal review. Do not use in production. While this is based on upstream 7-Zip, we cannot guarantee any security issues or maintenance will be addressed on the frontend side. Use at your own risk.

It uses upstream 7-Zip 26.07 unmodified, and as much of upstream's own GUI code as possible.

![Screenshot of 7zfm-qt](docs/screenshot.png)

| Table of contents                                               |
| --------------------------------------------------------------- |
| [Why?](#why)                                                    |
| [Build](#build)                                                 |
| [How it is put together](#how-it-is-put-together)               |
| [Differences from Windows 7zFM](#differences-from-windows-7zfm) |
| [Known issues and limitations](#known-issues-and-limitations)   |
| [License](#license)                                             |

## Why?

**Open files by signature**
- Opens as long as it recognizes the file signature, not by the file extension
- Everything 7-Zip already reads: archives, ISOs, optical disc images, virtual machine disks, partitions, even raw filesystem dumps

**Additional format support compared to standard 7-Zip**
- In general, we support the following categories of formats:
    - exFAT
    - Btrfs, XFS, LVM (read only)
    - lzip, LZ4
    - Uncommon optical disc images: CHD, CSO, ISZ, MDS/MDF
    - Raw block device files in /dev
    - Common Windows setup files
    - Common game engine archives (Unity, Unreal, Godot, Source, Quake, Doom, etc.)
    - Electron application archives
    - ACE archives
    - UPX packed executables
- For an exhaustive list of supported formats, see [FORMATS.md](FORMATS.md)

**Directly open nested disk images without extracting**
- Regular archive software invokes 7zz in command line for all file operations, so nested archives and images always require extracting gigabytes of content before opening.
- This port builds 7-Zip as a library just like the Windows version. You can now directly open them at zero waiting time.

**QoL changes to tar files**
- You can now open compressed tar files (.tar.gz, .tar.xz, etc.) directly. No more opening the .tar file after decompressing, saving some clicks and time.
- You can also *create and compress* tar files in one step. Normally you would have to create the tar file and compress in separate steps.
    - Archive format is shown as tbz2, tgz, txz, tzst.

**File manager integrations**
- The same context menu entries from Windows are ported to most major Linux file managers, so you can right click on an archive and extract it without opening the GUI.
- Supported file managers:
    - Dolphin
    - Nemo
    - PCManFM (Restart required)
    - Caja (Requires `caja-actions`)
    - Thunar (Requires `thunar-archive-plugin`)
- Nautilus is not supported as this package does not build the extension.
- The entries, and the app's name in the desktop's menu, are in the desktop's language, from 7-Zip's translations (Thunar's entries come from `thunar-archive-plugin` itself). They don't follow Options > Language, which only 7zfm-qt reads.

**Command line options**
- `7zfm-qt <command> [switches] ...` provides the exact same command line as `7zG` does. Instead of printing status in the console, it shows progress in windows.
    - For example: `7zfm-qt x archive.7z -o/tmp/out`
- Other command switches are inherited from older versions. They serve the same purpose as their counterparts in `7zG`: `7zfm-qt --extract | --extract-here | --extract-to | --test | --add | --add-7z | --add-zip | --add-email | --add-7z-email | --add-zip-email | --hash METHOD | --hash-file | --hash-test FILES...` (see `src/ui/ShellCommand.h`).

## Build

```sh
git submodule update --init
cmake -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure -j8
sudo cmake --install build
```

### For packaging

Arch: `packaging/arch/PKGBUILD`

Debian 13 and Ubuntu 25.04 or later (Qt 6.5 is the minimum): `packaging/debian/build.sh`.

Fedora (Qt 6.5 or later; tested on 44): `packaging/rpm/build.sh`.

Adding `--docker IMAGE` (e.g. `debian:trixie`, `ubuntu:26.04`, `fedora:44`) builds the package in a container for Debian, Ubuntu and Fedora.

`uasm` is recommended for x86_64 to build 7-Zip's LZMA decoder written in assembly. This decodes LZMA about twice as fast.
- You can skip this; the build will fall back to the C version.
- For Debian, Ubuntu and Fedora, `uasm` is not available in the package manager. Therefore you have to build it from source.
- arm64 does not require this as the code is compiled via GNU's `as`. The assembly version is always used.

Other build options:
- `-DSANITIZE=ON` for ASan and UBSan.
- `-DLZMA_DEC_ASM=OFF` for the C LZMA decoder everywhere.
- `-DBUILD_GUI=OFF` for the engine and tests only.

User settings live in `~/.config/7zfm-qt/7zfm-qt.conf`.

## How it is put together

**`external/7zip`** is upstream 7-Zip, pinned and never modified.

**`cmake/7zcore-sources.cmake`** lists the upstream sources that get linked. It is generated from the Linux 7zz build by `tools/gen-core-sources.sh`; rerun that after bumping the submodule. Formats, codecs (RAR included) and `UI/Common` link statically, as in `7zz`. Libraries with more of them, made for 7-Zip 23 or later, are loaded from `Codecs` and `Formats` in `<libdir>/7zfm-qt` and next to the program.

**`src/agent`** is a port of upstream `UI/Agent`. It adds POSIX attribute support and fixes two problems in upstream's code that only show up on Linux:
- **A use-after-free in `CProxyArc2::Load`.** It garbles file names, e.g. FAT short names. Windows' BSTR cache masks it, so it's harmless there in practice. Even if unpatched, it only reads freed memory and never writes to it.
- **A deadlock in `LoadGlobalCodecs`.** On POSIX, `CCriticalSection` is not recursive; on Windows it is, so upstream never hits it.

**`src/w32ui` (Q32)** ports parts of user32.dll to Qt. It covers dialog templates, the `WM_INITDIALOG` / `WM_COMMAND` / `WM_TIMER` / `WM_NOTIFY` messages, the CB/BM/EM/UDM/PBM control messages, property sheets and message boxes. `tools/gen-dialogs.py` compiles upstream's `.rc` layouts into tables for it.

We can then use upstream code unchanged for the original dialogs:
- `Windows/Window.cpp`, `Control/Dialog.cpp`, `ComboBox.cpp`, `PropertyPage.cpp`.
- `GUI/UpdateGUI.cpp`, `UpdateCallbackGUI*.cpp`.
- `FileManager/` `PasswordDialog`, `ComboDialog`, `CopyDialog`, `SplitDialog`, `SettingsPage`, `FoldersPage`, `EditPage`, `UpdateCallback100`.

`GUI/CompressDialog.cpp`, `BenchmarkDialog.cpp`, `FileManager/PanelSplitFile.cpp`, `PanelCrc.cpp` and `LangPage.cpp` are copied into `src/gui` with small POSIX fixes.

**`src/fm`** holds the FileManager logic with no widgets:
- Copies of `ExtractCallback`, `ExtractGUI`, `HashGUI`, `CProgressSync`, `OpenCallback` and `FileFolderPluginOpen`.
- The in-process `CompressCall2`.
- POSIX folders: `FsFolder`, and the Computer and Devices views.

**`src/core`** holds:
- `QSettings`-backed `NWindows::NRegistry::CKey`, so upstream's settings code (`ZipRegistry`, `RegistryUtils`, `ViewSettings`) runs as is.
- Resource strings extracted from upstream's `.rc` files by `tools/gen-lang.py`.
- Link seams.

**`src/formats`** holds additional format support (see `FORMATS.md`):
- At root level, helpers for compressed tars (`TarCompound.cpp`) and support for Btrfs, XFS, LVM, exFAT, EROFS, lzip, LZ4, asar, Android's payload.bin and ACE.
- `common/ItemArchive.cpp`, the shared part of the formats that are a list of files.
- `iso/`, upstream's ISO handler with update support (`IsoUpdate.cpp`). Files are added, deleted and renamed by appending new trees to the image, so boot records stay where they are. Upstream now selects the Rock Ridge tree on hybrid Rock Ridge/Joliet images. The port also follows Rock Ridge continuation areas.
- `fat/`, upstream's FAT handler with update support (`FatUpdate.cpp`). Kept files stay in their clusters, and the FAT and directories are written again.
- `game/`, decoders for archives from common game engines.
- `installer/`, handlers for Inno Setup, InstallShield and ISSetup;
- `disc/`, handlers for unusual optical disc images, such as CHD, CSO, ISZ, MDS/MDF, E01, and GameCube and Wii discs.
- `stuffit/`, StuffIt .sit and .sitx archives.
- `SquashfsHandler.cpp`, upstream's SquashFS handler with LZ4 added.
- `ExtHandler.cpp`, upstream's ext2/3/4 handler, which also opens volumes with encrypted folders. The encrypted files are unsupported.
- `LuksVolume.cpp`, which says that LUKS volumes are encrypted and unsupported.
- `ZstdHandler.cpp`, upstream's zstd handler with its update code built. Upstream doesn't ship the encoder, so `ZstdEncode.cpp` uses the system libzstd, for `.tar.zst` too.
- `WinPathZip.cpp`, which handles `\` in zip files. In 99.9% of cases, this should be treated as a subdirectory, but we leave the option to treat that as the file name if the zip is made in UNIX-like environments. Upstream already treats backslashes as directories.
- `UpxWrap.cpp`, which shows UPX-packed executables unpacked by the system's `upx`, when it is installed.

`src/core/LoadCodecs.cpp` overrides upstream's registry default size from 72 to 144. If we ever reach the limit, we'll double it again.

**`src/ui`** holds the Qt widgets. `Panel` ports `CPanel`, and the navigation and Open Inside code follows upstream line by line. `DragFolder` is a FUSE folder that file managers copy dragged files from. The archive is extracted straight into their reads, so there is no copy in a temporary folder, unless a solid archive's files are read in another order.

**`tests`** has three parts:
- `core_smoke`, which opens nested levels in place;
- an offscreen GUI suite (`run_gui.sh`), in parts that `ctest -j` runs side by side;
- upstream `7zz`, built from the same sources, as the reference.

`tests/data` contains test files to simulate compression and extraction. See [test images](tests/data/README.md).

## Differences from Windows 7zFM

- **Backslashes in zip paths** are treated as folder separators. If the zip wasn't made on Windows, a notification lets you treat them as part of the file name instead.
- **Names Windows can't store** (`: * ? " < > | \`, trailing dots and spaces, CON or NUL) are changed as Windows 7-Zip changes them when extracting to a FAT, exFAT or NTFS volume or an SMB share (`src/core/WinFsNames.cpp`). Linux's filesystem driver can also refuse if the destination cannot support such file names. Otherwise they are kept as-is. `Z7QT_WINDOWS_NAMES=1` or `0` forces it on or off.
- **Options.** File associations are left out. It relies on your system's file associations. "Show system menu", which has no effect on Linux, is greyed out.
- **Network** in the Computer folder lists the computers that Windows lists in its own (WS-Discovery: Windows PCs, many NAS, and Samba servers with `wsdd`), and what announces itself by DNS-SD (most NAS, Linux and macOS servers) if Avahi runs. Some distributions, such as Arch, leave Avahi off (`sudo systemctl enable --now avahi-daemon`). A firewall can block the answers. Any address works in the address bar: `smb://server/share`, `sftp://`, `ftp://`, `nfs://`, `webdav://`. `kio-fuse` is recommended, as it opens them; without it, GVfs does on other desktops than KDE. With neither, network folders don't open, and everything else works. GVfs can't ask for a password here, so open a server that needs one in your file manager first.
- **Comments** on ordinary files go in a `descript.ion` file in their folder, as in Windows 7-Zip. They don't follow a file that is renamed or moved.
- **Compress and email** attaches the archive through `xdg-email`, so it depends on your email program.
- **Auto Refresh** notices what another computer changes on a network share only when files are added, removed or renamed. Linux reports no other changes made there.
- **Create SFX archive** is greyed out unless there is a `7z.sfx` next to the program. 7-Zip only provides one for Windows.
- **Free space** is checked before each file is extracted. If a file is larger than what the volume has left, you can continue or cancel (`src/core/FreeSpace.cpp`). Windows 7-Zip doesn't ask.
- **Language** follows the desktop's language, or the locale if unknown. You can override this in Options > Language. Translations come from 7-Zip's own translations in `data/lang`. Translations for some of Qt's buttons and dialogs come from Qt's own. 7zfm-qt's own strings are in `data/lang/7zfm-qt`, mostly machine-translated.
- **Not applicable on Linux:** NTFS alternate streams, security descriptors, Mark-of-the-Web, large pages, junctions and WSL links. These are not implemented.
- **View and Edit** with no program set in Options > Editor: F3 opens the file's default application and F4 the desktop's default text editor. Upstream uses Notepad for both.

## Known issues and limitations

**Dragging files out of an archive works with Dolphin, Thunar, Nemo, Caja and PCManFM, network folders included. Some limits apply:**

- **Nautilus** only works on Wayland.
- **Dolphin** requires `kio-fuse` for network folders (`smb://`, `sftp://`). Files extracted to `smb://` get the current date.
- 7zfm-qt must stay open until the copy is done. It asks if you close it before that.

**The context menu is not available in Nautilus. It requires a separate extension to be built and will not be supported.**

**An archive inside another one can be changed only if the outer one can be.** The changed archive is kept in a temporary file, and you're asked to save it into the outer archive when you leave it. Partitions inside disk images (VHD, VMDK, QCOW2, raw disk images, etc.) are read only.

## License

LGPL-2.1-or-later, with the unRAR license restriction. See `LICENSE`, which is upstream's `DOC/License.txt`. 7-Zip is Copyright (C) Igor Pavlov.

The language files in `data/lang` are 7-Zip's own, from its Windows installer, under the same license; each names its translators.

Some formats follow other projects and are also under their licenses:
- `src/formats/disc/DiscChd.cpp` follows libchdr and is also under its BSD-3-Clause license (Aaron Giles, Romain Tisserand); see `src/formats/disc/LICENSE.chd`.
- `src/formats/installer/InnoSetup.cpp` is a port of innoextract (Daniel Scharrer, zlib license); see `src/formats/installer/LICENSE.innoextract`.
- `src/formats/installer/InstallShield.cpp` follows unshield (David Eriksson and contributors, MIT license); see `src/formats/installer/LICENSE.unshield`.
- `src/formats/installer/ISSetup.cpp` follows ISx (lifenjoiner, MIT license); see `src/formats/installer/LICENSE.isx`.
- `src/formats/installer/blast.c` and `blast.h`, which `InstallShield3.cpp` decodes with, are Mark Adler's blast from zlib's contrib (zlib license, in `blast.h`).
- `src/formats/AceHandler.cpp` is a port of acefile (Daniel Roethlisberger and contributors, BSD 2-clause license); see `src/formats/LICENSE.acefile`.
- `src/formats/game/DxArchive.cpp` (WOLF RPG Editor's DxLib archives) follows GARbro (morkt, MIT license); see `src/formats/game/LICENSE.garbro`.
- `src/formats/game/Oodle.cpp`, which decodes Unreal paks' Oodle blocks, is a port of oozextract (lvlvllvlvllvlvl and contributors, MIT license); see `src/formats/game/LICENSE.oozextract`.
- `src/formats/game/ValveVpk.cpp` follows ValvePak (Rick and ValvePak contributors, MIT license); see `src/formats/game/LICENSE.valvepak`.
- `src/formats/AsarHandler.cpp` follows Electron's asar (GitHub Inc., MIT license); see `src/formats/LICENSE.asar`.
- `src/formats/ErofsHandler.cpp` follows erofs-utils (Gao Xiang and contributors, used under its MIT license); see `src/formats/LICENSE.erofs-utils`.
- `src/formats/BtrfsHandler.cpp` follows Haiku's Btrfs driver (Haiku contributors, MIT license); see `src/formats/LICENSE.haiku-btrfs`.
- `src/formats/XfsHandler.cpp` follows Haiku's XFS driver (Haiku contributors, MIT license); see `src/formats/LICENSE.haiku-xfs`.
- `src/formats/disc/DiscNintendo.cpp` and `DiscGameCube.cpp` follow nod (Luke Street, used under its MIT license); see `src/formats/disc/LICENSE.nod`.
- `src/formats/stuffit` follows XADMaster, The Unarchiver's library (MacPaw, LGPL-2.1-or-later); see `src/formats/stuffit/LICENSE.xadmaster`. `SitxEnglish.ppmd` is its StuffIt X word list.

*As much as I want to make this CC0 because I didn't write any of it, the project is derived from 7-Zip. Hence it is bound by the same license.*
