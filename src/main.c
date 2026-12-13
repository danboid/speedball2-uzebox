/*
 * Speedball 2 for the Uzebox (Mode 748, 128 KB SPI RAM): the platform.
 *
 * The match engine is src/match.c (a port of the C# remake "Speedball 2 - WIP 02"). This file
 * loads the data, scrolls the pitch, draws the sprites with KungFUze's blitter (src/kfb.s), draws
 * fixed objects into the pitch map (patches), keeps the HUD, reads the controller, and runs the
 * title, match and result screens. The match updates 25 times a second (the original's rate):
 * 5 of every 12 frames.
 *
 * Screen (KFM_LINES lines, 168 by default):
 *   lines 0-15   HUD: VRAM rows 0-1 (text page rows 0-1)
 *   line  16     VRAM row 2: Mode 2 separator (reloads the palette)
 *   lines 17-    playfield: VRAM rows 4.. (pfrow[]) from logical line 32 + (cam_y & 7)
 *                (title and result screens: the same rows, pointed at the text page)
 *
 * Controls: D-pad runs; A, B, X or Y: throw / tackle / jump (hold for a high throw); Start: pause.
 */

#include <stdbool.h>
#include <avr/io.h>
#include <avr/pgmspace.h>
#include <string.h>
#include <uzebox.h>
#include <spiram.h>
#include <bootlib.h>
#include "sb2_rom.h"
#include "match.h"
#include "snd.h"
#include "sb2_snd.h"

extern void kfs_begin(u8 cmd, u8 bank, u16 addr);
extern u8   kfs_read(void);
extern void kfs_write(u8 v);
extern void kfs_end(void);
extern void kfs_stream(u8 bank, u16 addr);
extern u8   kfs_read1(u8 bank, u16 addr);
extern void kfs_mode(void);
#define SpiRamSeqWriteStart(b, a) kfs_begin(0x02U, (b), (a))
#define SpiRamSeqWriteU8(v)       kfs_write(v)
#define SpiRamSeqWriteEnd()       kfs_end()
#define SpiRamSeqReadStart(b, a)  kfs_begin(0x03U, (b), (a))
#define SpiRamSeqReadU8()         kfs_read()
#define SpiRamSeqReadEnd()        kfs_end()
#define SpiRamReadU8(b, a)        kfs_read1((b), (a))

#define KFM_SRAM_TOP 0x0E00U         /* the RAM tiles end at the sound page (src/snd.s) */

/* ---- display geometry ------------------------------------------------------------------ */

#ifndef KFM_LINES
#define KFM_LINES    168U
#endif
#define FIRST_LINE   (20U + ((224U - KFM_LINES) / 2U))
#define HSYNC_LINES  253U
#define VSYNC_LINES  9U
#define RENDER_TOP   (HSYNC_LINES - FIRST_LINE)
#define RENDER_END   (HSYNC_LINES - FIRST_LINE - KFM_LINES - 2U)
#define SAFETY_LINES 4U
#define VBLANK_LINES (262U - KFM_LINES)

#define PF_LOG_BASE  32
#define PF_LINES     (KFM_LINES - 17)
#define PF_ROWS      (((PF_LOG_BASE + 7 + PF_LINES - 1) >> 3) - 3)
#define SCREEN_W     192
#define CAM_X_MAX    (SB2_ARENA_W - SCREEN_W)
#define CAM_Y_MAX    (SB2_ARENA_H - PF_LINES)

extern volatile u8 sync_pulse;
extern volatile u8 sync_phase;
extern u8 __heap_start;
extern const unsigned char kfm_rom[];

/* ---- VRAM -------------------------------------------------------------------------------- */

static m74_mode0_vram_t hudrow[2];
__attribute__((section(".noinit.kfm_lend"))) m74_mode0_vram_t pfrow[PF_ROWS];
static m74_mode2_vram_t seprow   = { 2U | M74_CFG_PAL_SRC_ROM,  KFM_PAL_PF, 0x00U };
static m74_mode2_vram_t dummyrow = { 2U | M74_CFG_PAL_SRC_NONE, 0U,         0x00U };
static u8  rowsel[] = { 0U, 17U, PF_LOG_BASE, 255U };

#define PFR(n) (((n) < PF_ROWS) ? (u16)(&pfrow[(n) < PF_ROWS ? (n) : 0]) : (u16)(&dummyrow))
static const u16 vrow_rom[32] PROGMEM = {
	(u16)(&hudrow[0]), (u16)(&hudrow[1]), (u16)(&seprow), (u16)(&dummyrow),
	PFR(0),  PFR(1),  PFR(2),  PFR(3),  PFR(4),  PFR(5),  PFR(6),  PFR(7),
	PFR(8),  PFR(9),  PFR(10), PFR(11), PFR(12), PFR(13), PFR(14), PFR(15),
	PFR(16), PFR(17), PFR(18), PFR(19), PFR(20), PFR(21), PFR(22), PFR(23),
	PFR(24), PFR(25), PFR(26), PFR(27)
};

/* ---- statistics (read through the emulator API by tools/run_test.py) ------------------- */

volatile u8 bench_deadline = 16U;    /* skip a pose that won't fit in the blank time left */
volatile u8 game_demo_frames;        /* test hook: nonzero starts a demo match at once */
typedef struct {
	u16 updates, fields;
	u8  cpu_lines, cpu_max;
	u32 cpu_sum;
	u8  late;
	u16 late_count;
	u8  blits, blits_max, rtbase, rtmax, vblank_lines, err, rt_used, rt_max;
	u16 rt_full, logic_ticks;
	u8  logic_lines, logic_max;
	u32 logic_sum;
	u8  onscreen, onscreen_max;
} stats_t;
#ifdef SB2_STATS
volatile stats_t kfm_stats;
#define SB2_ERR kfm_stats.err
#else
volatile u8 sb2_err;                 /* (release builds: only the start-up error, for tools/play_test.py) */
#define SB2_ERR sb2_err
#endif
volatile u16 kfm_dropped;
volatile u8  game_state;             /* 0 title, 1 match, 2 result */

/* ---- loading ------------------------------------------------------------------------------- */

static void fail(u8 code, u8 colour)
{
	SB2_ERR = code;
	m74_discol = colour;
	m74_config = 0U;
	while (1) { WaitVsync(1); }
}

