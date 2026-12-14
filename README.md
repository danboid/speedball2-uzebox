# Speedball 2 for the Uzebox

A port of Speedball 2: Brutal Deluxe (The Bitmap Brothers, 1990) to the Uzebox with 128 KB of SPI RAM,
by Dan MacDonald, based upon Kroah's C# remake "Speedball 2 - WIP 02". It uses video mode 748 and
[KungFUze's](https://github.com/danboid/kungfuze) sprite blitter.

<img src="Speedball_2_Uzebox.png" alt="Uzebox SB2 screenshot" />

- **The match engine** (`src/match.c`) is a C port of the C# remake, itself a translation of the Atari
  ST game's 68000 code. Its functions keep the original's addresses as names (`sub_EB7A` ...).
- **The graphics and data** come from your own copy of the Atari ST disk image at build time. The
  **sound effects** come from the Amiga game's own samples, read from the remake's
  `Resources/Amiga.dmp` (a memory dump of the Amiga game during a match).

## The game

You (Brutal Deluxe, blue) play the computer (red), any of the other 15 teams, or a second player.
Left idle for 20 seconds, the title screen runs a computer-vs-computer demo match with 20-second
halves.

- **The match:** two 90-second halves, ends swapped at half time. After the final whistle the
  players walk back to their places and the result screen shows.
- **Two players,** as in the original: player 1 (joypad 1) is Brutal Deluxe, player 2 (joypad 2) the
  team chosen on the title. Every attribute of both teams is 170, the reverse-joystick token is in
  play, and each team can earn up to 2000 credits.
- **The full AI** for all 18 players by position: goalies, defence, midfield and attack, passing,
  shooting and tackling. The input players are chosen by distance to the ball.
- **Tackles, falls and health.** An injury brings on the medics, the player is carried off and a
  substitute comes on.
- **Scoring:** goals (10), wall stars (2 each, 10 more for a full row), bounce domes (2),
  electrobounces, the score multiplier ramps and the warp gates.
- **Tokens:** freeze, reduce, increase, manic, slow, grab ball, transport, goal door, shield, full
  energy, zap. Also equipment pickups and coins.
- **The kick-off:** the launcher deck rises, the ball pops up, and the players jump for it.
- **Sound effects** from the Amiga version, "ICE CREAM!" at half time included.

**Not included**
I'm not sure we can fit any of these in 128 KB SPI RAM without making it a multi load game.
128 KB SPI RAM is fully used already.

- The intro
- Music (part of the intro)
- League, cup and the management screens.
- Goal replays and fast forward, which the C# remake lacks too.
- The launcher deck shows only 3 of its 10 frames.
- Start pauses, but nothing on screen says so.

**Controls:**

| Button | Action |
|---|---|
| D-pad | Run |
| A, B, X or Y | Throw (hold for a high throw), tackle, or jump for a high ball |
| Start | Pause (either player, in a two-player game); on the title, start the match |
| Up / Down on the title | 1 or 2 players |
| Left / Right on the title | Choose the opponents (player 2's team) |

As in the original, you control the player of your team nearest the ball while he is in the
original's 320 × 184 view. Off it, the computer runs him.

## Building

**You need:**
- avr-gcc and avr-libc.
- The Uzebox repository, with `tools/packrom` built.
- Python 3 with NumPy, SciPy and Pillow.
- The ST disk image of Speedball 2.
- For the sound, `Amiga.dmp` which is included in [Speedball 2 - WIP 02.zip](http://bringerp.free.fr/RE/Files/Speedball%202%20-%20WIP%2002.zip)

The C# remake's zip has both game files in its `Resources/` folder: the disk image is `Speedball 2 -
Brutal Deluxe (1990)(Bitmap Brothers)[!] - Track 00 filled.st`, and the dump is `Amiga.dmp`. Copy
them into this folder as `speedball2.st` and `Amiga.dmp`, then:

```sh
make assets                      # once: the graphics, data and sounds
make UZEBOX=/path/to/uzebox      # -> _bin_/sb2748.uze
```

`DISK=` and `AMIGA=` give other paths. With no `Amiga.dmp`, the game builds silent.

Copy `_bin_/sb2748.uze` to the SD card and keep the name `SB2748.UZE`: the game's data is packed
inside it (as in KungFUze), and the game loads the data from its own file. If you rename the .uze,
the game falls back to a separate `SB2.DAT`, which `make dat` writes.

| Option | Effect |
|---|---|
| `SCALE=half` (make assets) | Half size in both directions. The default, `aspect`, is x 3/8, y 3/4: the ST's proportions on Mode 748's wide pixels. |
| `SHEETS=dir` (make assets) | Build with your own touched-up sprite sheets (below). |
| `LINES=n` | Display height. The default is 160; 168 gives a taller view but more flicker. |
| `FLASH_TOP=0xF000` (make assets), then `make STATS=1` | Test build with timing statistics. The pitch tiles end at 0xF000, past the bootloader limit some boards have, so it's for the emulator only. |

## Choosing the sounds

`sounds/sounds.txt` says which sound plays for each game event, and at what level, on which of the
two voices and with what priority. Edit it and run `make assets` again. A source is one of:

- `sound:N`: the Amiga game's sound number N (0-55), as its sound driver plays it (the samples,
  pitches, volumes and channels of its script). `sound:N@S` cuts it to S seconds, and `sound:A+B`
  plays two sounds one after the other.
- `amiga:N`: entry N of the Amiga game's sample table, raw.
- Any WAV file, or `-` for none.

```sh
python3 tools/sb2_sound.py --amiga Amiga.dmp --sounds snd/    # every sound number as soundNN.wav
python3 tools/sb2_sound.py --amiga Amiga.dmp --wav sfx/       # every raw sample as sfxNN.wav
```

**Where the mapping comes from:**
- Most events were identified by ear by myself.
- The rest come from the Amiga game's code. It plays a sound by number (its routine at 0x13AA8 in the
  dump), and each of its 99 calls was matched to the ST code that the match engine follows.
- Events marked "(?)" are less sure.

**Some events worth knowing about:**
- A goal plays the ball's metallic hit on the goal (sound 4), then the horn (sound 44). The Amiga
  game follows them with "Replay", which is left out because this port has no replays.
- The electrobounce has a synthesised buzz (`sounds/electro.wav`, made by `tools/make_buzz.py`).

**Space:** everything must fit in about 18 KB of SPI RAM, so the long sounds are cut and some
events share one. The build says how many bytes over you are.

## Touching up the sprites

`make assets` writes the scaled frames to `build/sheets/players.png`, `bigball.png` and
`entities.png`.

- **Format:** indexed PNGs in the match palette. Index 0 is transparent, and magenta gutters
  separate the frames.
- **Editing:** copy the sheets and edit them in any indexed-colour editor, keeping the layout. Then
  run `make assets SHEETS=yourdir`. Unedited sheets rebuild to identical data.
- **Colours:** the players are drawn in the red team's colours; the blue team is made from them at
  build time.
- **The automatic scaling** (`tools/sb2_scale.py`) gives each output pixel its box's majority colour,
  with a few weightings:
  - the team colours count 3×, and the brightest colour 2×;
  - a box on the silhouette's edge keeps the outline colour;
  - a box is opaque when 3/8 of it is.

## How it fits

| | |
|---|---|
| Flash: program | 38.7 KB, 80 bytes free |
| Flash: the blitter's mask table | 256 bytes at 0x9B00, just below the pitch tiles |
| Flash: pitch tiles, font, palette | 17.0 KB at 0x9C00-0xDFF0: 499 tiles in two 256-tile windows. They stay below 0xE000, as in KungFUze, because writing above it corrupted an Omega's bootloader. |
| SPI RAM | 128 KB, almost all used: the map, text pages, map patches, 130 player and medic frames (× 2 colours × 2 parities), the big ball, 68 small sprites and their span records, the match's rarely read tables and texts, the player data that changes rarely, and 17.9 KB of sound |
| SRAM | 47 RAM tiles for the sprites at 160 lines; the sound's page at 0x0E00 (a 128-byte sample queue, the two voices and the kernel's 16-colour palette); the palette buffer at 0x0F00; the render stack at 0x1000; the main stack at 0x1010-0x10FF (240 bytes, at most 208 used in the tests) |

**Where the room came from:**
- **The kernel's sprite engine is compiled out** (3 KB). KungFUze's blitter draws instead, without
  its mask and flat-fill tables.
- **No kernel sound engine.** `src/snd.s` provides the per-line `update_sound` on the inline mixer's
  cycle contract, as KungFUze does. The mixer is KungFUze's 2-voice, 2-bit ADPCM one. Each sample
  plays for two scanlines (7867 Hz, close to the Amiga's 8287 Hz), which halves the sample data and
  the mixing time.
- **SPI RAM holds what is read rarely:**
  - the texts;
  - the ST tables (teams, names, AI targets, multiplier ramps, initial records);
  - the animation lists;
  - the players' attributes, except their positions. Those are read most, so they stay in SRAM at
    3 bits each.
- **Player records are cut to 24 bytes in SRAM.** The opponent distances are one shared 9 × 9 table.
- **Fixed objects are part of the pitch map:** the launcher deck, bounce domes, electrobounces, wall
  stars and multiplier lights. They are tile changes stored in SPI RAM, so they cost tiles, not
  sprites.
- **The kernel's screen fader is compiled out** (`NO_FADER`).
- **No 32-bit division in the drawing.**

The match updates 25 times a second, as in the original: 5 of every 12 frames.

**Flicker:** the RAM tiles can't hold every sprite in a crowd, so each frame chooses which sprites to
draw:

1. **First** come the ball, the two input players, their markers, the ball's holder, the big ball and
   the medics.
2. **Then** come the sprites left out last frame, then the rest, from a starting point that moves
   every frame. So in a crowd each sprite is drawn at least every other frame.
3. **Each sprite is charged only for the screen cells not already covered** by an earlier choice,
   because the blitter shares a cell between overlapping sprites.

In a 6000-frame computer match in cuzebox-ex (`STATS=1`), a frame leaves out 26.5% of the sprites on
the screen, against 42.5% in milestone 1.

**The sound queue** holds 120 samples (240 lines). It is topped up at the start of each frame, after
the sprites, and just before the display.

## Tests (cuzebox-ex)

`tools/play_test.py` runs the game headless through cuzebox-ex's API:

```sh
python3 tools/play_test.py --demo 20 --frames 3000 --trace 300 --shots 600,1200
python3 tools/play_test.py --script "start*3;*200;up*300:b/30" --shots 400
```

- `--demo N` starts a computer match with N-second halves.
- `--script` drives the joypads (`2up`, `2b` ... for joypad 2).
- `--audio file.wav` records the sound output during `--frames`.
- Screenshots go to `build/shots/`.
- `STATS=1` builds also report CPU time, RAM tiles and skipped sprites.

## Credits

- Speedball 2: Brutal Deluxe: The Bitmap Brothers (1990).
- "Speedball 2 - WIP 02": Kroah's C# remake, whose engine this port follows.
- Uzebox port by Dan MacDonald with coding assistance from Claude Opus 5.5
- `src/kfb.s`, `src/kfs.s` and their platform code: KungFUze, the Uzebox port of Kung-Fu Master.
  `src/snd.s` and `src/snd_mix.s` are adapted from its `kfm_sound.s` and `kfm_mix2.s`.
- The 2-bit ADPCM codec and its encoder (`third_party/kfa_mixer`): the KungFuMasterAudio mixer, after
  Lee Weber's `dconvert`. It is GPL version 3 or later, as is `src/snd.c`.
- The sound effects: the Amiga version of Speedball 2. The electrobounce buzz is synthesised.
