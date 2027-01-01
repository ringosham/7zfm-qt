#!/usr/bin/env python3
"""Writes the file managers' context-menu entries for 7zfm-qt, and its
.desktop file, in every language of data/lang.

  gen-menus.py <app .desktop file> <lang dir> <output dir>

The entries are those of upstream's Explorer menu (Explorer/ContextMenu.cpp):
a "7-Zip" submenu and a "CRC SHA" submenu next to it. Each runs one of the
command-line modes in src/ui/ShellCommand.cpp. Their names come from
upstream's Explorer strings (IDS_CONTEXT_*), so 7-Zip's translations cover
them; the .desktop file's GenericName and Comment come from 7zfm-qt's own
strings (data/lang/7zfm-qt). Writes:

  kio/          KDE Dolphin service menus  -> share/kio/servicemenus
  nemo/         Nemo actions               -> share/nemo/actions
  fma/          FileManager-Actions        -> share/file-manager/actions
                (PCManFM-Qt, Caja with caja-actions)
  applications/ the .desktop file          -> share/applications

Thunar's entries come from data/menus/7zfm-qt.tap (thunar-archive-plugin).
"""

import os
import re
import sys

APP = "7zfm-qt"

# (id, label, command-line mode, archives only)
MAIN = [
    ("open", "Open archive", None, True),
    ("extract", "Extract files...", "--extract", True),
    ("extract-here", "Extract Here", "--extract-here", True),
    ("extract-to", 'Extract to "*/"', "--extract-to", True),
    ("test", "Test archive", "--test", True),
    ("add", "Add to archive...", "--add", False),
    ("add-email", "Compress and email...", "--add-email", False),
    ("add-7z", 'Add to "*.7z"', "--add-7z", False),
    ("add-7z-email", 'Compress to "*.7z" and email', "--add-7z-email", False),
    ("add-zip", 'Add to "*.zip"', "--add-zip", False),
    ("add-zip-email", 'Compress to "*.zip" and email', "--add-zip-email", False),
]

# upstream's string for each, and what fills its {0}
# (Explorer/resource.h IDS_CONTEXT_*)
MAIN_LANG = {
    "open": (2322, None),
    "extract": (2323, None),
    "extract-here": (2326, None),
    "extract-to": (2327, '"*/"'),
    "test": (2325, None),
    "add": (2324, None),
    "add-email": (2329, None),
    "add-7z": (2328, '"*.7z"'),
    "add-7z-email": (2330, '"*.7z"'),
    "add-zip": (2328, '"*.zip"'),
    "add-zip-email": (2330, '"*.zip"'),
}

# 7zfm-qt's own strings for the .desktop file (src/core/LangIds.h)
DESKTOP_LANG = {"GenericName": 30013, "Comment": 30014}

# language file name -> the locale a .desktop key takes; the others are
# the same. mng and mng2 (Mongolian script, the second in a legacy font
# encoding) have no locale name a desktop would ask for.
LOCALES = {
    "zh-tw": "zh_TW", "zh-cn": "zh_CN", "pt-br": "pt_BR",
    "sr-spl": "sr@latin", "sr-spc": "sr", "uz-cyrl": "uz@cyrillic",
    "pa-in": "pa", "ku-ckb": "ckb", "va": "ca@valencia",
}
SKIP_LANGS = {"mng", "mng2"}

# (id, label, method) as upstream's g_HashCommands
HASHES = [
    ("crc32", "CRC-32", "CRC32"),
    ("crc64", "CRC-64", "CRC64"),
    ("xxh64", "XXH64", "XXH64"),
    ("md5", "MD5", "MD5"),
    ("sha1", "SHA-1", "SHA1"),
    ("sha256", "SHA-256", "SHA256"),
    ("sha384", "SHA-384", "SHA384"),
    ("sha512", "SHA-512", "SHA512"),
    ("sha3-256", "SHA3-256", "SHA3-256"),
    ("blake2sp", "BLAKE2sp", "BLAKE2sp"),
    ("all", "*", "*"),
]
HASH_FILE = ("sha256-file", "SHA-256 -> *.sha256")
# "Test archive : Checksum", of two of upstream's strings (2325, 1046)
HASH_TEST = "hash-test"
HASH_TEST_LANG = (2325, 1046)