static void load_spiram(u8* secbuf)
{
	sdc_struct_t sds;
	u32 cl, addr;
	u16 i;
	sds.bufp = secbuf;
	if (FS_Init(&sds) != 0U) { fail(1U, 0x07U); }
	if (SpiRamInit() == 0U) { fail(6U, 0xC7U); }
	/* The data is packed inside the game's own SB2748.UZE (as KungFUze, IK748 and stuntcar-uzebox):
	** after packrom's 512-byte header and the program (its size: header bytes 8-10), from the next
	** whole sector. If the .uze has been renamed: a separate SB2.DAT. */
	cl = FS_Find(&sds,
	    ((u16)('S') << 8) | 'B', ((u16)('2') << 8) | '7', ((u16)('4') << 8) | '8', ((u16)(' ') << 8) | ' ',
	    ((u16)('U') << 8) | 'Z', ((u16)('E') << 8) | 0U);
	if (cl != 0U) {
		u16 skip;
		FS_Select_Cluster(&sds, cl);
		FS_Read_Sector(&sds);
		skip = (u16)((512UL + ((u32)secbuf[8] | ((u32)secbuf[9] << 8) | ((u32)secbuf[10] << 16)) + 511UL) / 512UL);
		while (skip-- != 0U) { FS_Next_Sector(&sds); }
	} else {
		cl = FS_Find(&sds,
		    ((u16)('S') << 8) | 'B', ((u16)('2') << 8) | ' ', ((u16)(' ') << 8) | ' ', ((u16)(' ') << 8) | ' ',
		    ((u16)('D') << 8) | 'A', ((u16)('T') << 8) | 0U);
		if (cl == 0U) { fail(2U, 0x07U); }
		FS_Select_Cluster(&sds, cl);
	}
	for (addr = 0U; addr < KFM_SPI_SIZE; addr += 512U) {
		FS_Read_Sector(&sds);
		SDC_Release();
		SpiRamSeqWriteStart((u8)(addr >> 16), (u16)addr);
		for (i = 0U; i < 512U; i++) { SpiRamSeqWriteU8(secbuf[i]); }
		SpiRamSeqWriteEnd();
		FS_Next_Sector(&sds);
	}
	SDC_Release();
	SPCR = (1U << SPE) | (1U << MSTR);
	SPSR = (1U << SPI2X);
	PORTA |= (1U << PA4);
	kfs_mode();
	if (SpiRamReadU8(0U, 0U) != 'S' || SpiRamReadU8(0U, 3U) != '7') { fail(3U, 0x3FU); }
}

/* ---- timing ------------------------------------------------------------------------------- */

#define FIELD_LINES 262U
#define DISP_A      (VSYNC_LINES + FIRST_LINE)
#define DISP_B      (DISP_A + KFM_LINES)
typedef struct { u8 v; u16 l; } when_t;
static volatile u8 vcount;
static void on_vsync(void) { vcount++; }

#ifdef SB2_STATS
static when_t now(void)
{
	when_t w;
	u8 v, ph, pu;
	do { v = vcount; ph = sync_phase; pu = sync_pulse; } while (v != vcount || pu != sync_pulse || ph != sync_phase);
	w.v = v;
	w.l = (ph == 0U) ? (u16)((18U - pu) >> 1) : (u16)(VSYNC_LINES + (HSYNC_LINES - pu));
	return w;
}

static u16 cpu_lines_between(when_t a, when_t b, u8* displays)
{
	u8  dv = b.v - a.v;
	s32 A = a.l, B = (s32)dv * FIELD_LINES + b.l;
	s32 n = B - A;
	u8  k;
	*displays = 0U;
	for (k = 0U; k <= dv; k++) {
		s32 d0 = (s32)k * FIELD_LINES + DISP_A, d1 = (s32)k * FIELD_LINES + DISP_B;
		s32 lo = (A > d0) ? A : d0, hi = (B < d1) ? B : d1;
		if (hi > lo) { n -= hi - lo; (*displays)++; }
	}
	return (n < 0) ? 0U : (u16)n;
}

#endif

static bool post_display(void) { return (sync_phase != 0U) && (sync_pulse < RENDER_END); }

static u8 lines_left(void)
{
	u8 ph = sync_phase, pu = sync_pulse, n;
	if (ph == 0U) { n = (pu >> 1) + FIRST_LINE; }
	else if (pu >= RENDER_TOP) { n = pu - RENDER_TOP; }
	else if (pu < RENDER_END) { n = pu + VSYNC_LINES + FIRST_LINE; }
	else { n = 0U; }
	return (n > SAFETY_LINES) ? (n - SAFETY_LINES) : 0U;
}

volatile u16 kfb_wait_lines;
/* SPI RAM work must not straddle the display start: wait for the display to pass if fewer lines remain */
static void kfb_safe(u8 need)
{
	u8 left = lines_left();
	if (left < need) {
		kfb_wait_lines += left;
		while (!post_display()) {}
	}
}

/* ---- SPI RAM services for the match ------------------------------------------------------ */

/* the sound: its clips' bytes (src/snd.c), read while snd_room() allows */
void snd_read(u8 bank, u16 pos, u8* d, u8 n)
{
	SpiRamSeqReadStart(bank, pos);
	while (n--) { *d++ = SpiRamSeqReadU8(); }
	SpiRamSeqReadEnd();
}
static u8 snd_room(void) { return lines_left() >= 3U; }
/* The match's sounds are queued (two at most an update) and started by the main loop: snd_play
** would otherwise run at the bottom of the match's deepest calls, where the stack is shortest. */
static u8 sfx_q[2] = { 0xFFU, 0xFFU };
void plat_sfx(u8 id) { if (sfx_q[0] == 0xFFU) { sfx_q[0] = id; } else { sfx_q[1] = id; } }
static void sfx_flush(void)
{
	if (sfx_q[0] != 0xFFU) { snd_play(sfx_q[0]); sfx_q[0] = 0xFFU; }
	if (sfx_q[1] != 0xFFU) { snd_play(sfx_q[1]); sfx_q[1] = 0xFFU; }
}

u8 plat_cold_rd(u16 off) { kfb_safe(2U); return SpiRamReadU8(0U, off); }
u8 plat_data_rd(u16 off) { kfb_safe(2U); return SpiRamReadU8(1U, SB2_SPI_DATA + off); }
void plat_data_rdn(u16 off, u8* dst, u8 n)
{
	kfb_safe(3U);
	SpiRamSeqReadStart(1U, SB2_SPI_DATA + off);
	while (n--) { *dst++ = SpiRamSeqReadU8(); }
	SpiRamSeqReadEnd();
}

