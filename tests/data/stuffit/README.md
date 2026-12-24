# StuffIt fixtures

From ssokolow's [stuffit-test-files](https://github.com/ssokolow/stuffit-test-files)
(CC0 1.0: made with StuffIt itself, on Mac OS 9, Mac OS X 10.1 and Windows
under Wine; the password is `password`):

| file | from | covers |
|---|---|---|
| `classic.sit` | `testfile.stuffit45_dlx.mac9.sit` | StuffIt 4.5: LZ+Huffman, resource forks |
| `classic-password.sit.bin` | `testfile.stuffit45_dlx.mac9.password.sit.bin` | StuffIt 4.5's DES, with the key in the resource fork of the MacBinary file |
| `sit5.sit` | `testfile.stuffit651_dlx.mac9.comment.sit` | StuffIt 5 format: Arsenic, comments |
| `sit5-password.sit` | `testfile.stuffit651_dlx.macx1.password.sit` | StuffIt 5 format's RC4 |
| `sitx.sitx` | `testfile.stuffit7_dlx.mac9.sitx` | StuffIt X: Brimstone, Cyanide, the Mac file list |
| `win2009.sitx` | `testfile.stuffit_deluxe_2009.win.sitx` | StuffIt X from Windows: Iron, RC4 copy, and a JPEG recompressed (not supported) |

`sources.sha256` lists the files they hold, from the samples' own sources: for
`._name` the resource fork only, which follows an 82-byte AppleDouble header
(the sources' are written by netatalk, with other Finder information).

`methods.sit` and `deflate.sitx` are made by `make_stuffit.py`, for the
methods StuffIt samples don't use; The Unarchiver extracts them to the same
text (`seq 1 800`).
