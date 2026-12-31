#!/usr/bin/env bash
# Builds the game for the Nintendo Switch: port/build/switch/midge-mallet.nro. None of the game's data is in it: the first
# launch makes that from the player's ROM (setup_switch.c).
# Needs Docker and Python 3, and print.patch applied to secretofmana: bash port/build-switch.sh ["what is new, in one line"]
# port/build/updates is what the Switch is to find at its update address (update_switch.c): the .nro and latest.txt.
# test-linux.sh builds the same sources for Linux through this script (--inside linux, in its own container).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
export APP_NAME='Midge Mallet' APP_ID=midge-mallet APP_VERSION=0.2.3
# update-address.txt in the game's folder goes before this one
export APP_UPDATES=https://github.com/djaysan/midge-mallet/releases/latest/download
export APP_AUTHOR='djaysan (port), Jeffrey Wilbur (game)' APP_CREDIT='SWITCH PORT BY DJAYSAN · NATIVE VERSION BY JEFFREY WILBUR'
export APP_KEEPS='Your saved games stay as they are. A quick save may only open in the version that made it: save the normal way too.'
if [ "${1:-}" != --inside ]; then
  bash "$ROOT/port/build-shaders.sh"
  B="$ROOT/port/build" G="$ROOT/secretofmana/native/som"
  mkdir -p "$B/setup"
  put() { cat > "$1.new"; cmp -s "$1.new" "$1" && rm "$1.new" || mv "$1.new" "$1"; }     # what stays the same is not built again
  printf '#define APP_%s "%s"\n' NAME "$APP_NAME" ID "$APP_ID" VERSION "$APP_VERSION" UPDATES "$APP_UPDATES" KEEPS "$APP_KEEPS" \
    CREDIT "$APP_CREDIT" | put "$B/setup/app.h"
  python3 -B "$G/tools/lists.py" "$B/setup/lists.c.made" && put "$B/setup/lists.c" < "$B/setup/lists.c.made" && rm "$B/setup/lists.c.made"
  # the author's painting of the title, in the program itself (his cmake/pictures.cmake)
  printf '__asm__(".section .rodata\\n.global title_painting\\ntitle_painting: .incbin \\"%s\\"\\n.byte 0\\n.previous\\n");\nextern const unsigned title_painting_bytes;\nconst unsigned title_painting_bytes = %d;\n' \
    secretofmana/native/som/pictures/title.jpg "$(($(wc -c < "$G/pictures/title.jpg")))" | put "$B/setup/title_painting.c"
  [ "${1:-}" != --prepare ] || exit 0       # test-linux.sh
  docker run --rm --memory=6g -v "$ROOT:/w" devkitpro/devkita64:latest bash /w/port/build-switch.sh --inside switch
  U="$B/updates" N="$APP_ID-$APP_VERSION.nro"
  rm -rf "$U" && mkdir -p "$U" && cp "$B/switch/$APP_ID.nro" "$U/$N"
  printf '%s\n%s\n%s\n%s\n%s\n' "$APP_VERSION" "$(($(wc -c < "$U/$N")))" "$(shasum -a 256 "$U/$N" | cut -c1-64)" "$N" "${1:-}" > "$U/latest.txt"
  exit
fi