/* Mode 748's sprite engine is off (m74cfg.h): its RAM tile limits and VRAM restore, for src/kfb.s */
volatile u8 m74_rtbase, m74_rtmax;
static void vram_restore(void)
{
	u8 i;
	for (i = 0U; i < PF_ROWS; i++) { memset(pfrow[i].data, 0, sizeof(pfrow[i].data)); }
}
void plat_cold_wr(u16 off, u8 v)
{
	kfb_safe(2U);
	SpiRamSeqWriteStart(0U, off);
	SpiRamSeqWriteU8(v);
	SpiRamSeqWriteEnd();
}

void plat_patch(u8 obj, u8 state)    /* a fixed object's state into the pitch map */
{                                    /* (a cell at a time: this runs deep in the match's calls) */
	u16 a = pgm_read_word(&sb2_patch[obj]), cell;
	u8  n, ns, k, t;
	kfb_safe(3U);
	SpiRamSeqReadStart(0U, a);
	n = SpiRamSeqReadU8();
	ns = SpiRamSeqReadU8();
	SpiRamSeqReadEnd();
	if (state >= ns) { return; }
	for (k = 0U; k < n; k++) {
		kfb_safe(4U);
		SpiRamSeqReadStart(0U, a + 2U + 2U * k);
		t = SpiRamSeqReadU8(); cell = (u16)t | ((u16)SpiRamSeqReadU8() << 8);
		SpiRamSeqReadEnd();
		t = SpiRamReadU8(0U, a + 2U + 2U * n + (u16)state * n + k);
		SpiRamSeqWriteStart(0U, KFM_SPI_MAP + cell);
		SpiRamSeqWriteU8(t);
		SpiRamSeqWriteEnd();
	}
}

/* ---- scrolling --------------------------------------------------------------------------- */

static s16 cam_x, cam_y;
static s16 pf_log_top, pf_log_bot;
static u8  text_mode;               /* title / result: the playfield rows show the text page */

static void bg_move(void)
{
	u8 i;
	if (text_mode) {
		for (i = 0U; i < PF_ROWS; i++) {
			pfrow[i].config    = 0U;
			pfrow[i].bg_addr   = SB2_SPI_TEXT + 32U * (i + 2U);
			pfrow[i].t0_addr_h = KFM_HUD_TILES >> 8;
			pfrow[i].t1_addr_h = KFM_TXT_T1;     /* (the glyphs ' and #: SB2_TILE_APOS, SB2_TILE_HASH) */
		}
		rowsel[2] = PF_LOG_BASE;
		pf_log_top = PF_LOG_BASE; pf_log_bot = PF_LOG_BASE + PF_LINES;
		return;
	}
	{
		u8  xshift = (u8)cam_x & 7U;
		u16 xtile = (u16)cam_x >> 3;
		u8  wr0 = (u8)((u16)cam_y >> 3);
		for (i = 0U; i < PF_ROWS; i++) {
			u8 wr = wr0 + i, t;
			if (wr >= SB2_MAP_ROWS) { wr = SB2_MAP_ROWS - 1U; }
			t = pgm_read_byte(&sb2_row_t0[wr]);
			pfrow[i].config    = (u8)(xshift << 4);
			pfrow[i].bg_addr   = KFM_SPI_MAP + (u16)wr * SB2_MAP_W + xtile;
			pfrow[i].t0_addr_h = t;
			pfrow[i].t1_addr_h = (u8)(t + 0x10U);
		}
		rowsel[2]  = (u8)(PF_LOG_BASE + ((u8)cam_y & 7U));
		pf_log_top = PF_LOG_BASE + ((u8)cam_y & 7U);
		pf_log_bot = pf_log_top + PF_LINES;
	}
}

/* ST arena pixels -> scaled arena pixels */
/* (16-bit: |x| * 3 < 32768 for the whole arena; a 32-bit division here cost ~600 cycles a call) */
#define SXW(x) ((s16)((s16)(x) * SB2_SX_NUM) / SB2_SX_DEN)
#define SYW(y) ((s16)((s16)(y) * SB2_SY_NUM) / SB2_SY_DEN)

static void camera(void)             /* the display follows the original's view (its centre) */
{
	cam_x = SXW(mt.scrollx + 160) - SCREEN_W / 2;
	cam_y = SYW(mt.scrolly + 92) - PF_LINES / 2;
	if (cam_x < 0) { cam_x = 0; }
	if (cam_x > CAM_X_MAX) { cam_x = CAM_X_MAX; }
	if (cam_y < 0) { cam_y = 0; }
	if (cam_y > CAM_Y_MAX) { cam_y = CAM_Y_MAX; }
}

/* ---- the blitter's C front end (KungFUze's kfb_draw) -------------------------------------- */

typedef struct { u8 rows; u8 line4; u8 xbase; u8 flip; u16 ptr; u8 stride2; u8 dmax; } kfb_ctx_t;
kfb_ctx_t kfb_ctx;
volatile u16 kfb_bad;
extern const u8 kfb_mask[];
extern void kfb_rows(void);
extern void kfb_alloc(void);
typedef struct { u8 tr0; u8 nb; u8 w; s8 c0; s8 bmin[10]; s8 bmax[10]; u8 trmax; } kfb_actx_t;
kfb_actx_t kfb_actx;
#define KFB_MAXB 5U
#define KFB_MAXW 4U
u16 kfb_grid[KFB_MAXB * KFB_MAXW];
u8  kfb_scratch[32];
u8  kfb_rtno;
volatile u16 kfb_rt_drop;
static u8 blit_count;

static struct { s8 top; u8 rows; u8 bank; u16 a0, a1; u16 n0, n1; } md;
static u8 kfb_snb;
static s8 kfb_sa[2U * KFB_MAXB];

