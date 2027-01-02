# Built by packaging/rpm/build.sh, which passes the version (z7ver) and
# the source tarball of the working tree.
%bcond_without check
# no LTO, as in the Arch and Debian packages
%global _lto_cflags %{nil}

Name:           7zfm-qt
Version:        %{z7ver}
Release:        1%{?dist}
Summary:        Qt port of the 7-Zip File Manager
License:        LGPL-2.1-or-later AND BSD-3-Clause AND BSD-2-Clause AND MIT AND Zlib AND LicenseRef-unRAR
URL:            https://github.com/ringosham/7zfm-qt
Source0:        %{name}-%{version}.tar.gz

BuildRequires:  cmake >= 3.21
BuildRequires:  desktop-file-utils
BuildRequires:  gcc-c++
BuildRequires:  libxcb-devel
BuildRequires:  ninja-build
BuildRequires:  pkgconfig(fuse3)
BuildRequires:  pkgconfig(libzstd)
BuildRequires:  pkgconfig(zlib)
BuildRequires:  bzip2-devel
BuildRequires:  pkgconfig(liblz4)
BuildRequires:  pkgconfig(flac)
BuildRequires:  python3
BuildRequires:  qt6-qtbase-devel >= 6.5
%if %{with check}
BuildRequires:  dbus-daemon
BuildRequires:  dosfstools
BuildRequires:  e2fsprogs
BuildRequires:  mtools
BuildRequires:  qemu-img
BuildRequires:  util-linux
BuildRequires:  xz
%endif
# dragging files out of archives: fusermount3
Requires:       fuse3
Recommends:     qt6-qtwayland
Recommends:     xdg-utils
# network folders don't open without one; Dolphin's take files dragged out
# of archives by the first
Recommends:     (kio-fuse or gvfs-fuse)
# Qt's own dialogs and buttons in the user's language
Recommends:     qt6-qttranslations
Suggests:       upx

%description
7zfm-qt is the Windows 7-Zip File Manager (7zFM) on Qt 6, built on the
unmodified 7-Zip engine. It opens archives, disk images and partitions by
signature rather than by extension, and opens nested items in place: a
partition inside a VHDX, the filesystem inside that partition, or a tar
inside an xz, without extracting them first.

It reads every format 7-Zip reads, including RAR, and can create, update,
test and extract archives, with one or two panels.

%prep
%autosetup -n %{name}-%{version}

%build
%cmake -G Ninja
%cmake_build

%install
%cmake_install

%check
desktop-file-validate %{buildroot}%{_datadir}/applications/%{name}.desktop
%if %{with check}
%ctest
%endif