cd /w
export TARGET=$2 PATH="${DEVKITPRO:-}/devkitA64/bin:${DEVKITPRO:-}/tools/bin:$PATH"
make -s -j6 -f - <<'MK'
OUT := port/build/$(TARGET)
.DEFAULT_GOAL := all
SOM := secretofmana/native/som
GAME := $(SOM)/src
E := nativeshvc/src
game := $(shell find $(GAME) -name '*.c')
engine := $(wildcard $(E)/engine/*.c) $(wildcard $(E)/dsp/*.c) port/rr_gl.c port/build/setup/title_painting.c
CFLAGS := -std=gnu11 -O2 -g1 -Wall -fno-common -fno-strict-aliasing -fno-aggressive-loop-optimizations -ffp-contract=off -MMD -MP \
  -I$(GAME) -Inativeshvc/include -I$(E)/engine -I$(E)/host -I$(E)/render -I$(E)/dsp -Iport

# The first launch: the author's work and converter. Three of the converter's names are the game's too (his setup.cmake)
S := $(SOM)/setup
V := $(SOM)/tools/convert
convert := $(filter-out %/main.c,$(wildcard $(V)/*.c)) port/build/setup/lists.c
setup := $(addprefix $(S)/,setup.c saves.c files.c md5.c) $(convert)
$(setup:%.c=$(OUT)/%.o): CFLAGS += -I$(S) -I$(V) -Iport/build/setup
$(convert:%.c=$(OUT)/%.o): CFLAGS += -Dput8=convert_put8 -Dput16=convert_put16 -Dput_bytes=convert_put_bytes
$(OUT)/$(GAME)/system/main.o: CFLAGS += -I$(S)

# a test has no window, and without one the game keeps to 4:3: test-linux.sh gives it one of RR_SIZE (port/build/window.c)
ifneq ($(TARGET),switch)
engine += port/build/window.c
$(OUT)/$(E)/host/null/host_null.o: CFLAGS += -Dhost_window_sizes=null_window_sizes
endif

ifeq ($(TARGET),switch)
PRE := aarch64-none-elf-
ARCH := -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE
CFLAGS += $(ARCH) -D__SWITCH__ -isystem $(DEVKITPRO)/libnx/include -isystem $(DEVKITPRO)/portlibs/switch/include
engine += port/host_switch.c port/setup_switch.c port/update_switch.c port/pages_switch.c $(setup)
port := $(patsubst %.c,$(OUT)/%.o,$(wildcard port/*.c))
$(port): CFLAGS += -I$(S) -Iport/build/setup -I$(DEVKITPRO)/portlibs/switch/include/freetype2
$(OUT)/port/pages_switch.o: $(wildcard port/fonts/*.ttf)
$(OUT)/$(S)/files.o: CFLAGS += -Dlstat=stat
# main() begins with the Switch's own part of the first launch (host_switch.c)
$(OUT)/$(GAME)/system/main.o: CFLAGS += -DSOM_SETUP -Dsetup_first_launch=switch_first_launch
LIBS := -specs=$(DEVKITPRO)/libnx/switch.specs $(ARCH) -L$(DEVKITPRO)/portlibs/switch/lib -L$(DEVKITPRO)/libnx/lib \
  -lcurl -lfreetype -lharfbuzz -lfreetype -lbz2 -lpng16 -lz -lEGL -lglapi -ldrm_nouveau -lnx -lstdc++ -lm
all: $(OUT)/$(APP_ID).nro
else ifeq ($(TARGET),reference)
# the engine's own Vulkan renderer, to compare with
engine := $(filter-out port/rr_gl.c,$(engine)) $(E)/render/vulkan/rr_vulkan.c port/build/every.c $(E)/host/null/host_null.c \
  $(E)/host/posix/host_posix.c $(E)/host/posix/net_posix.c
CFLAGS += -D_GNU_SOURCE
LIBS := -lm -lpthread -ldl
all: $(OUT)/som $(OUT)/play
$(OUT)/$(E)/render/vulkan/rr_vulkan.o: CFLAGS += -Drr_draw=vulkan_draw -Drr_read=vulkan_read
else
engine += $(E)/host/null/host_null.c $(E)/host/posix/host_posix.c $(E)/host/posix/net_posix.c
CFLAGS += -D_GNU_SOURCE
LIBS := -lEGL -lm -lpthread -ldl
all: $(OUT)/som $(OUT)/play
endif

objects := $(patsubst %.c,$(OUT)/%.o,$(game) $(engine))
$(objects): port/build-switch.sh             # with other options they are other objects

# devkitA64's GCC 15 crashes when a number of types.h's u16le and the like is handed to a function: only with may_alias, which
# -fno-strict-aliasing makes needless. (Their aligned(1) has to stay: the records of the game's data go by it)
$(patsubst %.c,$(OUT)/%.o,$(game)): CFLAGS += -Dmay_alias=
# rr_gl.c has no television filter: the menu's choice in its place is the text boxes' style (print.patch, text_box_style)
ifneq ($(TARGET),reference)
$(OUT)/$(GAME)/system/settings.o: CFLAGS += -Dnshvc_display_filter=text_box_style
endif

# the port menu shows the version (print.patch)
$(OUT)/$(GAME)/pause/panel.o: CFLAGS += -DPORT_VERSION='"$(APP_VERSION)"'

$(OUT)/%.o: %.c
	@mkdir -p $(@D)
	$(PRE)gcc $(CFLAGS) -c $< -o $@

$(OUT)/som $(OUT)/$(APP_ID).elf: $(objects)
	$(PRE)gcc $^ $(LIBS) -o $@

# the author's check: a script of buttons in the place of the controllers (native/checks/play.h, test-linux.sh PLAY=)
checks := $(patsubst %,$(OUT)/secretofmana/native/checks/%.o,port play)
$(OUT)/play: $(filter-out %/input/controls.o,$(objects)) $(checks)
	gcc $^ $(LIBS) -o $@

$(OUT)/$(APP_ID).nro: $(OUT)/$(APP_ID).elf port/icon.jpg
	nacptool --create "$$APP_NAME" "$$APP_AUTHOR" "$$APP_VERSION" $(OUT)/$(APP_ID).nacp
	elf2nro $< $@ --icon=port/icon.jpg --nacp=$(OUT)/$(APP_ID).nacp
	@ls -la $@
-include $(objects:.o=.d) $(checks:.o=.d)
MK