static void kfb_draw(s16 x, s16 y)
{
	u8  rows = md.rows;
	s16 ytop = y + md.top;
	s16 vx   = x + (cam_x & 7);
	s16 tr0;
	s8  c0 = 127, c1 = -128;
	u8  est_alloc, est_stream, cells_need;
	s8* bmin = kfb_actx.bmin;
	s8* bmax = kfb_actx.bmax;
	u8  nb, b, w;

	if (vx <= -40 || vx >= 232) { return; }
	tr0 = ytop >> 3;
	nb  = kfb_snb;
	{
		const s8* sa = kfb_sa;
		u16 base = (u16)(vx + 64);
		for (b = 0U; b < nb; b++, sa += 2) {
			s8 a0 = sa[0], a1 = sa[1], lo, hi;
			if (a0 > a1) { bmin[b] = 127; bmax[b] = -128; continue; }
			lo = (s8)((u8)((base + a0) >> 3) - 8U); hi = (s8)((u8)((base + a1) >> 3) - 8U);
			bmin[b] = lo; bmax[b] = hi;
			if (lo < c0) { c0 = lo; }
			if (hi > c1) { c1 = hi; }
		}
	}
	if (c0 > c1) { return; }
	w = (u8)(c1 - c0 + 1);
	if (w > KFB_MAXW || nb > KFB_MAXB) { kfm_dropped++; return; }
	{
		u16 n = ((u8)vx & 1U) ? md.n1 : md.n0;
		u16 cells = 0U;
		for (b = 0U; b < nb; b++) {
			u8 tr = (u8)(tr0 + b);
			s8 lo = bmin[b], hi = bmax[b];
			if (lo <= hi && tr >= 4U && tr < 4U + PF_ROWS) {
				const u8* d;
				u8 k;
				if (lo < 0) { lo = 0; }
				if (hi > 24) { hi = 24; }
				if (lo > hi) { continue; }
				d = pfrow[tr - 4U].data + (u8)lo;
				for (k = (u8)(hi - lo) + 1U; k; k--) { cells += (u8)((u8)~*d++ >> 7); }
			}
		}
		cells_need = (u8)cells;
		est_alloc  = (u8)(((u32)(u16)((u16)cells * 240U + 1700U + 1799U) * 37U) >> 16);
		est_stream = (u8)(((u32)(u16)(n * (18U + KFB_SPI_PAD) + (u16)rows * 20U + 300U + 1599U) * 41U) >> 16);
	}
	if (bench_deadline != 0U && lines_left() < est_alloc + est_stream + 1U) { kfm_dropped++; return; }
	if (cells_need > (u8)(m74_rtmax - kfb_rtno)) { kfm_dropped++; return; }   /* whole or not at all */
	kfb_safe(est_alloc + 1U);
	kfb_actx.tr0   = (u8)tr0;
	kfb_actx.nb    = nb;
	kfb_actx.w     = w;
	kfb_actx.c0    = c0;
	kfb_actx.trmax = 3U + PF_ROWS;
	kfb_alloc();
	{
		u8  p   = (u8)vx & 1U;
		u16 a   = p ? md.a1 : md.a0;
		s16 xb  = (vx - (s16)p) >> 1;
		kfb_ctx.rows    = rows;
		kfb_ctx.line4   = ((u8)ytop & 7U) << 2;
		kfb_ctx.xbase   = (u8)(xb - (s16)c0 * 4);
		kfb_ctx.flip    = 0U;
		kfb_ctx.ptr     = (u16)(&kfb_grid[0]);
		kfb_ctx.stride2 = w * 2U;
		kfb_ctx.dmax    = w * 4U - 1U;
		if (lines_left() < est_stream + 1U) { kfm_dropped++; return; }   /* (the allocation ran long: the tiles
		                                                                     show the background; never wait) */
		kfs_stream(md.bank, a);
		kfb_rows();
		kfs_end();
		blit_count++;
	}
}

/* one frame of a sprite set, colour 0 / 1, its top left at screen x, logical line y */
static void sprite(u16 recs, u8 recsz, u8 blk, u8 idx, u8 colour, s16 x, s16 y, u8 fw)
{
	u16 rec = recs + (u16)idx * recsz;
	u8 b, ph;
	s16 ytop;
	if (x <= -(s16)fw || x >= SCREEN_W) { return; }
	if (y >= pf_log_bot || y + 32 <= pf_log_top) { return; }
	if (bench_deadline != 0U && lines_left() < 8U) { kfm_dropped++; return; }
	kfb_safe(3U);
	SpiRamSeqReadStart(0U, rec);
	md.top = (s8)SpiRamSeqReadU8();
	md.rows = SpiRamSeqReadU8();
	b = SpiRamSeqReadU8(); md.n0 = (u16)b | ((u16)SpiRamSeqReadU8() << 8);
	b = SpiRamSeqReadU8(); md.n1 = (u16)b | ((u16)SpiRamSeqReadU8() << 8);
	if (colour) { SpiRamSeqReadU8(); SpiRamSeqReadU8(); SpiRamSeqReadU8(); }
	md.bank = SpiRamSeqReadU8();
	b = SpiRamSeqReadU8(); md.a0 = (u16)b | ((u16)SpiRamSeqReadU8() << 8);
	SpiRamSeqReadEnd();
	md.a1 = md.a0 + md.n0;
	if (md.rows == 0U) { return; }
	ytop = y + md.top;
	if (ytop >= pf_log_bot || ytop + md.rows <= pf_log_top) { return; }
	ph = (u8)ytop & 7U;
	kfb_safe(2U);
	SpiRamSeqReadStart(0U, rec + 12U + (u16)ph * blk);
	kfb_snb = SpiRamSeqReadU8();
#ifdef SB2_STATS
	if (kfb_snb != (u8)((ph + md.rows - 1U) / 8U + 1U) || kfb_snb > KFB_MAXB) {   /* (a check of the data) */
		SpiRamSeqReadEnd(); kfm_dropped++; kfb_bad++; return;
	}
#endif
	for (b = 0U; b < 2U * kfb_snb; b++) { kfb_sa[b] = (s8)SpiRamSeqReadU8(); }
	SpiRamSeqReadEnd();
	kfb_draw(x, y);
}

/* ---- drawing the match --------------------------------------------------------------------- */
/*
 * Sprites are numbered: 0-17 players, 18-19 medics, 20 ball, 21-22 the players' markers, 23-24 the
 * goal post marks, 25-31 tokens, equipment and coins, 32 the launcher's big ball. Before drawing,
 * those that fit the RAM tiles are chosen (sel[]): the ball, the two input players, their markers,
 * the ball's holder, the big ball and the medics first, then the rest from a starting point that
 * moves on every frame, so in a crowd the ones left out take turns (flicker, not missing limbs).
 * Then they are drawn in the original's order.
 */
