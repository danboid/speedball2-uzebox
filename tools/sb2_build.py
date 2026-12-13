#!/usr/bin/env python3
"""Build Speedball 2 for the Uzebox (Mode 748) from the user's own Atari ST disk image.

    python3 tools/sb2_build.py --disk speedball2.st [--scale aspect|half] [--rom-base 0x7000] [--sheets DIR]

Outputs (derived from the disk image: never commit or distribute them):
  gen/sb2_rom.c / .h   one flash blob (section .kfmrom at --rom-base): palette, pitch tiles in 256-tile
                       windows, font tiles, mask and flat-fill tables; layout constants
  gen/sb2_data.c / .h  the match's data from the ST's memory: animation lists (re-encoded as bytes),
                       per-direction list tables, velocities, AI tables, sprite origins, teams,
                       the initial entity and player records
  build/SB2.DAT        SPI RAM image: pitch map, text pages, map patches, sprite streams and records
  build/sheets/*.png   the scaled sprite frames (tools/sb2_sheet.py round-trips them)
  build/preview_*.png  for checking

Scales (ST pixels -> Uzebox pixels): aspect (x 3/8, y 3/4: the ST's proportions on Mode 748's 1.5:1
pixels) or half (1/2 x 1/2).

Sprite sets (each frame has a fixed-size record in SPI RAM bank 0: header, then its spans for the 8
vertical phases; the header gives each colour's stream):
  PL  players bank frames 0-129 (players, medics), red (ST colour 15, bank 0) and blue (15 -> 13, bank 1)
  BB  players bank frames 130-134 (the launcher's big ball)
  EN  entities bank frames 0-34 and 55-87 (ball, indicators, tokens, coins, equipment)
Objects that never move (launcher deck, bounce domes, electrobounces, wall stars, score multiplier
lights) are drawn into the pitch map: each state is a list of tile changes (a "patch").
"""
import argparse, collections, struct
from fractions import Fraction as F
from pathlib import Path
import numpy as np

import sb2_st, sb2_scale, sb2_font

FLASH_TOP = 0xE000
SCALES = {'aspect': (F(3, 8), F(3, 4)), 'half': (F(1, 2), F(1, 2))}
TEAM2_FROM, TEAM2_TO = 15, 13            # blue = colour 15 drawn as 13 (SpriteManager)
OPAQUE_BLACK = 9                         # opaque sprites' colour 0 (sprite nybble 0 is transparent)
HDR = 12                                 # record header bytes


def g332(rgb):
    r, g, b = rgb
    return (round(r * 7 / 255)) | (round(g * 7 / 255) << 3) | (round(b * 3 / 255) << 6)


def pack4(px):
    px = np.asarray(px, np.uint8)
    return bytes(((px[:, 0::2] << 4) | px[:, 1::2]).ravel().tolist())


def c_bytes(name, data, attrs=''):
    lines = ['  ' + ','.join('0x%02X' % b for b in data[i:i + 16]) + ',' for i in range(0, len(data), 16)]
    return 'const unsigned char %s[%d] %s = {\n%s\n};\n' % (name, len(data), attrs, '\n'.join(lines))


def bands_for(rows_sets, limit=256):
    bands, cur, curset = [], [], set()
    for r, s in rows_sets:
        if len(curset | s) > limit and cur:
            bands.append((cur, curset))
            cur, curset = [], set()
        cur.append(r)
        curset |= s
    bands.append((cur, curset))
    return bands


def streams_and_spans(canvas, nbmax):
    """a scaled frame (anchor: its top left) -> (stream parity 0, stream parity 1, top, rows, spans)"""
    ys = np.nonzero(canvas.any(1))[0]
    if len(ys) == 0:
        return b'', b'', 0, 0, bytes(8 * (1 + 2 * nbmax))
    top, bot = int(ys[0]), int(ys[-1])
    c = canvas[top:bot + 1]
    out = []
    for P in (0, 1):
        px = np.zeros((c.shape[0], c.shape[1] + P + 1), np.uint8)
        px[:, P:P + c.shape[1]] = c
        if px.shape[1] & 1:
            px = px[:, :-1]
        by = (px[:, 0::2] << 4) | px[:, 1::2]
        st = []
        for r in range(by.shape[0]):
            nz = np.nonzero(by[r])[0]
            if len(nz) == 0:
                st += [0, 0]
                continue
            a0, a1 = int(nz[0]), int(nz[-1])
            st += [a0, a1 - a0 + 1] + by[r, a0:a1 + 1].tolist()
        out.append(bytes(st))
    n = bot - top + 1
    spans = b''
    for ph in range(8):
        nb = (ph + n - 1) // 8 + 1
        assert nb <= nbmax, (nb, nbmax)
        bands = [[127, -128] for _ in range(nb)]
        for y in range(n):
            xs = np.nonzero(c[y])[0]
            if len(xs):
                b = (ph + y) // 8
                bands[b][0] = min(bands[b][0], int(xs[0]))
                bands[b][1] = max(bands[b][1], int(xs[-1]))
        blk = [nb] + [v & 0xFF for b in bands for v in b]
        spans += bytes(blk + [0] * (1 + 2 * nbmax - len(blk)))
    return out[0], out[1], top, n, spans


