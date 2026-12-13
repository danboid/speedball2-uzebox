"""Read the Atari ST version of Speedball 2 (a .st disk image): palette, pitch, sprite banks, game data.

Offsets are the ones used by the C# remake "Speedball 2 - WIP 02" (SpriteManager.InitAtari,
Field.BuildAtari, Game, Match, Player, Entity). ST RAM addresses map to the disk image as
disk = ram - 0x400 + 0x4D600 (Game.AtariRamToDisk).
"""
import struct
import numpy as np

PAL_RAM = 0x44E
ST_LEVEL = [0x00, 0x24, 0x49, 0x6D, 0x92, 0xB6, 0xDB, 0xFF]

# the players bank (C# BankEnum.PlayersSpr, ST gfx 0x1C0EA): 32 x 32 frames
PLAYERS_BANK = [(0xA1100, 61440, True),    # 0-119   players
                (0xB0100, 5120, True),     # 120-129 medics
                (0xB1500, 2560, True),     # 130-134 the big ball (the launcher's)
                (0xB1F00, 1024, False),    # 135-136 bounce dome (opaque)
                (0xB2300, 5120, False)]    # 137-146 launcher deck (opaque)
# the entities bank (BankEnum.Entities, ST gfx 0x193EA): 16 x 16 frames
ENTITIES_BANK = [(0x9E400, 2816, True),    # 0-21   ball (11-21: electrobounced)
                 (0x9EF00, 1536, True),    # 22-33  player indicators
                 (0x9F500, 128, True),     # 34     goal indicator
                 (0x9F580, 1024, False),   # 35-42  score multiplier lights
                 (0x9F980, 1536, False),   # 43-54  status LEDs
                 (0x9FF80, 1664, False),   # 55-67  tokens
                 (0xA0600, 1536, False),   # 68-79  coins
                 (0xA0C00, 1024, False),   # 80-87  equipment
                 (0xA1000, 256, False)]    # 88-89  status token clear
PITCH = [(0xB3800, 4608, 32, 32), (0xB4A00, 10240, 640, 32), (0xB7200, 14336, 32, 32)]
WALL_L, WALL_R = 10, 24


def ram2disk(a):
    return a - 0x400 + 0x4D600