#define N_SPR 33U
static u8 sel[5];                    /* chosen this frame (bits) */
static u8 rot;
#ifdef SB2_STATS
static u8 onscreen_count;
#endif
static u8 shown[5];                  /* drawn last frame (bits): the others are chosen first */
#define SHOWN(i) (shown[(i) >> 3] & (u8)(1U << ((i) & 7U)))
#define SEL(i) (sel[(i) >> 3] & (u8)(1U << ((i) & 7U)))

static ent_t mark;                   /* a marker's or a goal post mark's position */

/* sprite i: its entity, set (0 players, 1 entities, 2 big ball), sprite index, colour, size (ST) */
static ent_t* spr_info(u8 i, u8* set, u8* idx, u8* col, u8* wh)
{
	ent_t* e;
	*set = 1U; *col = 0U; *wh = 16U;
	if (i < 20U) {
		e = (i < NPL) ? &pl[i].e : &ent[E_MEDIC1 + i - NPL];
		*set = 0U; *idx = e->spr; *col = (e->flags & F_TEAM1) ? 1U : 0U; *wh = 32U;
		return e;
	}
	if (i == 20U) { e = &ent[E_BALL]; *idx = (u8)(e->spr + ((e->flags & F_TEAM1) ? 11U : 0U)); return e; }
	if (i <= 22U) {                  /* markers */
		u8 k = (u8)(i - 21U), p = k ? mt.in2 : mt.in1;
		if ((mt.flags & M_PAUSED) || (ind_vis & 1U) || (k && (pl[p].e.flags & F_INVIS))) { return 0; }
		mark.x = pl[p].e.x; mark.y = pl[p].e.y + pl[p].e.oy - 24 + 3; mark.ox = 0; mark.oy = 0; mark.flags = 0U;
		*idx = k ? 27U : 33U;
		if (mt.holder == p) { *idx = (u8)((k ? 22U : 28U) + at_rd(p, A_POS)); }
		return &mark;
	}
	if (i <= 24U) {                  /* goal post marks: at the edge of the view nearer the goal */
		if ((mt.flags & M_PAUSED) || (ind_vis & 4U)) { return 0; }
		mark.x = (i == 24U) ? 368 : 272;
		mark.y = (mt.scrolly <= 484) ? mt.scrolly + 8 : mt.scrolly + 190;
		mark.ox = 0; mark.oy = 0; mark.flags = 0U;
		*idx = 34U;
		return &mark;
	}
	if (i < 32U) {
		static const u8 it[7] PROGMEM = { E_TOKEN1, E_TOKEN2, E_EQUIP, E_COIN1, E_COIN2, E_COIN3, E_COIN4 };
		e = &ent[pgm_read_byte(&it[i - 25U])];
		*idx = e->spr;
		return e;
	}
	e = &ent[E_HILAUNCH]; *set = 2U; *idx = e->spr; *wh = 32U;
	return e;
}

static s16 spr_x, spr_y;
static u8 spr_place(ent_t* e, u8 wh)  /* screen position (top left); 0: not on the screen */
{
	s16 X = e->x + e->ox - wh / 2, Y = e->y + e->oy - wh / 2;
	if (e->flags & F_INVIS) { return 0U; }
	spr_x = SXW(X) - cam_x;
	spr_y = SYW(Y) - (cam_y & ~7) + PF_LOG_BASE;
	if (spr_x <= -SET_PL_W || spr_x >= SCREEN_W || spr_y >= pf_log_bot || spr_y + SET_PL_H <= pf_log_top) { return 0U; }
	return 1U;
}

/* The choice charges a sprite only for the screen cells (RAM tiles) no sprite chosen before it
** covers: the blitter shares a cell between the sprites that overlap it, so in a crowd (where it
** matters) a whole box each overcounts a lot. The cells taken are a 32 x 32 bit map in the RAM
** tiles' top 128 bytes: nothing is drawn yet while the sprites are chosen. */
#define OCC ((u8*)(KFM_SRAM_TOP - 128U))
static u8 budget;
static void choose(u8 i)
{
	u8 set, idx, col, wh, fw, fh, n = 0U, k, c, r, *o, bit;
	s16 x0, y0, x1, y1;
	ent_t* e;
	if (SEL(i)) { return; }
	e = spr_info(i, &set, &idx, &col, &wh);
	if (!e || !spr_place(e, wh)) { return; }
	fw = (set == 1U) ? SET_EN_W : SET_PL_W;
	fh = (set == 1U) ? SET_EN_H : SET_PL_H;
	x0 = spr_x + (cam_x & 7); y0 = spr_y;
	x1 = (x0 + fw - 1) >> 3; y1 = (y0 + fh - 1) >> 3; x0 >>= 3; y0 >>= 3;
	if (x0 < 0) { x0 = 0; }
	if (y0 < 0) { y0 = 0; }
	if (x1 > 31) { x1 = 31; }
	if (y1 > 31) { y1 = 31; }
	if (x1 < x0 || y1 < y0) { return; }   /* (wholly off the left or top edge: x1 or y1 is -1, and as a u8
	                                         loop bound 255 would never end) */
	for (k = 0U; k < 2U; k++) {        /* count the new cells; then, if they fit, take them */
		for (r = (u8)y0; r <= (u8)y1; r++) {
			for (c = (u8)x0; c <= (u8)x1; c++) {
				o = &OCC[r * 4U + (c >> 3)]; bit = (u8)(1U << (c & 7U));
				if (!(*o & bit)) { if (k) { *o |= bit; } else { n++; } }
			}
		}
		if (k == 0U) { if (n > budget) { return; } budget -= n; }
	}
	sel[i >> 3] |= (u8)(1U << (i & 7U));
}

static void draw_spr(u8 i)
{
	u8 set, idx, col, wh, b;
	ent_t* e;
	if (!SEL(i)) { return; }
	e = spr_info(i, &set, &idx, &col, &wh);
	if (!e || !spr_place(e, wh)) { return; }
	b = blit_count;
	if (set == 0U) {
#ifdef SB2_STATS
		onscreen_count++;
#endif
		sprite(SET_PL_REC, SET_PL_RECSZ, SET_PL_BLK, idx, col, spr_x, spr_y, SET_PL_W);
	} else if (set == 1U) {
		sprite(SET_EN_REC, SET_EN_RECSZ, SET_EN_BLK, idx, 0U, spr_x, spr_y, SET_EN_W);
	} else {
		sprite(SET_BB_REC, SET_BB_RECSZ, SET_BB_BLK, idx, 0U, spr_x, spr_y, SET_BB_W);
	}
	if (blit_count != b) { shown[i >> 3] |= (u8)(1U << (i & 7U)); }
}