class Spi:
    def __init__(self):
        self.bank = [bytearray(0x10000), bytearray(0x10000)]
        self.used = [0, 0]

    def put(self, bank, data, align=1):
        a = (self.used[bank] + align - 1) // align * align
        if a + len(data) > 0x10000:
            raise SystemExit('SPI RAM bank %d full (%d + %d bytes)' % (bank, a, len(data)))
        self.bank[bank][a:a + len(data)] = data
        self.used[bank] = a + len(data)
        return a

    def reserve(self, bank, n, align=1):
        return self.put(bank, bytes(n), align)


BALLD_N, ORIGIN_LO = 107, 48

MSGS = [('TITLE1', '      SPEEDBALL 2'), ('TITLE2', '     BRUTAL DELUXE'),
        ('BITMAP', 'THE BITMAP BROTHERS 1990'), ('PORT1', '     UZEBOX PORT BY'), ('PORT2', '     DAN MACDONALD'),
        ('PORT3', '  BASED UPON KROAH\'S C#'), ('PORT4', '        REMAKE'),
        ('ONEP', '  1 PLAYER EXHIBITION'), ('TWOP', '  2 PLAYER EXHIBITION'),
        ('VS', '       VS'), ('KEYS1', ' UP DOWN: 1 OR 2 PLAYERS'), ('KEYS2', ' LEFT RIGHT: OPPONENTS'),
        ('START', '     PRESS START'), ('OVER', '       MATCH OVER'), ('WIN', '        WIN'),
        ('DRAW', '      A DRAW'),
        # the HUD's (16 characters, centred between the scores)
        ('H_HALF', '   HALF TIME'), ('H_OVER', '   MATCH OVER'), ('H_OWN', '    OWN GOAL'),
        ('H_GOAL', '      GOAL'), ('H_READY', '   GET READY'), ('H_HURT', ' HURT')]

# ------------------------------------------------------------------------------------- the match's data
OPS_DIRECT = [0x54C6, 0x5528, 0x554C, 0x5588, 0x55BE, 0x561E, 0x5660, 0x56B0, 0x56C8, 0x5B72, 0x5B76,
              0x5DA6, 0x5DAA, 0x5DAE, 0x5DB6, 0x5DBE, 0x5DDC, 0x5E1E]
OPS_TABLES = [0x5E26, 0x5E46, 0x5E66, 0x5E86, 0x5EA6, 0x5EC6, 0x5EE6, 0x5F06, 0x5F26, 0x5F46, 0x5F66, 0x5F86,
              0x5FA6, 0x5FC6, 0x5FE6, 0x6006, 0x6026, 0x6046, 0x6066]
TERM = {0xFFFF: 0xFF, 0xFFFE: 0xFE, 0xFFFD: 0xFD, 0xFFFC: 0xFC, 0xFFFB: 0xFB}
THINKS = {0xF344: 0, 0xEB7A: 1, 0xEC0C: 2, 0xED56: 3, 0xF078: 4, 0xF212: 5, 0xF290: 6, 0xF2E2: 7, 0xF334: 8,
          0xF33C: 9, 0x0000: 0, 0xFC3C: 0, 0xFC9C: 0, 0xFD92: 0}
ENTS = [('BALL', 0x4812), ('DECK', 0x483A), ('HILAUNCH', 0x4862), ('COIN1', 0x488A), ('COIN2', 0x48B2),
        ('COIN3', 0x48DA), ('COIN4', 0x4902), ('TOKEN1', 0x492A), ('TOKEN2', 0x4952), ('EQUIP', 0x497A),
        ('DOMET', 0x4B0A), ('DOMEB', 0x4B34), ('MEDIC1', 0x53B6), ('MEDIC2', 0x53DE), ('CENTRE', 0x5406)]