class StDisk:
    def __init__(self, path):
        self.d = open(path, 'rb').read()

    # ---- raw access (ST RAM addresses) ----
    def b(self, a):
        return self.d[ram2disk(a)]

    def bs(self, a):
        v = self.b(a)
        return v - 256 if v >= 128 else v

    def w(self, a):
        return struct.unpack('>H', self.d[ram2disk(a):ram2disk(a) + 2])[0]

    def ws(self, a):
        return struct.unpack('>h', self.d[ram2disk(a):ram2disk(a) + 2])[0]

    def l(self, a):
        return struct.unpack('>I', self.d[ram2disk(a):ram2disk(a) + 4])[0]

    def word(self, off):                           # disk offset
        return (self.d[off] << 8) | self.d[off + 1]

    # ---- graphics ----
    def planar(self, off, w, h):
        raw = np.frombuffer(self.d, np.uint8, (w // 16) * 8 * h, off).reshape(h, w // 16, 4, 2)
        words = (raw[..., 0].astype(np.uint16) << 8) | raw[..., 1]
        bits = (words[..., None] >> np.arange(15, -1, -1, dtype=np.uint16)) & 1
        px = (bits * (1 << np.arange(4, dtype=np.uint16))[None, None, :, None]).sum(2)
        return px.reshape(h, w).astype(np.uint8)

    def bank(self, off, size, w, h):
        n = size // (w * h // 2)
        return [self.planar(off + i * (w * h // 2), w, h) for i in range(n)]

    def palette_rgb(self):
        out = []
        for i in range(16):
            v = self.word(ram2disk(PAL_RAM) + 2 * i)
            out.append((ST_LEVEL[(v >> 8) & 7], ST_LEVEL[(v >> 4) & 7], ST_LEVEL[v & 7]))
        return out

    def players_bank(self):
        """[(frame, transparent)] for the 147 frames of the players bank"""
        out = []
        for off, size, tr in PLAYERS_BANK:
            out += [(f, tr) for f in self.bank(off, size, 32, 32)]
        return out

    def entities_bank(self):
        out = []
        for off, size, tr in ENTITIES_BANK:
            out += [(f, tr) for f in self.bank(off, size, 16, 16)]
        return out

    def players(self):
        return [f for f, _ in self.players_bank()[:120]]

    def anim_list(self, ram_list, direction):
        p = self.l(ram_list + direction * 4) & 0xFFFFFF
        out = []
        while True:
            v = self.w(p + 2 * len(out))
            if v >= 0xFFF0:
                return out
            out.append(v)

    def pitch_blocks(self):
        fb = []
        for off, size, w, h in PITCH:
            fb += self.bank(off, size, w, h)
        return [b.copy() for b in fb]

    def pitch(self, blocks_out=None):
        """the 640 x 1152 arena, as Field.BuildAtari draws it. Its in-place flips stay in the
        returned block list (the C# shares that list with the match: the electrobounce and star
        blocks are drawn from it, some flipped)."""
        fb = self.pitch_blocks()
        f = np.zeros((36 * 32, 20 * 32), np.uint8)

        def put(b, x, y, px=None, py=None):
            X = x * 32 if px is None else px
            Y = y * 32 if py is None else py
            f[Y:Y + b.shape[0], X:X + b.shape[1]] = b

        def flipy(i):
            fb[i] = fb[i][::-1].copy()
        top, L, R = 9, WALL_L, WALL_R
        put(fb[top], 0, 0)
        for y, k in [(1, 0), (2, 1), (3, 2), (4, 3), (5, 2), (6, 3), (7, 2), (8, 3), (9, 2), (10, 3), (11, 4),
                     (12, 5), (13, 5), (14, 5), (15, 5), (16, 5), (17, 2)]:
            put(fb[L + k], 0, y)
        put(fb[L + 10], 0, 18); put(fb[L + 11], 1, 18); put(fb[L + 12], 0, 19); put(fb[L + 13], 1, 19)
        for k in (0, 1, 2, 3, 4, 8, 9):
            flipy(L + k)
        for y, k in [(20, 2), (21, 3), (22, 2), (23, 3), (24, 4), (25, 3), (26, 2), (27, 8), (28, 2), (29, 3),
                     (30, 2), (31, 3), (32, 2), (33, 1), (34, 0)]:
            put(fb[L + k], 0, y)
        flipy(top)
        put(fb[top], 0, 35)
        for y, k in [(1, 0), (2, 1), (3, 2), (4, 3), (5, 2), (6, 3), (7, 2), (8, 8), (9, 2), (10, 3), (11, 4),
                     (12, 3), (13, 2), (14, 3), (15, 2)]:
            put(fb[R + k], 19, y)
        put(fb[R + 10], 18, 16); put(fb[R + 11], 19, 16); put(fb[R + 12], 18, 17); put(fb[R + 13], 19, 17)
        for k in range(8):
            flipy(R + k)
        for y, k in [(18, 2), (19, 5), (20, 5), (21, 5), (22, 5), (23, 5), (24, 4), (25, 3), (26, 2), (27, 3),
                     (28, 2), (29, 3), (30, 2), (31, 3), (32, 2), (33, 1), (34, 0)]:
            put(fb[R + k], 19, y)
        put(fb[0], 1, 1)
        for i in range(8):
            put(fb[1], 2 + i * 2, 1); put(fb[2], 3 + i * 2, 1)
        put(fb[3], 18, 1)
        for i in range(16):
            put(fb[7], 1, 2 + i)
        for i in range(14):
            put(fb[7], 1, 20 + i)
        for i in range(14):
            put(fb[8], 18, 2 + i)
        for i in range(16):
            put(fb[8], 18, 18 + i)
        for k in range(4):
            flipy(k)
        put(fb[0], 1, 34)
        for i in range(8):
            put(fb[1], 2 + i * 2, 34); put(fb[2], 3 + i * 2, 34)
        put(fb[3], 18, 34)
        for i in range(16):
            for j in (6, 7, 16, 17, 18, 19, 28, 29):
                put(fb[4], 2 + i, j)
        ml, mr = fb[5][15:17], fb[6][15:17]

        def big(x, y):
            put(fb[5], x, y); put(fb[6], x + 1, y); put(fb[5], x, y + 1); put(fb[6], x + 1, y + 1)
            put(ml, 0, 0, x * 32, (y + 1) * 32 - 1); put(mr, 0, 0, (x + 1) * 32, (y + 1) * 32 - 1)
        for i in range(8):
            for y in (2, 4, 8, 10, 12, 14, 20, 22, 24, 26, 30, 32):
                big(2 + i * 2, y)
        tl, tr = fb[5][0:1], fb[6][0:1]
        for i in range(8):
            put(tl, 0, 0, (2 + i * 2) * 32, 34 * 32); put(tr, 0, 0, (3 + i * 2) * 32, 34 * 32)
        if blocks_out is not None:
            blocks_out[:] = fb
        return f

    # ---- texts (TextPanel / Text: control bytes (x, y), letters, digits as 'A' + 26 + n) ----
    def text(self, a):
        out, i = [], 0
        while True:
            c = self.b(a + i)
            if c == 0 and i >= 2:
                return out
            out.append(c)
            i += 1

    @staticmethod
    def text_ascii(codes):
        s = ''
        i = 0
        while i < len(codes):
            c = codes[i]
            if c < 32:
                i += 2
                continue
            if c >= ord('A') + 26:
                s += chr(ord('0') + c - ord('A') - 26)
            else:
                s += chr(c)
            i += 1
        return s