static u8 order[NPL + 2];

static void draw_players(void) { u8 i; for (i = 0U; i < NPL + 2U; i++) { draw_spr(order[i]); } }

static void draw_match(void)
{
	u8 i, j, d, k;
	blit_count = 0U;
#ifdef SB2_STATS
	onscreen_count = 0U;
#endif
	/* choose */
	memset(sel, 0, sizeof(sel));
	memset(OCC, 0, 128U);
	budget = m74_rtmax;
	choose(20U);
	choose(mt.in1); choose(mt.in2);
	choose(21U); choose(22U);
	if (mt.holder < NPL) { choose(mt.holder); }
	choose(32U); choose(18U); choose(19U);
	rot = (u8)((rot + 7U) % N_SPR);
	for (k = 0U; k < 2U; k++) {        /* those left out last frame first, then the rest */
		for (i = 0U, j = rot; i < N_SPR; i++) { if (k || !SHOWN(j)) { choose(j); } if (++j == N_SPR) { j = 0U; } }
	}
	memset(shown, 0, sizeof(shown));
	/* OrderPlayersAndMedics: by y (falling players 16 higher), stable */
	for (i = 0U; i < NPL + 2U; i++) {
		ent_t* e = (i < NPL) ? &pl[i].e : &ent[E_MEDIC1 + i - NPL];
		s16 y = e->y - ((e->flags & F_FALL) ? 16 : 0);
		for (j = i; j > 0U; j--) {
			u8 o = order[j - 1U];
			ent_t* f = (o < NPL) ? &pl[o].e : &ent[E_MEDIC1 + o - NPL];
			if (f->y - ((f->flags & F_FALL) ? 16 : 0) <= y) { break; }
			order[j] = o;
		}
		order[j] = i;
	}
	for (i = 25U; i < 32U; i++) { draw_spr(i); }
	/* the drawing order of the ball and the players (Match.DrawSprites) */
	{
		ent_t* b = &ent[E_BALL];
		u8 moving = (b->vx != 0 || b->vy != 0);
		if (mt.injured != ID_NONE) { d = moving ? 1U : 2U; }
		else if (mt.holder == ID_NONE || mt.holder == ID_E(E_CENTRE)) { d = (b->spr > 2U) ? 1U : (moving ? 1U : 2U); }
		else {
			ent_t* h = ent_of(mt.holder);
			d = (!(h->flags & F_JUMP)) ? 1U : ((h->dir < 3U || h->dir > 5U) ? 2U : 1U);
		}
	}
	if (d == 1U) { draw_players(); draw_spr(20U); } else { draw_spr(20U); draw_players(); }
	for (i = 21U; i < 25U; i++) { draw_spr(i); }
	draw_spr(32U);
#ifdef SB2_STATS
	kfm_stats.onscreen = onscreen_count;
	if (onscreen_count > kfm_stats.onscreen_max) { kfm_stats.onscreen_max = onscreen_count; }
#endif
}

/* ---- text: HUD rows (text page rows 0-1) and the title / result screens ------------------- */

static u8 font_tile(char ch, u8 green)
{
	u8 i;
	if (ch >= '0' && ch <= '9')      { i = 1U + (u8)(ch - '0'); }
	else if (ch >= 'A' && ch <= 'Z') { i = 11U + (u8)(ch - 'A'); }
	else if (ch == '-')              { i = 37U; }
	else if (ch == '\'')             { i = SB2_TILE_APOS; }
	else if (ch == '#')              { i = SB2_TILE_HASH; }
	else                             { i = 0U; }
	(void)green;
	return i;
}

static u8 text_col, text_row;
static void text_at(u8 row, u8 col)
{
	kfb_safe(6U);
	text_col = col;
	text_row = row;
	SpiRamSeqWriteStart(0U, SB2_SPI_TEXT + 32U * row + col);
}
static void text_end(void) { SpiRamSeqWriteEnd(); }
static void text_ch(char ch, u8 green) { if (text_col < 32U) { SpiRamSeqWriteU8(font_tile(ch, green)); text_col++; } }
static void text_d(u16 off, u8 n)     /* text from the data tables in SPI RAM (between writes: its own read) */
{
	char buf[24];
	u8 i, c = text_col;
	SpiRamSeqWriteEnd();
	plat_data_rdn(off, (u8*)buf, n);
	text_at(text_row, c);
	for (i = 0U; i < n; i++) { text_ch(buf[i], 0U); }
}
#define TEAM_SHORT(t) (D_TEAM_SHORT + (u16)(t) * 10U)
#define TEAM_FULL(t)  (D_TEAM_FULL + (u16)(t) * 16U)
static void text_num(u16 v, u8 digits, u8 green)
{
	char d[5];
	u8 i;
	for (i = 0U; i < digits; i++) { d[digits - 1U - i] = (char)('0' + (v % 10U)); v /= 10U; }
	for (i = 0U; i < digits; i++) { text_ch(d[i], green); }
}
static void text_fill(u8 n) { while (n--) { text_ch(' ', 0U); } }
#define MSG(k) (D_MSG + (u16)(k) * 24U)        /* the fixed texts (SPI RAM: tools/sb2_build.py, MSGS) */

_Static_assert(PF_ROWS + 2 <= 24, "the text page's rows 24-31 hold the players' attributes");
static void text_clear(void)
{
	u8 r;
	for (r = 0U; r < 24U; r++) { text_at(r, 0U); text_fill(32U); text_end(); }   /* (rows 24-31: SB2_SPI_AT) */
}

static void hud_bar(u8 health)       /* four blocks: 32 points each */
{
	u8 k, n = (u8)((health + 16U) / 32U);
	for (k = 0U; k < 4U; k++) {
		SpiRamSeqWriteU8((k < n) ? (u8)SB2_TILE_BAR : 0U);
		text_col++;
	}
}