# (id, type) as upstream's kOpenTypes: what to take one file for, which can be
# any. In a submenu of its own; Nemo, which has none, doesn't get them.
OPEN_TYPES = [
    ("open-as-any", "*"),
    ("open-as-parser", "#"),
    ("open-as-parser-all", "#:e"),
    ("open-as-7z", "7z"),
    ("open-as-zip", "zip"),
    ("open-as-cab", "cab"),
    ("open-as-rar", "rar"),
]
OPEN_LANG = 2322


def archive_mime_types(desktop_file):
    """The app's MimeType list, without the catch-all types."""
    with open(desktop_file, encoding="utf-8") as f:
        for line in f:
            if line.startswith("MimeType="):
                types = [t for t in line.strip()[len("MimeType="):].split(";") if t]
                return [t for t in types
                        if t != "application/octet-stream" and not t.startswith("inode/")]
    raise SystemExit(f"{desktop_file}: no MimeType line")


def parse_lang(path):
    """{id: text} of a 7-Zip language file, as CLang reads it"""
    data = open(path, "rb").read().replace(b"\r", b"").decode("utf-8").lstrip("\ufeff")
    data = data.split("\0")[0]
    lines = data.split("\n")
    if not lines[0].startswith(";!@Lang2@!UTF-8!"):
        raise SystemExit(f"{path}: not a 7-Zip language file")
    res, ident = {}, -1024
    for line in lines[1:]:
        if line.strip(" \t") == "" or line.startswith(";"):
            ident += 1
            continue
        if re.fullmatch(r"[0-9]+", line):
            ident = int(line)
            continue
        text, i = [], 0
        while i < len(line):
            c = line[i]
            if c == "\\" and i + 1 < len(line):
                i += 1
                c = {"n": "\n", "t": "\t", "\\": "\\"}.get(line[i], "\\" + line[i])
            text.append(c)
            i += 1
        res[ident] = "".join(text)
        ident += 1
    return res


def load_langs(lang_dir):
    """[(locale, {id: text})], upstream's strings and 7zfm-qt's together"""
    english = parse_lang(os.path.join(lang_dir, "en.ttt"))
    english.update(parse_lang(os.path.join(lang_dir, APP, "en.ttt")))
    langs = []
    for fn in sorted(os.listdir(lang_dir)):
        name = fn[:-4]
        if not fn.endswith(".txt") or name in SKIP_LANGS:
            continue
        strings = parse_lang(os.path.join(lang_dir, fn))
        own = os.path.join(lang_dir, APP, fn)
        if os.path.exists(own):
            strings.update(parse_lang(own))
        langs.append((LOCALES.get(name, name), strings))
    langs.sort()
    return english, langs


def plain(text):
    """a menu string without its mnemonic, on one line"""
    text = re.sub(r"&(.)", r"\1", text).replace("\n", " ")
    return text.strip()


def desktop_value(text):
    # a .desktop localestring: '\' starts an escape
    return text.replace("\\", "\\\\")


def localized(english, langs, ident, arg=None, prefix=""):
    """[(locale, text)] for one string, where a language has its own"""
    def fill(s):
        s = plain(s)
        return prefix + (s.replace("{0}", arg) if arg is not None else s)
    base = fill(english[ident])
    res = []
    for loc, strings in langs:
        s = strings.get(ident)
        if s is None or (arg is not None and "{0}" not in s):
            continue
        s = fill(s)
        if s and s != base:
            res.append((loc, s))
    return res


def name_lines(key, values):
    return "".join(f"{key}[{loc}]={desktop_value(s)}\n" for loc, s in values)


def entries():
    """(submenu, id, label, exec arguments before the files, archives only)"""
    for ident, label, mode, arc in MAIN:
        yield "7-Zip", ident, label, mode, arc
    for ident, label, method in HASHES:
        # "*" is a reserved character in an Exec line, so it is quoted
        arg = f'"{method}"' if method == "*" else method
        yield "CRC SHA", "hash-" + ident, label, "--hash " + arg, False
    yield "CRC SHA", "hash-" + HASH_FILE[0], HASH_FILE[1], "--hash-file", False
    yield "CRC SHA", HASH_TEST, "Test archive : Checksum", "--hash-test", False


