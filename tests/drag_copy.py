#!/usr/bin/env -S python3 -I
"""Stands in for cp in the GUI tests of dragging ("cp -a -- FILES DIR"), and
reads the files like less simple programs do:

  $MODE=reverse   the last file first
  $MODE=sniff     the start of each file, and then all of it
  $MODE=again     14 MB of each file, and then all of it
  $MODE=backward  the end of each file first
  $MODE=pause     8 s after the first file, as if asking to replace the next
"""

import os
import sys
import time

files, dest, mode = sys.argv[3:-1], sys.argv[-1], os.environ.get("MODE", "")
todo = []
for f in files:
    base = os.path.dirname(f)
    if os.path.isdir(f) and not os.path.islink(f):
        for d, dirs, names in os.walk(f):
            to = os.path.join(dest, os.path.relpath(d, base))
            os.mkdir(to)
            links = [n for n in dirs if os.path.islink(os.path.join(d, n))]
            todo += [(os.path.join(d, n), os.path.join(to, n)) for n in names + links]
    else:
        todo.append((f, os.path.join(dest, os.path.basename(f))))
if mode == "reverse":
    todo.reverse()
failed = 0
for n, (src, to) in enumerate(todo):
    if mode == "pause" and n == 1:
        time.sleep(8)
    try:
        if os.path.islink(src):
            os.symlink(os.readlink(src), to)
            continue
        first = {"sniff": 4096, "again": 14 << 20}.get(mode, 0)
        if first:
            with open(src, "rb") as i:
                i.read(first)
        with open(src, "rb", buffering=0) as i, open(to, "wb") as o:
            if mode == "backward":
                step = 1 << 20
                for pos in reversed(range(0, os.stat(src).st_size, step)):
                    i.seek(pos)
                    o.seek(pos)
                    left = step
                    while left and (b := i.read(left)):
                        o.write(b)
                        left -= len(b)
            else:
                while b := i.read(1 << 17):
                    o.write(b)
    except OSError as e:
        print(src, e, file=sys.stderr)
        failed = 1
with open(os.path.join(dest, "done.txt"), "w") as o:
    o.write("failed\n" if failed else "done\n")