static void hud_write(void)
{
	u8 h1 = plat_cold_rd(SB2_SPI_AT + mt.in1 * 11U + A_HEALTH), h2 = plat_cold_rd(SB2_SPI_AT + mt.in2 * 11U + A_HEALTH);
	text_at(0U, 0U);
	text_d(TEAM_SHORT(mt.team[0]), 10U);
	text_fill(4U);
	text_d(TEAM_SHORT(mt.team[1]), 10U);
	text_end();
	text_at(1U, 0U);
	if (mt.flags & M_PAUSED) {
		u8 t = mt.text;
		text_num(mt.score[0], 3U, 1U); text_ch(' ', 0U);
		if (mt.flags & M_INJURED) {
			text_d(D_POSNAME + (mt.injured % 9U) * 10U, 10U); text_d(MSG(MSG_H_HURT), 6U);
		} else {
			static const u8 hm[8] PROGMEM = { MSG_H_GOAL, MSG_H_READY, MSG_H_READY, MSG_H_OWN,   /* by mt.text */
			                                  MSG_H_GOAL, MSG_H_GOAL, MSG_H_HALF, MSG_H_OVER };
			text_d(MSG(pgm_read_byte(&hm[t & 7U])), 16U);
		}
		text_ch(' ', 0U); text_num(mt.score[1], 3U, 1U);
	} else {
		text_num(mt.score[0], 3U, 1U); text_ch(' ', 0U);
		hud_bar(h1);
		text_fill(3U); text_num(mt.legtime, 2U, 1U); text_fill(3U);
		hud_bar(h2);
		text_ch(' ', 0U); text_num(mt.score[1], 3U, 1U);
	}
	text_fill(4U);
	text_end();
}

/* ---- screens ---------------------------------------------------------------------------- */

static u8  opp = 1U;                 /* the opponents (team number) */
static u16 idle;
static u8  demo;

static u8  players2;                 /* the title's choice: a two-player game */

/* a screen: (row, message) pairs from a table (255 ends it) */
static void screen(const u8* t)
{
	u8 r;
	text_clear();
	while ((r = pgm_read_byte(t)) != 255U) { text_at(r, 0U); text_d(MSG(pgm_read_byte(t + 1)), 24U); text_end(); t += 2; }
}

static void title_draw(void)
{
	static const u8 rows[] PROGMEM = { 0, MSG_TITLE1, 1, MSG_TITLE2, 3, MSG_BITMAP, 5, MSG_PORT1, 6, MSG_PORT2,
	                                   7, MSG_PORT3, 8, MSG_PORT4, 13, MSG_VS,
	                                   16, MSG_KEYS1, 17, MSG_KEYS2, 19, MSG_START, 255 };
	screen(rows);
	text_at(10U, 0U); text_d(MSG(players2 ? MSG_TWOP : MSG_ONEP), 24U); text_end();
	text_at(12U, 2U); text_d(TEAM_FULL(0), 16U); text_end();
	text_at(14U, 1U); text_ch('-', 0U); text_d(TEAM_FULL(opp), 16U); text_ch('-', 0U); text_end();
}

static void result_draw(void)
{
	static const u8 rows[] PROGMEM = { 2, MSG_OVER, 18, MSG_START, 255 };
	u8 w = (mt.score[0] > mt.score[1]) ? 0U : 1U;
	screen(rows);
	for (w = 0U; w < 2U; w++) {
		text_at((u8)(6U + 2U * w), 2U); text_d(TEAM_FULL(mt.team[w]), 16U); text_ch(' ', 0U); text_num(mt.score[w], 3U, 1U); text_end();
	}
	if (mt.score[0] != mt.score[1]) {
		text_at(11U, 2U); text_d(TEAM_FULL(mt.team[(mt.score[0] > mt.score[1]) ? 0U : 1U]), 16U); text_end();
		text_at(12U, 0U); text_d(MSG(MSG_WIN), 24U); text_end();
	} else {
		text_at(11U, 0U); text_d(MSG(MSG_DRAW), 24U); text_end();
	}
}

static void match_start(u8 cpu1, u8 team2, u8 legdur)
{
	text_clear();
	text_mode = 0U;
	match_init(0U, team2, cpu1, (u8)(cpu1 | !players2), legdur, ((u32)vcount << 16) ^ idle ^ ((u32)opp << 8));
	game_state = 1U;
	hud_write();
}

/* a joypad to the match's input bits (1 up, 2 down, 4 left, 8 right, 0x80 button): the button
** is latched on a press (until the next logic tick reads it) and cleared on release */
static u8 pad_input(u8 old, u16 pad, u16 hit, u8* latch)
{
	u8 in = (u8)(old & 0x80U);
	if (pad & BTN_UP) { in |= 1U; }
	if (pad & BTN_DOWN) { in |= 2U; }
	if (pad & BTN_LEFT) { in |= 4U; }
	if (pad & BTN_RIGHT) { in |= 8U; }
	if (hit & (BTN_A | BTN_B | BTN_X | BTN_Y)) { *latch = 1U; }
	if (!(pad & (BTN_A | BTN_B | BTN_X | BTN_Y))) { in &= 0x7FU; }
	return in;
}

/* ---- main -------------------------------------------------------------------------------- */

