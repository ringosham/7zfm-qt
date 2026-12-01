# Language files

7-Zip's own translations, from the Lang folder of 7-Zip 26.06's Windows
installer (`7z2606-x64.exe`, the only place upstream ships them). They are
licensed under the GNU LGPL, as 7-Zip is, and each file names its
translators. `en.ttt` is upstream's English template.

`7zfm-qt/` holds 7zfm-qt's own strings, for the parts upstream doesn't
have: `en.ttt` is their English source (built into the program), and
`<language>.txt` translates them, under the same name as the language's
file here. Most are machine-translated drafts; corrections are welcome.

`tools/gen-menus.py` names the file managers' menu entries (from
upstream's Explorer strings) and the `.desktop` file (from 7zfm-qt's own)
in every language from these files when 7zfm-qt is built.

The files here (not `7zfm-qt/`) are kept as upstream ships them.
`tools/update-lang.sh` replaces them when `external/7zip` moves to a new
version.

Each file is UTF-8, starting with `;!@Lang2@!UTF-8!`. A line holding only a
number sets the ID of the line after it; the lines that follow take the next
IDs in turn. The IDs are those of upstream's resources, the same ones
7zfm-qt's English table is built from.