def exec_line(mode, files_code, file_code):
    if mode is None:
        return f"{APP} {file_code}"
    return f"{APP} {mode} {files_code}"


def open_as_exec(kind):
    # '*' and '#' are reserved characters in an Exec line
    return f'{APP} %f "-t{kind}"'


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)


def gen_kio(out, arc_types, english, langs):
    # one service menu per MIME filter; KDE merges same-named submenus
    groups = [
        ("archive", arc_types, "7-Zip", True),
        ("add", ["all/all"], "7-Zip", False),
        ("hash", ["all/all"], "CRC SHA", False),
    ]
    for name, types, submenu, arc in groups:
        items = [e for e in entries() if e[0] == submenu and e[4] == arc]
        text = ("[Desktop Entry]\n"
                "Type=Service\n"
                "X-KDE-ServiceTypes=KonqPopupMenu/Plugin\n"
                f"MimeType={';'.join(types)};\n"
                f"Actions={';'.join(e[1] for e in items)};\n"
                f"X-KDE-Submenu={submenu}\n"
                "X-KDE-Priority=TopLevel\n"
                f"Icon={APP}\n")
        for _, ident, label, mode, _ in items:
            text += (f"\n[Desktop Action {ident}]\n"
                     f"Name={label}\n"
                     + name_lines("Name", main_names(english, langs, ident)) +
                     f"Icon={APP}\n"
                     f"Exec={exec_line(mode, '%F', '%f')}\n")
        write(os.path.join(out, "kio", f"{APP}-{name}.desktop"), text)

    # for every file, so not with X-KDE-Priority=TopLevel
    text = ("[Desktop Entry]\n"
            "Type=Service\n"
            "X-KDE-ServiceTypes=KonqPopupMenu/Plugin\n"
            "MimeType=all/allfiles;\n"
            "X-KDE-RequiredNumberOfUrls=1\n"  # a number: no ';'
            f"Actions={';'.join(ident for ident, _ in OPEN_TYPES)};\n"
            f"X-KDE-Submenu=7-Zip: {plain(english[OPEN_LANG])}\n"
            + name_lines("X-KDE-Submenu", localized(english, langs, OPEN_LANG, prefix="7-Zip: ")) +
            f"Icon={APP}\n")
    for ident, kind in OPEN_TYPES:
        text += (f"\n[Desktop Action {ident}]\n"
                 f"Name={kind}\n"
                 f"Icon={APP}\n"
                 f"Exec={open_as_exec(kind)}\n")
    write(os.path.join(out, "kio", f"{APP}-open-as.desktop"), text)


def gen_nemo(out, arc_types, english, langs):
    # Nemo has no submenus for packaged actions: the 7-Zip commands and the
    # all-methods checksum, prefixed so that they sort together; of those that
    # email, only the one with the dialog
    for submenu, ident, label, mode, arc in entries():
        if submenu == "CRC SHA" and ident != "hash-all" or ident in ("add-7z-email", "add-zip-email"):
            continue
        name = f"7-Zip: {label}" if submenu == "7-Zip" else "CRC SHA: *"
        names = main_names(english, langs, ident, "7-Zip: ") if submenu == "7-Zip" else []
        text = ("[Nemo Action]\n"
                f"Name={name}\n"
                + name_lines("Name", names) +
                f"Exec={exec_line(mode, '%F', '%F')}\n"
                f"Icon-Name={APP}\n"
                f"Selection={'s' if mode is None else 'notnone'}\n")
        text += f"Mimetypes={';'.join(arc_types)};\n" if arc else "Extensions=any;\n"
        text += "Quote=double\n" f"Dependencies={APP};\n"
        write(os.path.join(out, "nemo", f"{APP}-{ident}.nemo_action"), text)


