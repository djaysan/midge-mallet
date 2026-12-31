#!/usr/bin/env bash
# What a shader costs on the Switch, which no picture or time on the Mac shows: compiled by devkitPro's uam, whose code generator is
# the one in the Switch's driver. Instructions, registers, and how many of its steps (TGSI) are inside loops.
# Run on the Mac: bash port/count-shader.sh k_3_fs_many k_1_fs_many ...     (names in port/gen/rr_glsl.h; fragment stages)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"; T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
python3 -I - "$ROOT/port/gen/rr_glsl.h" "$T" "$@" <<'PY'
import ast, re, sys
text = open(sys.argv[1]).read()
for name in sys.argv[3:]:
    lines = re.search(r'static const char %s\[\] =\n(.*?);\n(?=static|/\*|#define)' % name, text, re.S).group(1).split('\n')
    open('%s/%s.frag' % (sys.argv[2], name), 'w').write(''.join(ast.literal_eval(l.strip()) for l in lines if l.strip()))
PY
docker run --rm -v "$T:/u" -w /u devkitpro/devkita64 bash -c 'for f in "$@"; do uam -s frag -o $f.dksh -r $f.raw -t $f.tgsi $f.frag; done' x "$@"
python3 -I - "$T" "$@" <<'PY'
import re, struct, sys
for name in sys.argv[2:]:
    at = '%s/%s' % (sys.argv[1], name)
    shader = open(at + '.dksh', 'rb').read()
    header = struct.unpack('<I', shader[16:20])[0]
    lines = open(at + '.tgsi').read().split('\n')
    inside = depth = 0
    for l in lines:
        depth += 'BGNLOOP' in l
        inside += depth > 0
        depth -= 'ENDLOOP' in l
    # one word of four is the order the others run in
    print('%s: %d instructions, %d registers; %d steps, %d in loops' % (name, len(open(at + '.raw', 'rb').read()) // 8 * 3 // 4,
          struct.unpack('<I', shader[header + 8:header + 12])[0], sum(bool(re.match(r'\s*\d+:', l)) for l in lines), inside))
PY