%files
%license LICENSE external/7zip/DOC/unRarLicense.txt src/formats/disc/LICENSE.chd src/formats/installer/LICENSE.innoextract src/formats/installer/LICENSE.unshield src/formats/installer/LICENSE.isx src/formats/LICENSE.acefile src/formats/game/LICENSE.oozextract src/formats/game/LICENSE.garbro src/formats/LICENSE.asar src/formats/LICENSE.erofs-utils src/formats/LICENSE.haiku-btrfs src/formats/LICENSE.haiku-xfs src/formats/disc/LICENSE.nod src/formats/game/LICENSE.valvepak src/formats/stuffit/LICENSE.xadmaster
%doc README.md
%{_bindir}/%{name}
%{_mandir}/man1/%{name}.1*
%{_datadir}/applications/%{name}.desktop
%{_datadir}/%{name}/
%{_datadir}/icons/hicolor/*/apps/%{name}.*
# co-owned: the file managers that read these may not be installed
%dir %{_datadir}/kio
%dir %{_datadir}/kio/servicemenus
%dir %{_datadir}/nemo
%dir %{_datadir}/nemo/actions
%dir %{_datadir}/file-manager
%dir %{_datadir}/file-manager/actions
%dir %{_libexecdir}/thunar-archive-plugin
%{_datadir}/kio/servicemenus/%{name}-*.desktop
%{_datadir}/nemo/actions/%{name}-*.nemo_action
%{_datadir}/file-manager/actions/%{name}-*.desktop
%{_libexecdir}/thunar-archive-plugin/%{name}.tap

%changelog
* Sat Jan 02 2027 Ringo Sham <ringosham@gmail.com> - 0.13.0-1
- A big parity update: most of what the File Manager has on Windows and 7zfm-qt lacked is here now. What comes from there is marked [upstream].
- [upstream] Right-clicking files and folders in a panel shows a menu, with the 7-Zip commands in it.
- [upstream] Folders refresh by themselves when something in them changes. View > Auto Refresh turns it off.
- [upstream] Flat View also works for folders on disk.
- [upstream] Network in the Computer folder finds servers, and addresses such as smb://server/share open. This needs kio-fuse, or GVfs on other desktops than KDE.
- [upstream] Files can be dropped on folders in the list. Files dropped from other programs become a new archive; Ctrl copies them and Shift moves them instead. Dragging with the right button asks what to do.
- [upstream] Archives inside other archives can be changed, and are saved back into the outer one.
- [upstream] Add, Extract, Test and the benchmark run on their own, so the window stays free and can be closed.
- [upstream] The progress window lists errors as they come, shows the packed size and the ratio, and has a Background button. Cancel asks first.
- [upstream] Files on disk can have comments (Ctrl+Z).
- [upstream] New in the menus: Diff, Compress and email, Open archive as a given type, testing a checksum file, Toolbars, Folders History, the sort commands, the precision of times, Select by Type, Delete Temporary Files and Help > Contents.
- [upstream] The "Show real file icons" and "Alternative selection mode" settings work.
- [upstream] F3 on folders shows their size, Ctrl+C copies the names of the selected items, and Right Ctrl with a digit opens a favorite. Shift+F4, Ctrl+W, Alt+F1 and Alt+F2 work too.
- [upstream] Each panel has its own status bar.
- [upstream] More formats, compression methods and checksums can be loaded from libraries made for 7-Zip 23 or later.
- With nothing selected, Test, Copy and Move take every item, and Delete takes none. They used to take only the focused item, so Test could miss a damaged file.
- Files whose names aren't UTF-8 can be moved to the trash, and work from the file managers' menus.
- Commands that can't work are greyed out.
- Add to Archive > Options offers the timestamp precision, which was missing, and has no empty areas.

* Thu Dec 31 2026 Ringo Sham <ringosham@gmail.com> - 0.12.0-1
- [upstream] 7-Zip 26.07 improves CRAMFS and CPIO support and fixes bugs and security issues.
- [upstream] ISO images with invalid timestamps can now open. Properties shows the volume descriptors and which one was opened.
- [upstream] Files with insecure names are no longer opened in other applications: those with a right-to-left override, or five blank or invisible characters in a row.
- [upstream] Updated the Uyghur translation.

* Tue Dec 29 2026 Ringo Sham <ringosham@gmail.com> - 0.12.0-1
- Files dragged out of an archive are extracted straight into the file manager's copy. The drop is instant, there is no wait before it, and temporary files are rarely needed.
- Dragging out works in Nautilus on Wayland, and in the GTK PCManFM on X11.
- Closing the window during such a copy asks whether to cancel it.
- The main window can't be closed while an operation runs, as in 7-Zip on Windows.
- fuse3 is now required.

* Mon Dec 28 2026 Ringo Sham <ringosham@gmail.com> - 0.11.1-1
- Dragging out a file that is slow to extract no longer leaves a cut-off or damaged file (PCManFM-Qt and the Plasma desktop on X11).
- The 7-Zip submenus have their names in the GTK PCManFM.

* Mon Dec 28 2026 Ringo Sham <ringosham@gmail.com> - 0.11.0-1
- LVM opens, read only, if all of it is in a single file or partition. RAID, thin, cached and snapshot volumes are listed, but not supported.
- The device list shows the names of LVM volumes and unlocked LUKS volumes, not only dm-0 and the like.

* Sun Dec 27 2026 Ringo Sham <ringosham@gmail.com> - 0.10.0-1
- Btrfs volumes open, read only: zlib, LZO and ZSTD compression, with subvolumes and snapshots as folders. Data is checked against its checksums.
- XFS volumes open, read only, versions 4 and 5.
- ext4 volumes with encrypted folders open; they didn't before. The encrypted files are listed, but decryption is not supported.
- LUKS encrypted volumes say that decryption is not supported.
- An archive that opens with an error and an empty list shows the error at once.

* Sun Dec 27 2026 Ringo Sham <ringosham@gmail.com> - 0.9.0-1
- StuffIt archives open: .sit, .sitx and self-extracting ones, also with a password (.sit). Resource forks come out as ._name files.
- LZ4 files, Electron's .asar, and SquashFS with LZ4 open.
- Valve's .vpk, Quake's .pak and Doom's and Half-Life's .wad open.
- Android's payload.bin updates and EROFS images open.
- E01 forensic images, and GameCube and Wii discs in .rvz, .wia, .gcz and .wbfs, open.
- Files can be dragged out to network folders (smb://, sftp://) in Dolphin, with kio-fuse installed.
- On Wayland, files can be dragged out to Thunar, Nemo, Caja and PCManFM-Qt.

* Wed Dec 23 2026 Ringo Sham <ringosham@gmail.com> - 0.8.2-1
- Extracting a file larger than the free space asks first, instead of filling the disk and leaving a cut-off file.
- Opening a file from an archive while the cache folder's disk is full shows an error; nothing happened before.
- 7zfm-qt's own strings use Microsoft's terms in Chinese and other languages.

* Thu Dec 10 2026 Ringo Sham <ringosham@gmail.com> - 0.8.1-1
- Opening a file that can't be read, such as a block device without permission, shows the error once instead of twice.
- With no display, or one that can't be reached, 7zfm-qt says so and exits instead of crashing in Qt.

* Wed Dec 02 2026 Ringo Sham <ringosham@gmail.com> - 0.8.0-1
- The interface is in your language, with 7-Zip's own translations; Options > Language picks another, applied at once.
- The file managers' menu entries and the desktop entry are named in every language.
- Backslashes in zip paths made on Unix show as folders, with a bar to revert.
- Fixed a crash in the compress dialog when -t names a single-file format it doesn't list.

* Mon Nov 23 2026 Ringo Sham <ringosham@gmail.com> - 0.7.1-1
- Plain .zst files can be written; updating one compresses its file again, as with .gz and .xz.

* Mon Nov 23 2026 Ringo Sham <ringosham@gmail.com> - 0.7.0-1
- Files can be added to, deleted from and renamed in ISO 9660 images; bootable ones stay bootable.
- The same for FAT12, FAT16 and FAT32 images, floppy images among them.
- Dropping files onto an archive asks first, as upstream 7-Zip does.

* Mon Nov 23 2026 Ringo Sham <ringosham@gmail.com> - 0.6.1-1
- The "Show .. item" setting works; ".." is never part of a selection.

* Mon Nov 23 2026 Ringo Sham <ringosham@gmail.com> - 0.6.0-1
- Installers open: Inno Setup, InstallShield (cabinets, version 3 archives, single-file setup.exe).
- Game archives open: Unity, Unreal .pak (with Oodle), Godot, Ren'Py, RPG Maker, WOLF RPG Editor, KiriKiri, Bethesda.
- ACE archives, and PowerISO DAA, gBurner GBI and MagicISO UIF images open.
- UPX-packed executables show unpacked, with the system's upx.
- An error is shown once, not again as a second message.

* Sun Nov 22 2026 Ringo Sham <ringosham@gmail.com> - 0.5.6-1
- Dragging a crafted archive's ".." folder out no longer names the temp folder's parent.

* Sat Nov 21 2026 Ringo Sham <ringosham@gmail.com> - 0.5.5-1
- Zip files made on Windows with '\' in paths open as folders.
- Names Windows can't store are changed when extracting to FAT, exFAT, NTFS or SMB.

* Sat Nov 21 2026 Ringo Sham <ringosham@gmail.com> - 0.5.4-1
- The progress window keeps long paths to three lines.

* Sat Nov 21 2026 Ringo Sham <ringosham@gmail.com> - 0.5.3-1
- Disc images with more than one track show their tracks.

* Sat Nov 21 2026 Ringo Sham <ringosham@gmail.com> - 0.5.2-1
- lzip files open (.lz, .tar.lz, .tlz), read only.

* Fri Nov 20 2026 Ringo Sham <ringosham@gmail.com> - 0.5.1-1
- exFAT volumes open, read only.

* Fri Nov 20 2026 Ringo Sham <ringosham@gmail.com> - 0.5.0-1
- Disc images: CUE/BIN, CCD, MDS, NRG, GDI, CDI, CHD, CSO/ZSO, CISO, ISZ, ECM, zisofs.

* Sat Nov 14 2026 Ringo Sham <ringosham@gmail.com> - 0.4.3-1
- Open a .tar.xz on all cores: its tar is extracted instead of read in place.

* Fri Nov 13 2026 Ringo Sham <ringosham@gmail.com> - 0.4.2-1
- Remove 7zO temp folders left by a crashed instance on launch.

* Fri Nov 13 2026 Ringo Sham <ringosham@gmail.com> - 0.4.1-1
- Compressed tars open at the tar's contents; nested archives in memory are read-only.

* Tue Nov 10 2026 Ringo Sham <ringosham@gmail.com> - 0.4.0-1
- Compressed tar in one step: tgz, tbz2, txz and tzst (libzstd).

* Tue Nov 10 2026 Ringo Sham <ringosham@gmail.com> - 0.3.1-1
- 7zG command line, a man page, and full-width overwrite dialog buttons.

* Mon Nov 09 2026 Ringo Sham <ringosham@gmail.com> - 0.3.0-1
- 7-Zip context menus for Dolphin, Nemo, PCManFM-Qt, Caja and Thunar.

* Mon Nov 09 2026 Ringo Sham <ringosham@gmail.com> - 0.2.1-1
- 7-Zip 26.06; Combine also recognizes parts made by Linux split.

* Sun Nov 01 2026 Ringo Sham <ringosham@gmail.com> - 0.2.0-1
- 7-Zip's assembly LZMA decoder (built with uasm on x86_64).

* Fri Oct 30 2026 Ringo Sham <ringosham@gmail.com> - 0.1.1-1
- Symbolic links show the link emblem.

* Fri Oct 30 2026 Ringo Sham <ringosham@gmail.com> - 0.1.0-1
- First RPM packaging.