def build_data(st, gen):
    # animation lists: every list the code reaches, re-encoded as bytes (sprite index; FB-FF end codes)
    starts = list(OPS_DIRECT)
    for t in OPS_TABLES:
        for d in range(8):
            p = st.l(t + 4 * d) & 0xFFFFFF
            if p:
                starts.append(p)
    # A list that is the tail of another shares its bytes: a list loops back to its own start
    # (the entity's list offset), so sharing does not change what plays.
    lists = {}
    for p in set(starts):
        b, i = bytearray(), 0
        while True:
            v = st.w(p + 2 * i)
            if v >= 0xFFF0:
                b.append(TERM[v])
                break
            assert v < 0xFB
            b.append(v)
            i += 1
        lists[p] = bytes(b)
    pool, where = bytearray(), {}
    for p in sorted(lists, key=lambda q: -len(lists[q])):         # longest first: shorter ones are tails
        b = lists[p]
        k = pool.find(b)                     # (only its last byte is an end code: any match is a tail)
        if k < 0:
            k = len(pool)
            pool += b
        where[p] = k
    tables = []
    for t in OPS_TABLES:
        tables.append([where[st.l(t + 4 * d) & 0xFFFFFF] if st.l(t + 4 * d) & 0xFFFFFF else 0xFFFF for d in range(8)])
    vel = [[(st.ws(0x6096 + 32 * v + 4 * d), st.ws(0x6096 + 32 * v + 4 * d + 2)) for d in range(8)] for v in range(9)]
    h = ['/* Generated by tools/sb2_build.py from the user\'s disk image. */', '#ifndef SB2_DATA_H', '#define SB2_DATA_H']
    for p in OPS_DIRECT:
        h.append('#define OPS_%04X %d' % (p, where[p]))
    for i, t in enumerate(OPS_TABLES):
        h.append('#define OPT_%04X %d' % (t, i))
    h += ['#define THINK_RTS 0', '#define THINK_EB7A 1', '#define THINK_EC0C 2', '#define THINK_ED56 3',
          '#define THINK_F078 4', '#define THINK_F212 5', '#define THINK_F290 6', '#define THINK_F2E2 7',
          '#define THINK_F334 8', '#define THINK_F33C 9']
    for i, (n, _) in enumerate(ENTS):
        h.append('#define E_%s %d' % (n, i))
    h.append('#define N_ENTS %d' % len(ENTS))
    c = ['/* Generated by tools/sb2_build.py from the user\'s disk image. Do not distribute. */',
         '#include <avr/pgmspace.h>', '#include "sb2_data.h"']
    c.append('const unsigned int sb2_optab[%d][8] PROGMEM = {%s};' % (len(tables), ','.join(
        '{%s}' % ','.join(map(str, t)) for t in tables)))
    c.append('const signed char sb2_vel[9][8][2] PROGMEM = {%s};' % ','.join(
        '{%s}' % ','.join('{%d,%d}' % xy for xy in row) for row in vel))
    small = {'sb2_dirbits': [st.bs(0x4BC + i) for i in range(16)],
             'sb2_bonus532': [st.b(0x532 + i) for i in range(16)],
             'sb2_bonus542': [st.b(0x542 + i) for i in range(16)],
             'sb2_bonus562': [st.b(0x562 + i) for i in range(16)],
             'sb2_malus': [st.b(0x582 + i) for i in range(8)],
             'sb2_mirx': [st.b(0x6086 + i) for i in range(8)],
             'sb2_miry': [st.b(0x608E + i) for i in range(8)],
             'sb2_goalblk': [st.b(0xD714 + i) for i in range(16)],
             'sb2_equipattr': [st.b(0x2FC5 + i) for i in range(8)],
             # per player sprite (0-119): the ball's offset when held (0 from BALLD_N on) and the
             # sprite's origin (0 below ORIGIN_LO); match.c gives 0 outside the stored range
             'sb2_balldelta': [st.bs(0x2AA2 + i) for i in range(2 * BALLD_N)],
             'sb2_origin': [st.bs(0x2B8C + i) for i in range(2 * ORIGIN_LO, 2 * 120)]}
    assert not any(st.bs(0x2AA2 + i) for i in range(2 * BALLD_N, 2 * 120)), 'ball offsets past BALLD_N'
    assert not any(st.bs(0x2B8C + i) for i in range(2 * ORIGIN_LO)), 'origins below ORIGIN_LO'
    h.append('#define BALLD_N %d' % BALLD_N)
    h.append('#define ORIGIN_LO %d' % ORIGIN_LO)
    for name, vals in small.items():
        c.append('const signed char %s[%d] PROGMEM = {%s};' % (name, len(vals), ','.join(map(str, vals))))
        h.append('extern const signed char %s[%d];' % (name, len(vals)))
    # zones and launch positions (flash: read in every update): x1, x2, y1, y2, launch x, launch y
    zones = []
    for base in (0x4BB2, 0x4FB4):
        for i in range(9):
            b = base + i * 0x72 + 0x28
            zones.append((st.w(b + 14), st.w(b + 16), st.w(b + 18), st.w(b + 20), st.w(b + 6), st.w(b + 8)))
    c.append('const int sb2_zone[18][6] PROGMEM = {%s};' % ','.join('{%s}' % ','.join(map(str, z)) for z in zones))
    # the rest, read rarely, goes to SPI RAM (bank 1): returned as a blob with its offsets
    d = bytearray()
    offs = {}

    def add(name, data):
        offs[name] = len(d)
        d.extend(data)
    names_s, names_f, groups = [], [], []
    for i in range(16):
        a = 0x63D4 + i * 0x40
        fn = st.text_ascii(st.text(st.l(a) & 0xFFFFFF)).strip()
        sn = st.text_ascii(st.text(st.l(a + 4) & 0xFFFFFF)).strip()
        names_f.append(fn[:16].ljust(16))
        names_s.append(sn[:10].ljust(10))
        groups.append(bytes(st.b(a + 26 + 8 * g + k) for g in range(4) for k in range(8)))
    add('TEAM_SHORT', ''.join(names_s).encode())
    add('TEAM_FULL', ''.join(names_f).encode())
    add('TEAM_GROUPS', b''.join(groups))
    add('POSNAME', bytes(st.d[sb2_st.ram2disk(0xFA2):sb2_st.ram2disk(0xFA2) + 90]))
    add('ATTR0', bytes(st.b(base + 11 * i + k) for base in (0x40A6, 0x412A) for i in range(12) for k in range(3)))

    def ent_rec(a):            # the C ent_t, 16 bytes, little-endian
        ops = st.l(a + 12) & 0xFFFF
        return struct.pack('<HhhbbBBBBBbbB', where.get(ops, 0xFFFF), st.ws(a + 20), st.ws(a + 22), st.ws(a + 24),
                           st.ws(a + 26), st.w(a + 28), st.b(a + 30), st.b(a + 31), st.w(a + 32), st.b(a + 34),
                           st.bs(a + 36), st.bs(a + 38), THINKS[st.l(a + 8) & 0xFFFF])
    add('ENT0', b''.join(ent_rec(a) for _, a in ENTS))
    pls, pattr = b'', b''
    for base, abase in ((0x4BB2, 0x40A6), (0x4FB4, 0x412A)):
        for i in range(9):
            a = base + i * 0x72
            pls += ent_rec(a)
            pattr += bytes([((st.l(a + 0x28 + 2 + 4 + 4 + 4 + 8 + 7 + 11 + 8 + 4) & 0xFFFF) - abase) // 11])
    add('PL0', pls)
    add('PLATTR', pattr)
    add('MULTANIM', bytes(st.b(p + i) for p in (0x2C7C, 0x2CE0, 0x2D44, 0x2DA8) for i in range(100)))
    add('AI0', b''.join(struct.pack('<H', st.w(0x2E0C + 2 * i)) for i in range(108)))
    add('AI1', b''.join(struct.pack('<H', st.w(0x2EE4 + 2 * i)) for i in range(108)))
    add('OPS', bytes(pool))                            # the animation lists (src/match.c: exec_op)
    # the screens' and the HUD's fixed texts: 24 characters each (src/main.c, MSG_*)
    add('MSG', b''.join(t.ljust(24).encode() for _, t in MSGS))
    for k, (n, _) in enumerate(MSGS):
        h.append('#define MSG_%s %d' % (n, k))
    h += ['#ifndef __ASSEMBLER__',
          'extern const unsigned int sb2_optab[%d][8];' % len(tables),
          'extern const signed char sb2_vel[9][8][2];',
          'extern const int sb2_zone[18][6];', '#endif']
    for k, v in offs.items():
        h.append('#define D_%s %d' % (k, v))
    h.append('#endif')
    (gen / 'sb2_data.h').write_text('\n'.join(h) + '\n')
    (gen / 'sb2_data.c').write_text('\n'.join(c) + '\n')
    return bytes(d), len(pool) + len(tables) * 16 + 144 + 16 * 4 + 8 * 4 + 294 * 2 + 216


# ------------------------------------------------------------------------------------- main
def main():
    ap = argparse.ArgumentParser()
    root = Path(__file__).resolve().parents[1]
    ap.add_argument('--disk', required=True)
    ap.add_argument('--scale', default='aspect', choices=sorted(SCALES))
    ap.add_argument('--rom-base', default='auto', help='flash address of the blob (auto: it ends at 0xE000)')
    ap.add_argument('--flash-top', default='0xE000', help='the blob ends below this (0xF000: test builds only)')
    ap.add_argument('--amiga', default=None, help='the remake\'s Resources/Amiga.dmp: the sound effects\' samples')
    ap.add_argument('--sounds', default=str(root / 'sounds' / 'sounds.txt'), help='which sample plays for each event')
    ap.add_argument('--sheets', default=None, help='directory of edited sprite sheets (tools/sb2_sheet.py)')
    ap.add_argument('--gen', default=str(root / 'gen'))
    ap.add_argument('--build', default=str(root / 'build'))
    a = ap.parse_args()
    gen, build = Path(a.gen), Path(a.build)
    gen.mkdir(exist_ok=True)
    build.mkdir(exist_ok=True)
    sx, sy = SCALES[a.scale]
    st = sb2_st.StDisk(a.disk)
    pal_rgb = st.palette_rgb()
    pal = [g332(c) for c in pal_rgb]
    prgb = np.array(pal_rgb, np.uint8)
    spi_data_blob, data_bytes = build_data(st, gen)

    # ---- pitch, with the fixed objects --------------------------------------------------------
    blocks = []
    field = st.pitch(blocks)
    pb = st.players_bank()
    eb = st.entities_bank()

    def stamp(img, spr, x, y):
        img[y:y + spr.shape[0], x:x + spr.shape[1]] = spr
    base = field.copy()
    stamp(base, pb[137][0], 304, 560)                  # the launcher deck at rest (frame 137)
    stamp(base, pb[135][0], 304, 304)                  # bounce domes, idle
    stamp(base, pb[135][0], 304, 816)
    L, R = sb2_st.WALL_L, sb2_st.WALL_R
    objects = []                                       # (name, [overlay per state or None]) at (x, y)
    objects.append(('DECK', [(pb[k][0], 304, 560) for k in (137, 141, 146)]))   # 3 of its 10 frames
    objects.append(('DOMET', [(pb[135][0], 304, 304), (pb[136][0], 304, 304)]))
    objects.append(('DOMEB', [(pb[135][0], 304, 816), (pb[136][0], 304, 816)]))
    objects.append(('ELECL', [None, (blocks[L + 9], 0, 864)]))
    objects.append(('ELECR', [None, (blocks[R + 9], 608, 256)]))
    for i in range(5):
        objects.append(('STARL%d' % i, [None, (blocks[L + 6], 0, 384 + 32 * i), (blocks[L + 7], 0, 384 + 32 * i)]))
    for i in range(5):
        objects.append(('STARR%d' % i, [None, (blocks[R + 6], 608, 608 + 32 * i), (blocks[R + 7], 608, 608 + 32 * i)]))

    objects.append(('MULTAC', [None, [(eb[41][0], 0, 585), (eb[37][0], 623, 551)],
                               [(eb[42][0], 0, 585), (eb[38][0], 623, 551)]]))
    objects.append(('MULTBD', [None, [(eb[39][0], 0, 621), (eb[35][0], 623, 515)],
                               [(eb[40][0], 0, 621), (eb[36][0], 623, 515)]]))

    pitch = sb2_scale.scale(base, sx, sy)              # (freq of the base picture: same as the patches')
    H, W = pitch.shape
    H -= H % 8
    pitch = pitch[:H]
    rows, cols = H // 8, W // 8
    mapw = cols + 1

    def cells_of(img):
        return [[img[r * 8:r * 8 + 8, c * 8:c * 8 + 8].tobytes() for c in range(cols)] for r in range(rows)]
    basecells = cells_of(pitch)
    patch_states = []                                  # per object: (cell list, [tile bytes per state per cell])
    for name, states in objects:
        imgs = []
        for stt in states:
            im = base.copy()
            if stt is not None:
                for spr, x, y in (stt if isinstance(stt, list) else [stt]):
                    stamp(im, spr, x, y)
            imgs.append(cells_of(sb2_scale.scale(im, sx, sy)[:H]))
        changed = sorted({(r, c) for im in imgs for r in range(rows) for c in range(cols) if im[r][c] != basecells[r][c]})
        patch_states.append((name, changed, [[im[r][c] for r, c in changed] for im in imgs]))
    for name, changed, st_tiles in patch_states:
        new = {t for tl in st_tiles for t in tl} - {basecells[r][c] for r, c in changed}
        print('  patch %-7s %2d cells x %2d states, %3d new tiles' % (name, len(changed), len(st_tiles), len(new)))
    rowsets = [set(basecells[r]) for r in range(rows)]
    for name, changed, st_tiles in patch_states:
        for k, (r, c) in enumerate(changed):
            for t in st_tiles:
                rowsets[r].add(t[k])
    bands = bands_for([(r, rowsets[r]) for r in range(rows)])

    blob = bytearray()

    def align(n):
        while len(blob) % n:
            blob.append(0)
    off_tiles = 0                                      # (no recolour page: the kernel's sprite engine is off)
    row_t0, row_index = [0] * rows, {}
    nt = 0
    WHITE, GREEN, YELLOW = 8, 3, 6
    extra_at = None                                    # the glyphs not in the font: a band's spare slots
    for brows, bset in bands:
        align(256)
        b0 = len(blob)
        order = sorted(bset)
        for t in order:
            blob += pack4(np.frombuffer(t, np.uint8).reshape(8, 8))
        nt += len(order)
        for r in brows:
            row_t0[r] = b0
            for i, t in enumerate(order):
                row_index[(r, t)] = i
        if extra_at is None and len(order) >= 128 and len(order) + len(sb2_font.EXTRA) <= 256 \
                and (len(order) + len(sb2_font.EXTRA) + 7) // 8 == (len(order) + 7) // 8:   # (within the padding)
            extra_at = (b0, len(order))
            for ch in sb2_font.EXTRA:
                blob += pack4(sb2_font.glyph_tile(ch, WHITE, 0))
    if extra_at is None:
        raise SystemExit('no pitch band has %d spare tile slots for the glyphs %s' % (len(sb2_font.EXTRA), sb2_font.EXTRA))
    font = [sb2_font.glyph_tile(ch, WHITE, 0) for ch in sb2_font.CHARS] + \
           [np.full((8, 8), 8, np.uint8)]           # the health bar's full block (white; empty: the space)
    align(256)
    off_hud = len(blob)
    for t in font:
        blob += pack4(t)
    align(16)
    off_pal = len(blob)
    blob += bytes(pal)
    flash_top = int(a.flash_top, 0)
    rom_base = ((flash_top - len(blob)) & ~0xFF) if a.rom_base == 'auto' else int(a.rom_base, 0)
    assert rom_base % 256 == 0
    row_t0 = [(rom_base + o) >> 8 for o in row_t0]
    (gen / 'rom_base.mk').write_text('ROM_BASE := 0x%04X\n' % rom_base)
    print('pitch %dx%d px (%dx%d tiles): %d ROM tiles in %d windows (with %d patch objects); blob %d bytes at 0x%04X-0x%04X' %
          (W, H, cols, rows, nt, len(bands), len(objects), len(blob), rom_base, rom_base + len(blob)))
    if rom_base + len(blob) > flash_top:
        raise SystemExit('ROM blob ends at 0x%04X: past 0x%04X' % (rom_base + len(blob), flash_top))

    # ---- SPI RAM ---------------------------------------------------------------------------
    spi = Spi()
    spi.put(0, b'SB2748\x00\x02' + bytes(248))
    spi_map = spi.put(0, bytes(rows * mapw))
    for r in range(rows):
        for c in range(mapw):
            spi.bank[0][spi_map + r * mapw + c] = row_index[(r, basecells[r][min(c, cols - 1)])]
    blank = sb2_font.CHARS.index(' ')
    spi_text = spi.put(0, bytes([blank]) * (32 * 32), 256)     # 32 rows x 32: HUD (rows 0-1) and screens
    # patches: per object [ncells, nstates, cells (u16 offsets into the map) ..., tiles state 0 ..., ...]
    patch_addr = []
    for name, changed, st_tiles in patch_states:
        rec = bytearray([len(changed), len(st_tiles)])
        for r, c in changed:
            rec += struct.pack('<H', r * mapw + c)
        for t in st_tiles:
            rec += bytes(row_index[(r, tile)] for (r, c), tile in zip(changed, t))
        patch_addr.append(spi.put(0, rec))
    # cold player data (temporary attributes, equipment, statistics): 18 x 16 bytes
    spi_cold = spi.reserve(0, 18 * 16)
    # persons' attributes (team 1, team 2: 12 each of 11 bytes; the substitutes rotate through them)
    spi_attr = spi.reserve(0, 24 * 11)

    spi_data = spi.put(1, spi_data_blob)

    # ---- sprites ----------------------------------------------------------------------------
    sheets = Path(a.sheets) if a.sheets else None
    import sb2_sheet

    def frames_of(setname, srcs, team):
        out = []
        for idx, (f, tr) in srcs:
            g = f.copy()
            if not tr:
                g[g == 0] = OPAQUE_BLACK if g.any() else 0
            s = sb2_scale.scale_sprite(g, sx, sy, pal_rgb, opaque=not tr)
            if not tr:
                s[s == 0] = OPAQUE_BLACK
            out.append((idx, s))
        if sheets is not None:
            out = sb2_sheet.apply(sheets / ('%s.png' % setname), out, pal_rgb)
        return out
    pl_src = [(i, pb[i]) for i in range(130)]
    pl_frames = frames_of('players', pl_src, True)
    bb_frames = frames_of('bigball', [(i, pb[i]) for i in range(130, 135)], False)
    en_idx = list(range(0, 35)) + list(range(55, 88))
    en_frames = frames_of('entities', [(i, eb[i]) for i in en_idx], False)
    sb2_sheet.export(build / 'sheets' / 'players.png', pl_frames, pal_rgb)
    sb2_sheet.export(build / 'sheets' / 'bigball.png', bb_frames, pal_rgb)
    sb2_sheet.export(build / 'sheets' / 'entities.png', en_frames, pal_rgb)

    sets = {}
    shared = {}

    def build_set(name, frames, colours, nidx):
        fh = max(f.shape[0] for _, f in frames)
        nbmax = (7 + fh - 1) // 8 + 1
        rec = HDR + 8 * (1 + 2 * nbmax)
        recs = spi.reserve(0, rec * nidx)
        total = 0
        for idx, f in frames:
            hdr = bytearray(HDR)
            spans = None
            for ci, (bank, conv) in enumerate(colours):
                g = f.copy()
                if conv:
                    g[g == TEAM2_FROM] = TEAM2_TO
                s0, s1, top, n, spans = streams_and_spans(g, nbmax)
                if not n:
                    addr = 0
                elif (bank, s0 + s1) in shared:     # (identical frames share their streams)
                    addr = shared[(bank, s0 + s1)]
                else:
                    addr = shared[(bank, s0 + s1)] = spi.put(bank, s0 + s1)
                total += len(s0) + len(s1)
                hdr[0] = top & 0xFF
                hdr[1] = n
                struct.pack_into('<HH', hdr, 2, len(s0), len(s1))
                struct.pack_into('<BH', hdr, 6 + 3 * ci, bank, addr)
            if len(colours) == 1:
                hdr[9:12] = hdr[6:9]
            o = recs + rec * idx
            spi.bank[0][o:o + HDR] = hdr
            spi.bank[0][o + HDR:o + rec] = spans
        sets[name] = (recs, rec, 1 + 2 * nbmax, f.shape[1], fh)
        return total
    t_pl = build_set('PL', pl_frames, [(0, False), (1, True)], 130)
    t_bb = build_set('BB', [(i - 130, f) for i, f in bb_frames], [(1, False)], 5)
    t_en = build_set('EN', en_frames, [(1, False)], 88)
    # ---- the sound effects: last, each clip in whichever bank has room (identical clips shared) --
    import sb2_sound
    snd_blob, snd_clips = sb2_sound.build(a.sounds, a.amiga)
    EVTNAME = sb2_sound.EVENTS
    placed, where = [], {}
    print('SPI RAM before the sound: bank 0 %d, bank 1 %d bytes free' % (0x10000 - spi.used[0], 0x10000 - spi.used[1]))
    distinct = {}
    for k, cl in enumerate(snd_clips):
        if cl is not None:
            distinct.setdefault(snd_blob[cl[0]:cl[0] + cl[1]], EVTNAME[k])
    # split the clips between the banks: the subset that fills bank 0's room best, the rest in bank 1
    items = sorted(distinct, key=len, reverse=True)
    free = [0x10000 - spi.used[0], 0x10000 - spi.used[1]]
    best = None
    for mask in range(1 << len(items)):
        n0 = sum(len(items[i]) for i in range(len(items)) if mask >> i & 1)
        if n0 <= free[0] and sum(map(len, items)) - n0 <= free[1] and (best is None or n0 > best[0]):
            best = (n0, mask)
    if best is None:
        raise SystemExit('the sounds do not fit in SPI RAM: %d bytes of sound for %d free; cut some in %s'
                         % (sum(map(len, items)), sum(free), a.sounds))
    for i, data in enumerate(items):
        bank = 0 if best[1] >> i & 1 else 1
        where[data] = (bank, spi.put(bank, data))
    for cl in snd_clips:
        placed.append(None if cl is None else where[snd_blob[cl[0]:cl[0] + cl[1]]] + cl[1:])
    print('sound: %d bytes (%d distinct clips)' % (sum(len(d) for d in where), len(where)))
    snd_h, snd_c = sb2_sound.header(placed)
    (gen / 'sb2_snd.h').write_text(snd_h)
    (gen / 'sb2_snd.c').write_text(snd_c)
    total = spi.used[0] + spi.used[1]
    print('sprites: players %dx%d, streams %d (players) + %d (big ball) + %d (entities) bytes' %
          (pl_frames[0][1].shape[1], pl_frames[0][1].shape[0], t_pl, t_bb, t_en))
    print('SPI RAM: bank 0 %d, bank 1 %d = %d bytes (%.1f KB of 128)' % (spi.used[0], spi.used[1], total, total / 1024))
    print('flash data tables: about %d bytes' % data_bytes)
    image = bytes(spi.bank[0]) + bytes(spi.bank[1][:spi.used[1]])
    (build / 'SB2.DAT').write_bytes(image)

    # ---- sources ---------------------------------------------------------------------------
    (gen / 'sb2_rom.c').write_text('/* Generated by tools/sb2_build.py from the user\'s disk image. Do not distribute. */\n'
                                   '#include <avr/pgmspace.h>\n' +
                                   c_bytes('kfm_rom', blob, '__attribute__((section(".kfmrom"), used))') +
                                   'const unsigned char sb2_row_t0[%d] PROGMEM = {%s};\n' % (rows, ','.join('0x%02X' % x for x in row_t0)) +
                                   'const unsigned int sb2_patch[%d] PROGMEM = {%s};\n' % (len(patch_addr), ','.join(map(str, patch_addr))))
    h = ['/* Generated by tools/sb2_build.py. */', '#ifndef SB2_ROM_H', '#define SB2_ROM_H',
         '#define SB2_SCALE_%s 1' % a.scale.upper(),
         '#define KFM_ROM_BASE      0x%04X' % rom_base,
         '#define KFM_PAL_PF        0x%04X' % (rom_base + off_pal),
         '#define KFM_PAL_HUD       0x%04X' % (rom_base + off_pal),
         '#define KFM_TILES         0x%04X' % (rom_base + off_tiles),
         '#define KFM_HUD_TILES     0x%04X' % (rom_base + off_hud),
         '#define SB2_ARENA_W       %d' % W, '#define SB2_ARENA_H       %d' % H,
         '#define SB2_MAP_W         %d' % mapw, '#define SB2_MAP_ROWS      %d' % rows,
         '#define SB2_SX_NUM        %d' % sx.numerator, '#define SB2_SX_DEN        %d' % sx.denominator,
         '#define SB2_SY_NUM        %d' % sy.numerator, '#define SB2_SY_DEN        %d' % sy.denominator,
         '#define KFM_SPI_MAP       0x%04X' % spi_map, '#define SB2_SPI_TEXT      0x%04X' % spi_text,
         '#define KFM_SPI_HUD       SB2_SPI_TEXT',
         '#define SB2_SPI_COLD      0x%04X' % spi_cold, '#define SB2_SPI_ATTR      0x%04X' % spi_attr,
         '#define KFM_SPI_SIZE      %dUL' % len(image),
         '#define KFM_FONT_N        %d' % len(sb2_font.CHARS),
         '#define SB2_TILE_BAR      %d' % len(sb2_font.CHARS),
         # text rows' second window (tiles 128-255) is a pitch band's upper half, holding the extra glyphs
         '#define KFM_TXT_T1        0x%02X' % ((rom_base + extra_at[0] + 128 * 32) >> 8),
         '#define SB2_TILE_APOS     %d' % (extra_at[1] + sb2_font.EXTRA.index("'")),
         '#define SB2_TILE_HASH     %d' % (extra_at[1] + sb2_font.EXTRA.index('#')),
         '#define SB2_SPI_DATA      0x%04X' % spi_data]
    for name, (recs, rec, blk, fw, fh) in sets.items():
        h += ['#define SET_%s_REC 0x%04X' % (name, recs), '#define SET_%s_RECSZ %d' % (name, rec),
              '#define SET_%s_BLK %d' % (name, blk), '#define SET_%s_W %d' % (name, fw), '#define SET_%s_H %d' % (name, fh)]
    for i, (name, changed, st_tiles) in enumerate(patch_states):
        h.append('#define PATCH_%s %d' % (name, i))
    h += ['#define N_PATCH %d' % len(patch_states),
          '#ifndef __ASSEMBLER__', 'extern const unsigned char sb2_row_t0[SB2_MAP_ROWS];',
          'extern const unsigned int sb2_patch[N_PATCH];', '#endif', '#endif']
    (gen / 'sb2_rom.h').write_text('\n'.join(h) + '\n')

    from PIL import Image
    Image.fromarray(prgb[pitch]).resize((W * 3, H * 2), Image.NEAREST).save(build / 'preview_pitch.png')


if __name__ == '__main__':
    main()
