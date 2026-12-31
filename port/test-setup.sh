#!/usr/bin/env bash
# The first launch (setup_switch.c with the author's setup) run in a container, as on a card: bash port/test-setup.sh
# Needs the image of test-linux.sh. The stand-ins for the Switch are in setup-test/.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
bash "$ROOT/port/build-switch.sh" --prepare
docker run --rm -i -v "$ROOT:/w:ro" -w /w ct-linux-test:2 bash -s <<'IN'
set -e
S=secretofmana/native/som V=$S/tools/convert I="-Iport/setup-test -Iport/build/setup -Iport -I$S/setup -I$S/tools/convert -I$S/src -Inativeshvc/include"
F="-std=gnu11 -g -O2 -fsanitize=address,undefined -w -D_GNU_SOURCE -DSOM_SETUP $I"
mkdir -p /tmp/o; cd /w
n=0; for f in $V/*.c port/build/setup/lists.c; do case $f in */main.c) continue; esac; n=$((n+1)); echo "gcc $F -c $f -o /tmp/o/v$n.o"; done > /tmp/cc
for f in $S/setup/{setup,saves,files,md5}.c port/setup_switch.c port/setup-test/main.c; do echo "gcc $F -c $f -o /tmp/o/$(basename ${f%.c})-s.o"; done >> /tmp/cc
xargs -P4 -I{} sh -c '{}' < /tmp/cc
cat > /tmp/rest.c <<'C'
/* what the game itself has */
#include <stdbool.h>
#include <stdint.h>
bool (*language_ask_later)(void);
void data_give(const uint8_t *d, uint32_t n) { (void)d, (void)n; }
C
gcc $F -c /tmp/rest.c -o /tmp/o/rest.o; gcc -fsanitize=address,undefined /tmp/o/*.o -o /tmp/first -lm -lpthread
export ASAN_OPTIONS=detect_leaks=0
ROM="secretofmana/references/Secret of Mana (USA).sfc" H=/switch/midge-mallet
try() { echo "--- $1"; shift; set +e; /tmp/first "$@" 2>/tmp/err; got=$?; set -e; grep -E 'setup:|ERROR|runtime error' /tmp/err || true; }
is() { [ "$got" = "$1" ] || { echo "FAILED: ended with $got, not $1"; tail -5 /tmp/err; exit 1; }; }
same() { python3 - <<'PY'
import glob, hashlib, os
want = open('/w/port/build/data/us.dat', 'rb').read(), open('/w/port/build/data/art.dat', 'rb').read()
have = {os.path.basename(p): open(p, 'rb').read() for p in glob.glob('/switch/midge-mallet/data/*')}
print('data:', {k: len(v) for k, v in have.items()})
assert all(any(w in v for v in have.values()) for w in want), 'the data is not what test-linux.sh plays with'
PY
}
mkdir -p $H/data
try "no ROM: look again, then leave" A+; is 1
mkdir -p /roms/snes; cp "$ROM" "/roms/snes/mana.sfc"; head -c 4096 /dev/zero > "/roms/snes/._mana.sfc"
try "closed while it works" h; is 1
try "ROM in /roms/snes" A; is 0; same
rm -rf /roms
try "second start, ROM gone" ""; is 0
echo 1 > $H/data/add-language.txt
try "Add Language, nothing there" +; is 0
try "asked only once" ""; is 0; same
rm -rf $H/data; mkdir -p $H/data
head -c 2097152 /dev/urandom > $H/wrong.sfc
try "another file in the game's folder" +; is 1
rm $H/wrong.sfc; { head -c 512 /dev/zero; cat "$ROM"; } > "$H/Secret.SMC"
try "with a copier's header, .SMC" A; is 0; same
f=$(ls -S $H/data/* | head -1); printf 'x' | dd of="$f" bs=1 seek=100000 conv=notrunc 2>/dev/null
try "damaged data is made again" ""; echo "ended with $got"
echo "ALL FINE"
IN
