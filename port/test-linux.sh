#!/usr/bin/env bash
# Builds the game for Linux with the Switch's renderer (port/rr_gl.c, drawn by the processor) and runs it with no window.
# Run on the Mac: bash port/test-linux.sh UPDATES [INPUT_FILE]     pictures go to port/shots as .png
#   REFERENCE=1: the engine's own Vulkan renderer draws the same pictures into its folder reference, and they are compared
#   SHOTS=name: another folder than shots, for two runs at a time; KEEP=1: the saves of the run before stay
#   SAVE=som.sav: the game begins with these saved games
#   PLAY=script: the author's scripts of buttons and conditions (secretofmana/native/checks/play.h); its shots are the pictures
#   RR_BOX=0 to 2: the text boxes in a new style (rr_gl.c, BOX_NIGHT ...); 3, as the game has them, is the default here; 9: all in turn;
#   empty: as the menu says
#   RR_SIZE=1280x720 and RR_EVERY=60 are the defaults (rr_gl.c); INPUT_FILE: nativeshvc/docs/api.md, --input
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
docker image inspect ct-linux-test:2 >/dev/null 2>&1 || docker build -q -t ct-linux-test:2 - <<'DOCKER'
FROM ubuntu:22.04
RUN apt-get update && apt-get install -y --no-install-recommends gcc make libc6-dev libegl-dev libgl-dev libegl1 libgl1-mesa-dri libegl-mesa0 netpbm gdb mesa-vulkan-drivers libvulkan1 libvulkan-dev glslang-tools python3 python3-numpy && rm -rf /var/lib/apt/lists/*
DOCKER
bash "$ROOT/port/build-switch.sh" --prepare
D="$ROOT/port/build/data"         # as setup.c makes it on the Switch, from the US ROM
if [ ! -f "$D/game.dat" ]; then
  V="$ROOT/secretofmana/native/som/tools/convert"; mkdir -p "$D"
  clang -O2 -w -I"$V" "$V"/*.c "$ROOT/port/build/setup/lists.c" -o "$D/convert"
  "$D/convert" us "$ROOT/secretofmana/references/Secret of Mana (USA).sfc" "$D/us.dat" > "$D/log.txt" 2>&1
  "$D/convert" art "$D/us.dat" "$D/art.dat" >> "$D/log.txt" 2>&1
  cat "$D/us.dat" "$D/art.dat" > "$D/game.dat"
fi
SHOTS="$ROOT/port/${SHOTS:-shots}"
# the engine's own pictures of a script stay as they are for as long as the script does
OLD="$ROOT/port/build/reference-$(cat "${PLAY:-/dev/null}" "$D/game.dat" | shasum | cut -c1-12)-${RR_SIZE:-1280x720}"
[ -n "${KEEP:-}" ] || rm -rf "$SHOTS"
[ -z "${PLAY:-}" ] || [ ! -f "$OLD/log.csv" ] || { mkdir -p "$SHOTS"; cp -R "$OLD" "$SHOTS/reference"; }
mkdir -p "$SHOTS"
[ -z "${2:-}" ] || cp "$2" "$SHOTS/input.txt"
[ -z "${SAVE:-}" ] || cp "$SAVE" "$SHOTS/som.sav"
[ -z "${PLAY:-}" ] || { cp "$PLAY" "$SHOTS/play.txt"; RR_EVERY=1; }
docker run --rm --memory=6g -v "$ROOT:/w" -v "$SHOTS:/w/port/shots" -w /w -e RR_SIZE="${RR_SIZE:-1280x720}" -e RR_EVERY="${RR_EVERY:-60}" -e RR_SCALE="${RR_SCALE:-2}" -e RR_MANY="${RR_MANY:-1}" -e RR_TIMES=1 -e RR_RATE="${RR_RATE:-}" -e RR_BOX="${RR_BOX-3}" -e REFERENCE="${REFERENCE:-}" \
  -e UPDATES="$1" -i ct-linux-test:2 bash -s <<'IN'
mkdir -p port/build
cat > port/build/window.c.new <<'C'
#include <stdio.h>
#include <stdlib.h>
#include "host.h"
void host_window_sizes(int *pw, int *ph, float *tw, float *th)
{
    const char *size = getenv("RR_SIZE");
    *pw = 1280, *ph = 720;
    if (size)
        sscanf(size, "%dx%d", pw, ph);
    *tw = (float)*pw, *th = (float)*ph;
}
C
cmp -s port/build/window.c.new port/build/window.c || cp port/build/window.c.new port/build/window.c
exec 8> port/build/linux.lock; flock 8     # two runs at a time: one builds, the other then finds it built
bash port/build-switch.sh --inside linux </dev/null || exit 1
exec 8>&-
export PORT_RESDIR=/w/port/build/data
input=; [ ! -f port/shots/input.txt ] || input="--input port/shots/input.txt"
# A script whose second line is "quick load" goes on after port/plays/new-game.txt. Each program has its own quick save, made once
start() {   # build, folder
  local at=port/build/$1/start-$(cat port/build/$1/play port/plays/new-game.txt | sha1sum | cut -c1-12)
  exec 9> port/build/$1/start.lock; flock 9     # two runs at a time: the second waits for the first one's
  if [ ! -f $at.quick ]; then
    rm -rf port/build/$1/start-* /tmp/start && mkdir -p /tmp/start
    { cat port/plays/new-game.txt; echo; echo 'quick save start'; echo 'wait 2'; } | grep -v '^shot' > /tmp/start/play.txt
    RR_NONE=1 PORT_SAVEDIR=/tmp/start CHECK_SCRIPT=/tmp/start/play.txt CHECK_OUT=/tmp/start timeout 280 port/build/$1/play --headless --updates 200000 </dev/null >/tmp/start/log 2>&1 || tail -3 /tmp/start/log
    cp /tmp/start/start.quick $at.quick
  fi
  exec 9>&-
  mkdir -p port/$2/save; cp $at.quick port/$2/save/quick.sav
}
run() {   # build, folder
  [ ! -f port/shots/som.sav ] || { mkdir -p port/$2/save; cp port/shots/som.sav port/$2/save/; }
  if grep -v '^#' port/shots/play.txt 2>/dev/null | head -2 | grep -q '^quick load'; then start $1 $2; fi
  if [ -f port/shots/play.txt ]; then
    PORT_SAVEDIR=/w/port/$2/save CHECK_SCRIPT=port/shots/play.txt CHECK_OUT=port/$2 timeout 280 port/build/$1/play --headless --updates 200000 </dev/null || echo "$1 ended with $?"
    return
  fi
  PORT_SAVEDIR=/w/port/$2/save timeout 280 port/build/$1/som --headless --updates $UPDATES --shots port/$2 $input </dev/null || echo "$1 ended with $?"
}
if [ -f port/shots/play.txt ]; then       # which pictures the script asks for: without drawing it takes seconds
  RR_NONE=1 RR_ASKED=port/shots/frames run linux shots > port/shots/first.log 2>&1 || tail -3 port/shots/first.log
  export RR_ONLY="$(cat port/shots/frames)"
  rm -rf port/shots/save
fi
run linux shots &
if [ -n "$REFERENCE" ] && [ ! -f port/shots/reference/log.csv ]; then
  # which pictures are drawn is chosen as rr_gl.c does it
  cat > port/build/every.c.new <<'C'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rr.h"
int vulkan_draw(rr_frame *f);
int vulkan_read(uint32_t *argb, int *w, int *h);
static unsigned long long frame_no;
static int seen(void)
{
    const char *only = getenv("RR_ONLY"), *every = getenv("RR_EVERY");
    char number[24];
    snprintf(number, sizeof number, " %llu ", frame_no);
    return only ? strstr(only, number) != NULL : frame_no % (unsigned long long)(every ? atoi(every) : 1) == 0;
}
int rr_draw(rr_frame *f)
{
    size_t p, n = 0;
    frame_no++;
    if (getenv("RR_NONE"))
        f->npasses = 0;
    if (getenv("RR_ONLY") && !seen()) {     /* what later pictures are made of is drawn */
        for (p = 0; p < f->npasses; p++)
            if (f->passes[p].target == RR_TARGET_TEXTURE || f->passes[p].target == RR_TARGET_PICTURE)
                f->passes[n++] = f->passes[p];
        f->npasses = n;
    }
    return vulkan_draw(f);
}
int rr_read(uint32_t *argb, int *w, int *h) { return seen() ? vulkan_read(argb, w, h) : 0; }
C
  cmp -s port/build/every.c.new port/build/every.c || cp port/build/every.c.new port/build/every.c
  bash port/build-switch.sh --inside reference </dev/null || exit 1
  rm -rf port/shots/reference; mkdir -p port/shots/reference
  run reference shots/reference
