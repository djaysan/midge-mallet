<p align="center"><img src="images/cover.png" alt="Midge Mallet: a large wooden mallet with gold bands in a sunlit forest" width="256"></p>

# Midge Mallet

**Secret of Mana, the 1993 SNES original, running natively on Switch, in widescreen.**

This is a native Nintendo Switch port of *Secret of Mana*. It is built on [Jeffrey Wilbur's complete decompilation](https://github.com/jeff-strutb/secretofmana), which rebuilds the original cartridge byte for byte, and on the same author's native engine, [nativeshvc](https://github.com/jeff-strutb/nativeshvc). There is no emulator in it.

No game data is included. You need your own copy of the American cartridge.

> **Beta.** So far it has been tested on one Switch, in handheld mode, with the American ROM, and I have not finished the game with it yet. Docked mode, the other languages and two or three controllers are built in but have not been tested. Please [report](https://github.com/djaysan/midge-mallet/issues) what you find.

## What you get

- The whole SNES game as native code, with its own art and music taken from your ROM.
- 16:9 widescreen: you see more of the world, nothing is stretched.
- 60 fps in handheld mode, the flights over the world included.
- Four looks for the text boxes, which you can switch while you play: Night, Mana, Glass and the original one.
- Up to three players, each with a controller.
- A quick save anywhere, beside the normal saves.
- New Game +, a second way to play with changes to combat, magic and balance, [all listed here](https://github.com/jeff-strutb/secretofmana/blob/main/docs/som/native/PLUS.md). The original game is there as it was.
- Bugs of the original fixed, and what the American version had censored put back, [each one documented](https://github.com/jeff-strutb/secretofmana/blob/main/docs/som/native/DEPARTURES.md).
- Japanese, French and German, if you have those cartridges too.
- Updates on the console: when there is a new version, the game asks at its next start.

Not in the Switch version: playing over the network and the CRT filter.

## Install

You need a Switch that runs homebrew, and a ROM you made from your own cartridge.

1. Download `midge-mallet-<version>.nro` from the [latest release](https://github.com/djaysan/midge-mallet/releases/latest), rename it to `midge-mallet.nro` and copy it to `/switch/midge-mallet/` on the SD card.
2. Put the ROM in the same folder, or anywhere in `/roms`. Its name does not matter:

   | ROM (.sfc or .smc, unzipped) | | MD5 |
   |---|---|---|
   | Secret of Mana (USA) | needed | `10a894199a9adc50ff88815fd9853e19` |
   | Seiken Densetsu 2 (Japan) | adds Japanese, and the pictures the American version changed | `0836745a2275bad48e0f98a7925fe4a2` |
   | Secret of Mana (France) (Rev 1) | adds French | `5e1602019d4e337b9c6a714a6224ba1d` |
   | Secret of Mana (Germany) | adds German | `b57303407986c0d28f2d78f931efc59c` |

3. Open the Homebrew Menu with full memory (hold **R** while you start any installed game) and start Midge Mallet.

The first start makes the game's data from your ROM. That takes a few seconds and happens once. After that the ROM can leave the card. To add a language later, copy its ROM to the card and choose **Add Language** in the port menu, on the title screen.

## Controls

The buttons are where they were on the Super NES.

| Button | |
|---|---|
| B | attack, talk, confirm |
| A | run |
| Y | ring menu, back |
| X | ring menu of a companion |
| L, R | walk without turning, previous and next in the menus |
| ZL | next hero (Select) |
| ZR | join or leave as another player, map while flying (Start) |
| Minus or Plus | port menu: quick save, text boxes, language, buttons |
| Both sticks pressed | show or hide the frame rate |

You can change the buttons in the port menu. Touch works there too.

## Saves and updates

Everything is in `/switch/midge-mallet/`: your saves in `save`, the game's data in `data`, and `log.txt`, which helps when you report a problem.

About ten seconds into a game, it asks GitHub once whether there is a newer version. Nothing is downloaded until you press Update, what arrives is checked, and the version before it stays on the card as `midge-mallet.nro.old`. To turn the check off, put a text file named `update-address.txt` with the word `off` in that folder.

The port menu shows which version you have. A quick save may only open in the version that made it. Make a normal save before you update.

## Build it yourself

You need Docker, Git and Python 3.

```sh
./get-sources.sh              # the decompilation and the engine, at the versions this port uses
bash port/build-switch.sh     # makes port/build/switch/midge-mallet.nro
```

No ROM is needed to build it. The port itself is in `port/`: the renderer on OpenGL (`rr_gl.c`), the console's side (`host_switch.c`), the first start (`setup_switch.c`), the updater (`update_switch.c`), the pages (`pages_switch.c`) and the few changes to the game (`print.patch`).

## Credits and licence

- [Jeffrey Wilbur](https://github.com/jeff-strutb): the decompilation, the native game and the engine. Without that work there would be no port.
- [Secret of Mana, Turbo](https://www.romhacking.net/forum/index.php?topic=27890.0): the hack that inspired much of New Game +.
- [djaysan](https://github.com/djaysan): the Switch port and the cover.
- [devkitPro](https://devkitpro.org) and the Mesa and libnx developers: the tools and the graphics driver.

The port is under the [GNU AGPL 3.0](LICENSE), like the engine. See [NOTICE](NOTICE) for the rest.

*Secret of Mana* and its characters, code, art and music belong to Square Enix and their other rights holders. This is an unofficial fan project, not made, supported or endorsed by them, by Nintendo or by Jeffrey Wilbur. If you want an official version for the Switch, Square Enix sells it in *Collection of Mana*. Please do not ask for ROMs or share them here, and report problems of this port here, not to the decompilation.

More 3DS, DS and handheld projects and guides on [RetroModLab](https://www.retromodlab.com).
