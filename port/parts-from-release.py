#!/usr/bin/env python3
"""Writes parts.h (setup.c: size and MD5 of each part of the game's data) from the author's own release, so that a language can be
added on the Switch without its ROM being here. For a new version of the game: its Linux x86-64 program and our data of the US ROM.

    python3 -I port/parts-from-release.py LINUX_PROGRAM US.dat ART.dat port/parts.h"""
import hashlib
import re
import struct
import sys

program, us, art, out = sys.argv[1:]
b, us, art = (open(p, 'rb').read() for p in (program, us, art))
phoff, phsize, phnum = struct.unpack_from('<Q', b, 32)[0], *struct.unpack_from('<HH', b, 54)
segments = [struct.unpack_from('<IIQQQQQQ', b, phoff + i * phsize) for i in range(phnum)]
loads = [(off, va, n) for kind, _, off, va, _, n, _, _ in segments if kind == 1]
to_file = lambda va: next((va - v + o for o, v, n in loads if v <= va < v + n), None)

# the program's pointers, by the place they go to: R_X86_64_RELATIVE in its table of relocations
dynamic = next(s for s in segments if s[0] == 2)
tags = dict(struct.iter_unpack('<QQ', b[dynamic[2]:dynamic[2] + dynamic[5]]))
at = to_file(tags[7])                           # DT_RELA, DT_RELASZ
pointers = {place: to for place, info, to in struct.iter_unpack('<QQQ', b[at:at + tags[8]]) if info == 8}

found = []
for place, to in sorted(pointers.items()):      # { size, MD5 }
    text, size = to_file(to), to_file(place - 8)
    if text and size and re.fullmatch(rb'[0-9a-f]{32}\0', b[text:text + 33]):
        n = struct.unpack_from('<Q', b, size)[0]
        if 1000 < n < 64 << 20:
            found.append((n, b[text:text + 32].decode()))
mine = [(len(d), hashlib.md5(d).hexdigest()) for d in (us, art)]
assert all(m in found for m in mine) and len(found) == 6, ('our data is not the release\'s', mine, found)
at = found.index(mine[0])
of, rest = found[at:at + 4], found[:at] + found[at + 4:]
both = next(r for r in rest if r != mine[1])
entry = lambda e: '{ %d, "%s" }' % e
open(out, 'w').write('/* parts.h: of the author\'s release 2.4, by parts-from-release.py */\nstatic const setup_part setup_part_of[] = { %s };\n'
                     'static const setup_part setup_part_art = %s, setup_part_art_both = %s;\n' % (',\n    '.join(map(entry, of)), entry(mine[1]), entry(both)))