fi
wait
[ -z "$REFERENCE" ] || python3 - <<'PY'
import glob, numpy, os
def read(p):
    a = open(p, 'rb').read().split(b'\n', 3)
    w, h = map(int, a[1].split())
    return numpy.frombuffer(a[3], numpy.uint8).reshape(h, w, 3).astype(int)
names = sorted(os.path.basename(p) for p in glob.glob('port/shots/*.ppm'))
same = 0
for n in names:
    if not os.path.exists('port/shots/reference/' + n):
        print(n, 'has no reference')
        continue
    d = abs(read('port/shots/' + n) - read('port/shots/reference/' + n)).max(axis=2)
    if d.max() <= 2:
        same += 1
    else:
        print('%s: %.3f%% of the dots differ, by %d at most, %.3f%% by more than 16' % (n, (d > 2).mean() * 100, d.max(), (d > 16).mean() * 100))
print('%d of %d pictures are the same as the reference' % (same, len(names)))
PY
for d in shots; do
  [ -d port/$d ] || continue
  (cd port/$d; for f in *.ppm; do [ -e "$f" ] || continue; pnmtopng "$f" > "${f%.ppm}.png" 2>/dev/null && rm "$f"; done; echo "$d: $(ls *.png 2>/dev/null | wc -l) pictures")
done
IN
[ -z "${PLAY:-}" ] || [ ! -f "$SHOTS/reference/log.csv" ] || [ -d "$OLD" ] || cp -R "$SHOTS/reference" "$OLD"