def gen_fma(out, arc_types, english, langs):
    # FileManager-Actions: one file per action, and a Type=Menu file for each
    # submenu that lists them
    menus = {}
    for submenu, ident, label, mode, arc in entries():
        action_id = f"{APP}-{ident}"
        menus.setdefault(submenu, []).append(action_id)
        types = arc_types if arc else ["all/all"]
        text = ("[Desktop Entry]\n"
                "Type=Action\n"
                f"Name={label}\n"
                + name_lines("Name", main_names(english, langs, ident)) +
                f"Icon={APP}\n"
                "Profiles=main;\n"
                "\n[X-Action-Profile main]\n"
                f"MimeTypes={';'.join(types)};\n"
                f"Exec={exec_line(mode, '%F', '%f')}\n")
        if mode is None:
            text += "SelectionCount==1\n"
        write(os.path.join(out, "fma", f"{action_id}.desktop"), text)
    for ident, kind in OPEN_TYPES:
        write(os.path.join(out, "fma", f"{APP}-{ident}.desktop"),
              "[Desktop Entry]\n"
              "Type=Action\n"
              f"Name={kind}\n"
              f"Icon={APP}\n"
              "Profiles=main;\n"
              "\n[X-Action-Profile main]\n"
              "MimeTypes=all/allfiles;\n"
              f"Exec={open_as_exec(kind)}\n"
              "SelectionCount==1\n")
    title = plain(english[OPEN_LANG])
    names = localized(english, langs, OPEN_LANG)
    write(os.path.join(out, "fma", f"{APP}-menu-open-as.desktop"),
          "[Desktop Entry]\n"
          "Type=Menu\n"
          f"Name={title}\n" + name_lines("Name", names) +
          f"Tooltip={title}\n" + name_lines("Tooltip", names) +
          f"Icon={APP}\n"
          f"ItemsList={';'.join(f'{APP}-{ident}' for ident, _ in OPEN_TYPES)};\n")
    # after "Open archive", as in Explorer
    menus["7-Zip"].insert(1, f"{APP}-menu-open-as")
    for submenu, ids in menus.items():
        menu_id = f"{APP}-menu" if submenu == "7-Zip" else f"{APP}-menu-hash"
        # the GTK PCManFM titles a submenu with its Tooltip, not its Name
        text = ("[Desktop Entry]\n"
                "Type=Menu\n"
                f"Name={submenu}\n"
                f"Tooltip={submenu}\n"
                f"Icon={APP}\n"
                f"ItemsList={';'.join(ids)};\n")
        write(os.path.join(out, "fma", f"{menu_id}.desktop"), text)


def main_names(english, langs, ident, prefix=""):
    """a 7-Zip submenu entry's translated names; none for the checksums"""
    if ident == HASH_TEST:
        a, b = HASH_TEST_LANG
        return [(loc, f"{plain(s[a])} : {plain(s[b])}") for loc, s in langs if a in s and b in s]
    if ident not in MAIN_LANG:
        return []
    lang_id, arg = MAIN_LANG[ident]
    label = next(e[1] for e in MAIN if e[0] == ident)
    if plain(english[lang_id]).replace("{0}", arg or "{0}") != label:
        raise SystemExit(f"{ident}: '{label}' is not upstream's '{english[lang_id]}'")
    return localized(english, langs, lang_id, arg, prefix)


def gen_desktop(out, desktop_file, english, langs):
    """the app's .desktop file with GenericName[xx] and Comment[xx]"""
    res = []
    with open(desktop_file, encoding="utf-8") as f:
        for line in f:
            if "=" in line and "[" in line.split("=", 1)[0]:
                raise SystemExit(f"{desktop_file}: translations come from data/lang, not here")
            res.append(line)
            key, _, value = line.rstrip("\n").partition("=")
            if key in DESKTOP_LANG:
                ident = DESKTOP_LANG[key]
                if english[ident] != value:
                    raise SystemExit(f"{desktop_file}: {key} is not en.ttt's {ident} '{english[ident]}'")
                res.append(name_lines(key, localized(english, langs, ident)))
    write(os.path.join(out, "applications", os.path.basename(desktop_file)), "".join(res))


def main():
    if len(sys.argv) != 4:
        raise SystemExit(__doc__)
    desktop_file, lang_dir, out = sys.argv[1:]
    arc_types = archive_mime_types(desktop_file)
    english, langs = load_langs(lang_dir)
    gen_kio(out, arc_types, english, langs)
    gen_nemo(out, arc_types, english, langs)
    gen_fma(out, arc_types, english, langs)
    gen_desktop(out, desktop_file, english, langs)


if __name__ == "__main__":
    main()
