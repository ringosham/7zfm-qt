#!/usr/bin/env python3
"""Checks 7-Zip language files as upstream's CLang::Open reads them.

  check_lang.py <en.ttt> <file.txt ...>      prints coverage per file
  check_lang.py -q <en.ttt> <file.txt ...>   prints only problems

Fails when a file doesn't load: over 1 MiB, no signature, IDs going down,
text before the first ID, or ID 0 not "7-Zip". Coverage is against en.ttt,
upstream's English template, which lists the IDs upstream translates. IDs
it doesn't list are shown: upstream never asks for them.
"""
import os
import re
import sys

SIGNATURE = ';!@Lang2@!UTF-8!\n'


def parse(data):
    """{id: text} as CLang reads it, or raises ValueError"""
    if len(data) > 1 << 20:
        raise ValueError('over 1 MiB')
    # CLang::Open: '\r' dropped, the text ends at a NUL
    data = data.split(b'\0', 1)[0].replace(b'\r', b'')
    s = data.decode('utf-8')
    if s.startswith('\ufeff'):
        s = s[1:]
    if not s.startswith(SIGNATURE):
        raise ValueError('no ;!@Lang2@!UTF-8! signature')
    s = s[len(SIGNATURE):]
    strings = {}
    ident = -1024
    i = 0
    while i < len(s):
        line = []
        while i < len(s):
            c = s[i]
            i += 1
            if c == '\n':
                break
            if c == '\\':
                if i == len(s) or s[i] == '\n':
                    raise ValueError('backslash at the end of a line')
                c = s[i]
                i += 1
                c = {'n': '\n', 't': '\t', '\\': '\\'}.get(c, '\\' + c)
            line.append(c)
        text = ''.join(line)
        if text.strip(' \t') == '':
            ident += 1
            continue
        if text.startswith(';'):
            ident += 1
            continue
        if re.fullmatch(r'[0-9]+', text):
            n = int(text)
            if n > 1 << 30 or n < ident:
                raise ValueError('ID %d after %d' % (n, ident))
            ident = n
            continue
        if ident < 0:
            raise ValueError('text before the first ID')
        strings[ident] = text
        ident += 1
    if strings.get(0) != '7-Zip':
        raise ValueError('ID 0 is not "7-Zip"')
    return strings


def main(argv):
    quiet = argv[:1] == ['-q']
    if quiet:
        argv = argv[1:]
    if len(argv) < 2:
        print(__doc__, file=sys.stderr)
        return 2
    english = set(parse(open(argv[0], 'rb').read())) - {0, 1, 2}
    bad = 0
    for path in argv[1:]:
        name = os.path.basename(path)
        try:
            strings = parse(open(path, 'rb').read())
        except (ValueError, UnicodeDecodeError) as e:
            print('%s: %s' % (name, e))
            bad += 1
            continue
        used = english & set(strings)
        unknown = sorted(set(strings) - english - {0, 1, 2})
        if not quiet:
            print('%-12s %4d of %d (%3d%%)%s' % (name, len(used), len(english),
                  100 * len(used) // max(len(english), 1),
                  ('  not in en.ttt: ' + ' '.join(map(str, unknown[:8]))) if unknown else ''))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