int main(void)
{
	u8  i;
	u8* pal = (u8*)(m74_paddr);
	u16 rtstart, pad_prev = 0U, pad2_prev = 0U, pad2, hit2;
	u8  logic_acc = 0U, btn_latch = 0U, btn_latch2 = 0U, paused = 0U;

	UCSR0B = 0U; EIMSK = 0U; PCICR = 0U;
	m74_config = 0U;
	SetRenderingParameters(FIRST_LINE, KFM_LINES);
	memset((void*)&pfrow[0], 0, (u16)(&__heap_start) - (u16)(&pfrow[0]));
	rtstart = ((u16)(&__heap_start) + 31U) & ~31U;
	m74_rtbase = (u8)((rtstart - 0x100U) >> 5);
	m74_rtmax  = (u8)((KFM_SRAM_TOP - rtstart) >> 5);
#ifdef SB2_STATS
	kfm_stats.rtbase = m74_rtbase;
	kfm_stats.rtmax  = m74_rtmax;
	kfm_stats.vblank_lines = VBLANK_LINES;
#endif
	SetUserPostVsyncCallback(&on_vsync);
	for (i = 0U; i < KFB_MAXB * KFB_MAXW; i++) { kfb_grid[i] = (u16)kfb_scratch; }
	if ((u16)(&kfm_rom[0]) != KFM_ROM_BASE) { fail(7U, 0xC0U); }

	load_spiram((u8*)rtstart);
	snd_init();

	for (i = 0U; i < 2U; i++) {
		hudrow[i].config    = 0U;
		hudrow[i].bg_addr   = SB2_SPI_TEXT + 32U * i;
		hudrow[i].t0_addr_h = KFM_HUD_TILES >> 8;
		hudrow[i].t1_addr_h = KFM_TXT_T1;
	}
	m74_rows   = (u16)(&rowsel[0]);
	m74_vaddr  = (u16)(&vrow_rom[0]);
	for (i = 0U; i < 16U; i++) { pal[i] = pgm_read_byte(KFM_PAL_HUD + i); }

	text_mode = 1U;
	title_draw();
	bg_move();
	m74_config = 0U;
	vram_restore();
	m74_config = M74_CFG_ENABLE;
	WaitVsync(2U);

	while (1) {
		u16 pad, hit, cl;
		u8  late;
		u16 wait0, waited;
		when_t t0, t1;
		static u8 vlast;
		while (!post_display()) {}
		ClearVsyncFlag();
#ifdef SB2_STATS
		t0 = now();
		wait0 = kfb_wait_lines;
#else
		(void)t0; (void)t1; (void)wait0; (void)waited; (void)cl; (void)late; (void)vlast;
#endif
#ifdef SB2_STATS
		kfm_stats.updates++;
#endif

		pad = ReadJoypad(0U);
		hit = pad & ~pad_prev;
		pad_prev = pad;
		pad2 = ReadJoypad(1U);
		hit2 = pad2 & ~pad2_prev;
		pad2_prev = pad2;
		vram_restore();
		kfb_rtno = 0U;
		snd_fill(&snd_room);                           /* the sound queue: topped up at the frame's start */

		if (game_state == 0U) {                        /* title */
			if (hit & (BTN_LEFT | BTN_RIGHT | BTN_UP | BTN_DOWN)) {
				if (hit & (BTN_UP | BTN_DOWN)) { players2 ^= 1U; }
				else { opp = (hit & BTN_RIGHT) ? (u8)(opp % 15U + 1U) : (u8)((opp + 13U) % 15U + 1U); }   /* 1-15 */
				title_draw();
				idle = 0U;
			}
			idle++;
			if (hit & BTN_START) { demo = 0U; match_start(0U, opp, 90U); }
			else if (idle > 1200U || game_demo_frames) {           /* 20 s: a demo match */
				demo = 1U;
				players2 = 0U;
				match_start(1U, (u8)(1U + (vcount % 15U)), game_demo_frames ? game_demo_frames : 20U);
				game_demo_frames = 0U;
			}
		} else if (game_state == 1U) {                 /* match */
			if (demo && (hit & BTN_START)) { game_state = 0U; text_mode = 1U; title_draw(); idle = 0U; }
			else {
				if ((hit | (players2 ? hit2 : 0U)) & BTN_START) { paused ^= 1U; }
				if (!demo) {
					mt_input1 = pad_input(mt_input1, pad, hit, &btn_latch);
					if (players2) { mt_input2 = pad_input(mt_input2, pad2, hit2, &btn_latch2); }
				}
				logic_acc += 25U;
				if (logic_acc >= 60U && !paused) {
					when_t a, b;
					u8 dd;
					u16 ll;
					logic_acc -= 60U;
					if (btn_latch) { mt_input1 |= 0x80U; btn_latch = 0U; }
					if (btn_latch2) { mt_input2 |= 0x80U; btn_latch2 = 0U; }
#ifdef SB2_STATS
					a = now();
#endif
					match_tick();
					sfx_flush();
#ifdef SB2_STATS
					b = now();
					ll = cpu_lines_between(a, b, &dd);
					kfm_stats.logic_ticks++;
					kfm_stats.logic_lines = (ll > 255U) ? 255U : (u8)ll;
					if (kfm_stats.logic_lines > kfm_stats.logic_max) { kfm_stats.logic_max = kfm_stats.logic_lines; }
					kfm_stats.logic_sum += ll;
#else
					(void)a; (void)b; (void)dd; (void)ll;
#endif
					if (mt.over) { game_state = 2U; text_mode = 1U; result_draw(); idle = 0U; }
				} else if (logic_acc >= 60U) { logic_acc -= 60U; }
				if (game_state == 1U) {
					camera();
					bg_move();
					draw_match();
				}
			}
		} else {                                       /* result */
			idle++;
			if ((hit & BTN_START) || (demo && idle > 300U)) { game_state = 0U; title_draw(); idle = 0U; }
		}
		if (text_mode) { bg_move(); }

#ifdef SB2_STATS
		t1 = now();
		cl = cpu_lines_between(t0, t1, &late);
		kfm_stats.fields += (u8)(t0.v - vlast);
		vlast = t0.v;
		kfm_stats.cpu_lines = (cl > 255U) ? 255U : (u8)cl;
		if (kfm_stats.cpu_lines > kfm_stats.cpu_max) { kfm_stats.cpu_max = kfm_stats.cpu_lines; }
		kfm_stats.cpu_sum += cl;
		kfm_stats.late = late;
		if (late != 0U) { kfm_stats.late_count++; }
		kfm_stats.blits = blit_count;
		if (blit_count > kfm_stats.blits_max) { kfm_stats.blits_max = blit_count; }
		waited = kfb_wait_lines - wait0;
		(void)waited;
#endif
		snd_fill(&snd_room);                           /* (after the sprites: before the HUD's writes) */
		if (game_state == 1U && (mt.changed || (vcount & 15U) == 0U) && lines_left() >= 8U) {
			mt.changed = 0U;
			hud_write();
		}
		while (lines_left() > 12U) {}                  /* (the frame's work is done) */
		snd_fill(&snd_room);                           /* and again just before the display: 120 samples last 240 lines */
#ifdef SB2_STATS
		{
			u8 r, c, n = 0U;
			for (r = 0U; r < PF_ROWS; r++) {
				for (c = 0U; c < 25U; c++) { if (pfrow[r].data[c] & 0x80U) { n++; } }
			}
			kfm_stats.rt_used = n;
			if (n > kfm_stats.rt_max) { kfm_stats.rt_max = n; }
			if (n >= kfm_stats.rtmax) { kfm_stats.rt_full++; }
		}
#endif
		while (post_display() && !GetVsyncFlag()) {}
	}
}
