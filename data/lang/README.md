# Language files

7-Zip's own translations, from the Lang folder of 7-Zip 26.06's Windows
installer (`7z2606-x64.exe`, the only place upstream ships them). They are
licensed under the GNU LGPL, as 7-Zip is, and each file names its
translators. `en.ttt` is upstream's English template.

They are kept as upstream ships them. `tools/update-lang.sh` replaces them
when `external/7zip` moves to a new version.

Each file is UTF-8, starting with `;!@Lang2@!UTF-8!`. A line holding only a
number sets the ID of the line after it; the lines that follow take the next
IDs in turn. The IDs are those of upstream's resources, the same ones
7zfm-qt's English table is built from.
