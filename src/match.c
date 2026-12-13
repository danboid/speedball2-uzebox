/*
 * Speedball 2 match engine for the Uzebox: a port of the C# remake "Speedball 2 - WIP 02"
 * (by its author, translated from the Atari ST game's 68000 code) to C for the AVR.
 *
 * Kept as close to the C# as the memory allows: the same functions (named after the original's
 * addresses), the same order of work, the same arithmetic. What differs:
 * - The ST memory the C# reads at run time (animation lists, tables) is extracted at build time
 *   into flash (gen/sb2_data.c); animation lists are byte lists in SPI RAM (D_OPS), addressed by offset.
 * - Player records are cut to what the match uses every update (44 bytes); the temporary
 *   attributes, equipment and statistics, and the persons' attributes, are in SPI RAM.
 * - _distanceToOpposingPlayers is kept halved in a byte.
 * - Drawing is main.c's: fixed objects (deck, domes, electrobounces, stars, multiplier lights) are
 *   drawn into the pitch map through plat_patch().
 * The C# remake's own gaps stay gaps (no replay, no fast forward, no sound).
 */
#include <avr/pgmspace.h>
#include <string.h>
#include "match.h"

match_pub_t mt;
pl_t  pl[NPL];
ent_t ent[N_ENTS];
u8 mt_input1, mt_input2;
u8 ind_vis;
u8 star_state[10];

#define IN_UP 1
#define IN_DOWN 2
#define IN_LEFT 4
#define IN_RIGHT 8
#define IN_BTN 0x80
#define DB_UP 1
#define DB_DOWN 2
#define DB_LEFT 4
#define DB_RIGHT 8

/* match state not needed outside */
static u8  ballspeed;                 /* _ballSpeedUnk */
static u8  dirA, dirB;                /* _dirBitsA, _dirBitsB */
static u8  flashA = 6, flashB = 2;
static s8  flashT;
static u8  tok_secs, tok_spr, tok_holder;
static s16 inj10x, inj10y, inj11x, inj11y;
static s8  injstate;
static u8  equip_floor, equip_left;
static u8  ebhits;                    /* _electrobouncedBallRemainingHits */
static u8  mult[2];                   /* ScoreMultipliers._team1, _team2 */
static u8  manim, manimi;             /* the animation (0-3) and its index */
static s16 morgx, morgy;
static u8  mult_spr[4];               /* A-D sprite indices; bit 7: invisible */
static u8  star_bits[2];
static s8  star_spr[2][5];
static u8  elight, elvis;             /* electrobounces: light timer, visible bits (1 left, 2 right) */
static u16 credits[2];
static u8  coins_credits = 100;
static u16 max_credits = 1100;
static u8  two_pl;                   /* a two-player game */
static u32 r1, r2;
static u8  dopp[9][9];                /* distance / 2 (saturated): team 1 player, team 2 player */
static u8  patch_last[N_PATCH];

/* Player.GetPresentationXY: the players' initial positions (the ST's records, in SPI RAM) */
static void pres_xy(u8 k, s16* x, s16* y)
{
	u8 v[4];
	plat_data_rdn(D_PL0 + (u16)k * 16U + 2U, v, 4U);
	*x = (s16)(v[0] | ((u16)v[1] << 8));
	*y = (s16)(v[2] | ((u16)v[3] << 8));
}

/* ---------------------------------------------------------------------------------- helpers */

__attribute__((noinline)) static pl_t* plp(u8 p) { return &pl[p]; }
ent_t* ent_of(u8 id) { return (id < NPL) ? &plp(id)->e : &ent[id - NPL]; }
#define E(id)       ent_of(id)
#define TEAM1(p)    (plp(p)->e.flags & F_TEAM1)
#define OWN(p)      (TEAM1(p) ? 0U : 9U)
#define OPP(p)      (TEAM1(p) ? 9U : 0U)
#define IDX(p)      ((p) < 9U ? (p) : (u8)((p) - 9U))
#define BALL        (&ent[E_BALL])

__attribute__((noinline)) static s16 iabs(s16 v) { return v < 0 ? -v : v; }

static u32 rnd_next(void)
{
	u16 d0A = (u16)(r1 >> 16), d0B = (u16)r1, d1A = (u16)(r2 >> 16), d1B = (u16)r2, d2B, t16;
	u32 t;
	u8 x;
	t = (u32)d0B << 1; x = (u8)((t >> 16) & 1U); d0B = (u16)t; d2B = d0B;
	t = (u32)d0B + d1B + x; x = (u8)((t >> 16) & 1U); d0B = (u16)t; d1B = d2B;
	t16 = d0A; d0A = d0B; d0B = t16; t16 = d1A; d1A = d1B; d1B = t16;
	d2B = d0B;
	t = (u32)d0B + d1B + x; d0B = (u16)t; d1B = d2B;
	t16 = d0A; d0A = d0B; d0B = t16; t16 = d1A; d1A = d1B; d1B = t16;
	r1 = ((u32)d0A << 16) | d0B;
	r2 = ((u32)d1A << 16) | d1B;
	return r1;
}
static u8  rnd8(void)  { return (u8)rnd_next(); }
__attribute__((noinline)) static u16 rnd16(void) { return (u16)rnd_next(); }

__attribute__((noinline)) static u16 vec_len(s16 a, s16 b)      /* CalcVectorLength */
{
	s16 d1;
	if (a < b) { s16 t = a; a = b; b = t; }
	d1 = a; a = b; a >>= 1; d1 += a; a >>= 1; b <<= 1;
	if (d1 >= b) {
		b <<= 1;
		if (d1 >= b) { b = a; b >>= 1; a += b; }
		d1 -= a;
	} else { a >>= 1; d1 -= a; }
	return (u16)d1;
}

__attribute__((noinline)) static u16 calc_vector(ent_t* e, s16 x, s16 y)   /* CalcVector */
{
	return vec_len(iabs(e->x - x), iabs(e->y + e->oy - y));
}

__attribute__((noinline)) static u8 dirbits_better(ent_t* e, s16 tx, s16 ty)   /* GetDirBitsToTargetBetter */
{
	s16 dx = tx - e->x, dy = ty - e->y;
	s16 ax = iabs(dx) / 2, ay = iabs(dy) / 2;
	u8 d = 0;
	if (dy > ax)  { d |= DB_DOWN; }
	if (dy < -ax) { d |= DB_UP; }
	if (dx > ay)  { d |= DB_RIGHT; }
	if (dx < -ay) { d |= DB_LEFT; }
	return d;
}

__attribute__((noinline)) static u8 dirbits_simple(ent_t* e, s16 tx, s16 ty)   /* GetDirBitsToTargetSimple */
{
	u8 d = 0;
	if (tx != e->x) { d |= (tx > e->x) ? DB_RIGHT : DB_LEFT; }
	if (ty != e->y) { d |= (ty > e->y) ? DB_DOWN : DB_UP; }
	return d;
}

__attribute__((noinline)) static s8 dir_of_bits(u8 d) { return (s8)pgm_read_byte(&sb2_dirbits[d & 15U]); }

__attribute__((noinline)) static void set_vel(ent_t* e, u8 dir, u8 v)        /* GetVelocityXYFromDir */
{
	e->vx = (s8)pgm_read_byte(&sb2_vel[v][dir & 7U][0]);
	e->vy = (s8)pgm_read_byte(&sb2_vel[v][dir & 7U][1]);
}

__attribute__((noinline)) static void set_ops_vel(ent_t* e, u8 tab, u8 v)    /* sub_F5A8_SetOpcodesAndVelocityFromDir */
{
	e->ops = pgm_read_word(&sb2_optab[tab][e->dir & 7U]);
	set_vel(e, e->dir, v);
}

__attribute__((noinline)) static u8 bonus_idx(u8 a) { return (u8)((a >= 100U) ? ((a - 100U) / 10U) : 0U); }

__attribute__((noinline)) static u16 unk_in_rect(ent_t* e, s16 x, s16 y, s16 dist)   /* UnkInRect */
{
	s16 dx = iabs(x - e->x);
	if (dx > dist) { return (u16)dx; }
	return (u16)iabs(y - e->y - e->oy);
}

__attribute__((noinline)) static u8 onscreen_m16(ent_t* e)                    /* IsOnscreen_Margin16 */
{
	s16 x = e->x - mt.scrollx, y = e->y - mt.scrolly;
	return (y >= 16 && y <= 168 && x >= 16 && x <= 304) ? 1U : 0U;
}

__attribute__((noinline)) static u8 is_onscreen(s16 x, s16 y)                 /* Match.IsOnscreen */
{
	s16 dy = y - mt.scrolly, dx = x - mt.scrollx;
	return (dy >= 0 && dy <= 184 && dx >= 0 && dx <= 320) ? 1U : 0U;
}

__attribute__((noinline)) static void set_onoff(ent_t* e)                     /* SetOnOffScreen */
{
	e->flags |= F_OFF;
	if (e->flags & F_INVIS) { return; }
	if (!is_onscreen(e->x, e->y)) { return; }
	e->flags &= (u8)~F_OFF;
}

__attribute__((noinline)) static void ball_speed_thr(u8 d0)                   /* SetBallSpeedFromThr */
{
	BALL->timer = d0 / 2U;
	ballspeed = (u8)(d0 / 4U + d0 / 8U + d0 / 16U);
}

static void inc_score(u8 side1, u8 value);
static void draw_scores(void) { mt.changed = 1U; }

/* The players' attributes are in SPI RAM (SB2_SPI_AT: 11 bytes a player), not in pl_t: 198 bytes of
** SRAM, 6 more RAM tiles for the sprites. About 36 reads a logic update. */
#define AT_ADDR(p, k) (SB2_SPI_AT + (u16)(p) * 11U + (k))
/* The position (0-4), read most (~27 times an update), also stays in SRAM: 3 bits a player */
static u8 posb[7];
__attribute__((noinline)) u8 at_rd(u8 p, u8 k)
{
	if (k == A_POS) {
		u8 b = (u8)(p * 3U), i = b >> 3;
		u16 w = posb[i];
		if (i < 6U) { w |= (u16)posb[i + 1U] << 8; }
		return (u8)(w >> (b & 7U)) & 7U;
	}
	return plat_cold_rd(AT_ADDR(p, k));
}
__attribute__((noinline)) static void at_wr(u8 p, u8 k, u8 v)
{
	if (k == A_POS) {
		u8 b = (u8)(p * 3U), i = b >> 3, sh = b & 7U;
		u16 m = (u16)7U << sh, w = posb[i];
		if (i < 6U) { w |= (u16)posb[i + 1U] << 8; }
		w = (u16)((w & ~m) | ((u16)(v & 7U) << sh));
		posb[i] = (u8)w;
		if (i < 6U) { posb[i + 1U] = (u8)(w >> 8); }
	}
	plat_cold_wr(AT_ADDR(p, k), v);
}

/* ------------------------------------------------------------------------------- Entity */

static void sub_F6DC_injured_init_medic(u8 p);

static void exec_op(u8 id)                          /* ExecuteOpcode */
{
	ent_t* e = E(id);
	u8 next;
	if (e->flags & F_INVIS) { return; }
	if (e->ops == 0xFFFFU) { return; }
	{	u8 two[2];                                   /* (the lists are in SPI RAM: one read for both) */
		plat_data_rdn(D_OPS + e->ops + e->op, two, 2U);
		e->spr = two[0];
		next = two[1];
	}
	e->op++;
	if (next == 0xFFU) { e->op = 0U; }
	else if (next == 0xFEU) { e->op--; }
	else if (next == 0xFBU) {                       /* injured */
		e->vx = 0; e->vy = 0;
		e->op--;
		e->flags &= (u8)~(F_JUMP | F_THROW | F_FALL | F_TACKLE);
		e->think = THINK_RTS;
		if (id < NPL) {
			if (at_rd(id, A_HEALTH) != 0U) { e->ops = OPS_5B72; e->op = 0U; e->flags &= (u8)~F_BUSY; }
			else { sub_F6DC_injured_init_medic(id); }
		}
	} else if (next == 0xFDU) {
		e->think = THINK_F212;
		if (id != mt.holder && !(e->flags & F_THROW)) { e->think = THINK_EB7A; }
		e->flags &= (u8)~(F_BUSY | F_JUMP | F_THROW | F_FALL | F_TACKLE);
	} else if (next == 0xFCU) { e->flags |= F_INVIS; e->op = 0U; }
}

static void coins_new_xy(u8 k)                      /* CalcItemCoinsNewTerrainXY: k 0-3 */
{
	ent_t* e = &ent[E_COIN1 + k];
	s16 x = 80 + (s16)(rnd16() & 224U), y;
	if (k != 0U && k != 2U) { x += 256; }
	y = 80 + (s16)(rnd16() & 480U);
	if (k >= 2U) { y += 512; }           /* IsItem34567: coins 3 and 4 */
	e->x = x; e->y = y;
}
static void init_coins(u8 k)
{
	coins_new_xy(k);
	ent[E_COIN1 + k].flags |= F_INVIS;
	ent[E_COIN1 + k].timer = (u8)(32U + (rnd8() & 31U));
}

static void init_token(u8 k)                        /* InitItemToken (k 0, 1) */
{
	ent_t* e = &ent[E_TOKEN1 + k];
	u8 s;
	e->x = 80 + (s16)(rnd16() & 480U);
	e->y = 80 + (s16)(rnd16() & 480U);
	if (k != 0U) { e->y += 512; }
	e->flags |= F_INVIS;
	for (;;) {
		u32 r = rnd_next();
		e->timer = (u8)(128U + ((u8)r & 127U));
		s = (u8)(55U + ((u8)(r >> 16) & 15U));
		if (s == 67U) { continue; }
		if (s == 56U && !two_pl) { continue; }  /* (reverse joystick: two-player games only) */
		if (s > 67U) { continue; }
		break;
	}
	e->spr = s;
}

static void init_equipment(void)                    /* InitItemEquipment */
{
	ent_t* e = &ent[E_EQUIP];
	u32 r;
	e->x = 80 + (s16)(rnd16() & 480U);
	e->y = 80 + (s16)(rnd16() & 992U);
	e->flags |= F_INVIS;
	r = rnd_next();
	e->timer = (u8)r;
	e->spr = (u8)(80U + ((u8)(r >> 16) & 7U));
	equip_floor = e->spr;
	equip_left = 2U;
}

static void move_walls(ent_t* e, s16 margin, u8 isball)   /* MoveAndHandleWallsAndBounce */
{
	u8 b = 0U;
	s8 v;
	if (e->flags & F_INVIS) { return; }
	v = e->vx;
	if ((640 - margin) < e->x) { b = 1U; e->x = 640 - margin; }
	else if (margin > e->x) { e->x = margin; b = 1U; }
	if (b && isball) { v = (s8)-v; e->dir = (u8)pgm_read_byte(&sb2_mirx[e->dir & 7U]); plat_sfx(SND_BOUNCE); }
	e->vx = v; e->x += v;
	b = 0U;
	v = e->vy;
	if ((1152 - margin) < e->y) { b = 1U; e->y = 1152 - margin; }
	else if (margin > e->y) { e->y = margin; b = 1U; }
	if (b && isball) { v = (s8)-v; e->dir = (u8)pgm_read_byte(&sb2_miry[e->dir & 7U]); e->timer -= e->timer / 2U; plat_sfx(SND_BOUNCE); }
	e->vy = v; e->y += v;
}

static void ball_velocity(void)                     /* UpdateBallVelocity */
{
	ent_t* b = BALL;
	s8 v;
	if (!(mt.flags & M_PAUSED) && mt.holder != ID_NONE) { return; }
	if (mt.flags & M_BALLMULT) { return; }
	if (b->vx == 0 && b->vy == 0) { b->flags &= (u8)~F_TEAM1; return; }
	if (b->vy != 0) {
		if (b->y < 48) { return; }
		if (b->y > 1104) { return; }
	}
	if (b->timer != 0U) {
		if (ballspeed <= b->timer) { b->timer--; return; }
		ballspeed = (u8)(ballspeed / 2U + ballspeed / 4U);
	}
	v = b->vx;
	if (v != 0) { v += (v > 0) ? -1 : 1; if (v != 0 || b->spr == 0U) { b->vx = v; } }
	v = b->vy;
	if (v != 0) { v += (v > 0) ? -1 : 1; if (v != 0 || b->spr == 0U) { b->vy = v; } }
	if (b->timer != 0U) { b->timer--; }
}

static void dist_ball(u8 from)                      /* UpdateDistanceBallToPlayers */
{
	ent_t* e = E(from);
	u8 p;
	for (p = 0U; p < NPL; p++) {
		plp(p)->dball = calc_vector(&plp(p)->e, e->x, e->y);
		set_onoff(&plp(p)->e);
	}
}

static void sub_EB7A(u8 p);
static void sub_DEA4(u8 p, s16* xo, s16* yo);

static u8 dist16(ent_t* e, u8 p)                    /* CalcDistanceToEntity_Lesser16 (<= 16) */
{
	ent_t* q = &plp(p)->e;
	if (q->flags & (F_FALL | F_JUMP)) { return 0U; }
	if (iabs(e->x - q->x) > 16) { return 0U; }
	if (iabs(e->y - q->y) > 16) { return 0U; }
	return (calc_vector(e, q->x, q->y) <= 16U) ? 1U : 0U;
}

/* ------------------------------------------------------------------------------- attributes */

static void at_reduce(u8 p, u8 k, u8 d) { s16 v = (s16)at_rd(p, k) - d; at_wr(p, k, (u8)((v <= 100) ? 100 : v)); }

static void init_attrs(u8 p)                        /* Player.InitAttributesAndStats */
{
	u8 k, t = TEAM1(p) ? 0U : 1U, ai = plat_data_rd(D_PLATTR + p);
	for (k = 0U; k < 11U; k++) { at_wr(p, k, plat_cold_rd(ATTR(t, ai, k))); }
	plat_cold_wr(COLD(p, 8), 0U);
	for (k = 11U; k < 16U; k++) { plat_cold_wr(COLD(p, k), 0U); }
}

static void backup_set(u8 p, u8 v)                  /* BackupAttributesAgrEtcAndSetValue */
{
	u8 k;
	for (k = 0U; k < 8U; k++) { plat_cold_wr(COLD(p, k), at_rd(p, A_AGR + k)); at_wr(p, A_AGR + k, v); }
}
static void restore_attrs(u8 p)
{
	u8 k;
	for (k = 0U; k < 8U; k++) { at_wr(p, A_AGR + k, plat_cold_rd(COLD(p, k))); plat_cold_wr(COLD(p, k), 0U); }
}

static void equip_helper(u8 p, u8 k)                /* EquipEquipment_Helper (k: 0 agr .. 7 int) */
{
	u8 a = at_rd(p, A_AGR + k);
	u8 tmp = plat_cold_rd(COLD(p, k));
	if (tmp != 0U) { plat_cold_wr(COLD(p, 10), a); plat_cold_wr(COLD(p, 9), tmp); plat_cold_wr(COLD(p, k), 250U); }
	else { plat_cold_wr(COLD(p, 9), a); }
	at_wr(p, A_AGR + k, 250U);
}
static void unequip_helper(u8 p, u8 k)
{
	u8 tmp = plat_cold_rd(COLD(p, k));
	if (tmp != 0U) { at_wr(p, A_AGR + k, plat_cold_rd(COLD(p, 10))); plat_cold_wr(COLD(p, k), plat_cold_rd(COLD(p, 9))); }
	else { at_wr(p, A_AGR + k, plat_cold_rd(COLD(p, 9))); }
}
static u8 equip_attr(u8 spr) { return (u8)((u8)pgm_read_byte(&sb2_equipattr[(u8)(spr - 80U) & 7U]) - 72U); }

static void sub_FF3A_unequip(u8 p)
{
	u8 es = plat_cold_rd(COLD(p, 8)), k;
	ent_t* q;
	if (es == 0U) { return; }
	q = &ent[E_EQUIP];
	q->flags &= (u8)~F_INVIS;
	q->x = (plp(p)->e.x & 0xFE0) + 16;
	q->y = (plp(p)->e.y & 0xFE0) + 16;
	equip_floor = es;
	k = equip_attr(es);
	if (k < 8U) { unequip_helper(p, k); }
	plat_cold_wr(COLD(p, 8), 0U);
	plat_cold_wr(COLD(p, 9), 0U);
	if (equip_left == 0U) { init_equipment(); }
}

static void sub_EEFC_hit_by_tackle(u8 p, u8 by)
{
	s16 d3 = ((s16)at_rd(by, A_POW) + 150 - at_rd(p, A_STA)) / 16;
	s16 h;
	u8 k;
	plat_sfx((u8)(SND_HIT + (p & 3U)));              /* (each player his own grunt, as the Amiga game) */
	if (d3 == 0) { d3 = 1; }
	h = (s16)at_rd(p, A_HEALTH) - d3;
	at_wr(p, A_HEALTH, (u8)((h < 0) ? 0 : h));
	d3 /= 2;
	if (d3 == 0) { d3 = 1; }
	for (k = A_AGR; k <= A_INT; k++) { at_reduce(p, k, (u8)d3); }
	sub_FF3A_unequip(p);
}

/* -------------------------------------------------------------------------------- Player */

__attribute__((noinline)) static u8 holder_is(u8 p) { return mt.holder == p; }

static void sub_F346_bonus_int(u8 p) { plp(p)->e.timer = pgm_read_byte(&sb2_bonus532[bonus_idx(at_rd(p, A_INT))]); }
static u8  bonus_int2(u8 p)          { return pgm_read_byte(&sb2_bonus542[bonus_idx(at_rd(p, A_INT))]); }
static u8  sub_DE88_bonus_spd(u8 p)  { return pgm_read_byte(&sb2_bonus562[bonus_idx(at_rd(p, A_SPD))]); }
static u16 sub_DE7E(u8 p)            { return (u16)at_rd(p, A_INT) * 2U; }
#define DOPP(p, j) ((u16)(((p) < 9U) ? dopp[p][j] : dopp[j][(p) - 9U]) * 2U)

__attribute__((noinline)) static void sub_F3A2(s16* x, s16* y)
{
	if (*x <= 32) { *x = 64 - *x; } else if (*x >= 608) { *x = 1216 - *x; }
	if (*y <= 32) { *y = 64 - *y; } else if (*y >= 1120) { *y = 2240 - *y; }
}

__attribute__((noinline)) static void sub_F364(u8 p, ent_t* a, s16* x, s16* y)   /* a target ahead of an entity */
{
	u8 d3 = bonus_int2(p);
	*x = a->x + (s16)((s16)a->vx << d3);
	*y = a->y + (s16)((s16)a->vy << d3);
	sub_F3A2(x, y);
}

/* zones and launch positions: from the player's slot, swapped between the teams at half time */
__attribute__((noinline)) static u8 slot(u8 p) { return mt.leg & 1U ? (u8)((p < 9U) ? p + 9U : p - 9U) : p; }
__attribute__((noinline)) static s16 zx1(u8 p) { return (s16)pgm_read_word(&sb2_zone[slot(p)][0]); }
__attribute__((noinline)) static s16 zx2(u8 p) { return (s16)pgm_read_word(&sb2_zone[slot(p)][1]); }
__attribute__((noinline)) static s16 zy1(u8 p) { return (s16)pgm_read_word(&sb2_zone[slot(p)][2]); }
__attribute__((noinline)) static s16 zy2(u8 p) { return (s16)pgm_read_word(&sb2_zone[slot(p)][3]); }
__attribute__((noinline)) static s16 zcx(u8 p) { return (s16)(((u16)(zx1(p) + zx2(p)) / 2U) & 0xFFFEU); }
__attribute__((noinline)) static s16 zcy(u8 p) { return (s16)(((u16)(zy1(p) + zy2(p)) / 2U) & 0xFFFEU); }
__attribute__((noinline)) static s16 lchx(u8 p) { return (s16)pgm_read_word(&sb2_zone[slot(p)][4]); }
__attribute__((noinline)) static s16 lchy(u8 p) { return (s16)pgm_read_word(&sb2_zone[slot(p)][5]); }
__attribute__((noinline)) static void clamp_zx(u8 p, s16* x) { s16 a = zx1(p), b = zx2(p); if (*x < a) { *x = a; } else if (*x > b) { *x = b; } }
__attribute__((noinline)) static void clamp_zy(u8 p, s16* y) { s16 a = zy1(p), b = zy2(p); if (*y < a) { *y = a; } else if (*y > b) { *y = b; } }

static void sub_ECF6_A(u8 p, u8* tab, u8* vel)
{
	*tab = OPT_5E86;
	if (at_rd(p, A_POS) == 0U && !(mt.flags & M_PAUSED)) {
		*tab = (at_rd(p, A_IDIR) != 0U) ? OPT_5FC6 : OPT_5F86;
	}
	*vel = 4U;
	if (at_rd(p, A_SPD) > 140U) { (*vel)++; if (at_rd(p, A_SPD) > 200U) { (*vel)++; } }
	if (!holder_is(p) && *vel != 7U) { (*vel)++; }
}

static void sub_F25C_B(u8 p, u8* tab, u8* vel)
{
	*tab = OPT_5E26;
	if (at_rd(p, A_POS) == 0U && !(mt.flags & M_PAUSED)) {
		plp(p)->e.dir = at_rd(p, A_IDIR);
		*tab = (at_rd(p, A_IDIR) != 0U) ? OPT_5FA6 : OPT_5F66;
	}
	*vel = 0U;
}

static void sub_EA62_C(u8 p, u8* tab, u8* vel)
{
	ent_t* e = &plp(p)->e;
	plat_sfx(SND_SLIDE);                             /* (the Amiga game's sound 5) */
	e->flags |= F_TACKLE;
	e->op = 0U;
	if (at_rd(p, A_POS) == 0U && mt.holder == ID_NONE && (BALL->vx != 0 || BALL->vy != 0) && (e->dir & 3U) != 0U) {
		*tab = (at_rd(p, A_IDIR) != 0U) ? OPT_6006 : OPT_5FE6;
		*vel = 8U;
		e->think = THINK_F334;
	} else {
		u8 s = at_rd(p, A_SPD);
		*tab = OPT_5E46;
		*vel = 5U;
		if (s > 140U) { (*vel)++; if (s > 170U) { (*vel)++; if (s > 200U) { (*vel)++; } } }
		e->think = THINK_F33C;
	}
}

static void sub_F212(u8 p)
{
	ent_t* e = &plp(p)->e;
	u8 tab, vel;
	if (mt.flags & M_PAUSED) {
		if (e->dir != at_rd(p, A_IDIR)) {
			if (at_rd(p, A_IDIR) == 0U) { e->dir--; } else { e->dir++; }
			e->dir &= 7U;
			e->timer = 2U;
		}
	}
	sub_F25C_B(p, &tab, &vel);
	set_ops_vel(e, tab, vel);
	e->op = 0U;
	e->think = THINK_RTS;
}


static void sub_EB7A(u8 p)
{
	pl_t* q = plp(p);
	ent_t* e = &q->e;
	u8 db = dirbits_better(e, q->tx, q->ty);
	if (db != 0U) {
		u8 tab, vel;
		if (iabs(q->tx - e->x) < 4) { e->x = q->tx; db &= (u8)~(DB_LEFT | DB_RIGHT); }
		if (iabs(q->ty - e->y) < 4) { e->y = q->ty; db &= (u8)~(DB_UP | DB_DOWN); }
		if (e->x != q->tx || e->y != q->ty) {
			e->dir = (u8)dir_of_bits(db);
			sub_ECF6_A(p, &tab, &vel);
			set_ops_vel(e, tab, vel);
			e->op &= 7U;
			e->think = THINK_EC0C;
			return;
		}
	}
	sub_F212(p);
}

static u8 sub_F44A(ent_t* e, s16 x, s16 y)
{
	u8 d = 0;
	if (x > e->x) { d |= DB_RIGHT; } else if (x < e->x) { d |= DB_LEFT; }
	if (y > e->y) { d |= DB_DOWN; } else if (y < e->y) { d |= DB_UP; }
	return d;
}

static void sub_EC0C(u8 p)
{
	pl_t* q = plp(p);
	ent_t* e = &q->e;
	u8 db;
	if (unk_in_rect(e, q->tx, q->ty, 32) <= 32U) { db = sub_F44A(e, q->tx, q->ty); }
	else {
		if (e->op != 0U) { return; }
		db = dirbits_better(e, q->tx, q->ty);
	}
	if (db != 0U) {
		u8 tab, vel;
		if (iabs(q->tx - e->x) < 4) { e->x = q->tx; db &= (u8)~(DB_LEFT | DB_RIGHT); }
		if (iabs(q->ty - e->y) < 4) { e->y = q->ty; db &= (u8)~(DB_UP | DB_DOWN); }
		if (e->x != q->tx || e->y != q->ty) {
			e->dir = (u8)dir_of_bits(db);
			sub_ECF6_A(p, &tab, &vel);
			set_ops_vel(e, tab, vel);
			return;
		}
	}
	if ((p == mt.in1 || p == mt.in2) && at_rd(p, A_POS) != 0U && mt.holder != ID_NONE && !holder_is(p) &&
	    !(mt.flags & M_PAUSED)) {
		sub_F364(p, E(mt.holder), &q->tx, &q->ty);
		sub_EB7A(p);
		return;
	}
	sub_F212(p);
}

__attribute__((noinline)) static u8 sub_FC24(u8 p)               /* not shielded */
{
	if (tok_spr != 64U) { return 1U; }
	return (at_rd(tok_holder, A_IDIR) != at_rd(p, A_IDIR)) ? 1U : 0U;
}
static u8 sub_FBE4(u8 p)               /* joystick not reversed */
{
	if (tok_spr != 56U) { return 1U; }
	return ((at_rd(tok_holder, A_IDIR) ^ 4U) != at_rd(p, A_IDIR)) ? 1U : 0U;
}

static s16 tackle_prob(u8 p, u8 by)    /* sub_EE9C_CalcTackleProbability (p defends) */
{
	s16 d4 = at_rd(by, A_ATT), d5 = at_rd(p, A_DEF);
	if (at_rd(p, A_POS) == 0U) { d5 = d5 + d5 / 2; if (d5 > 255) { d5 = 255; } }
	d5 -= pgm_read_byte(&sb2_malus[(u8)(plp(p)->e.dir - plp(by)->e.dir + 8U) & 7U]);
	if (plp(by)->e.flags & F_TACKLE) { d5 -= 16; }
	if (plp(p)->e.flags & F_JUMP) { d5 -= 32; }
	return (d4 + 256 - d5) / 2;
}

static void sub_ED92(u8 p)             /* sub_ED92_TackleCheckHit_Helper */
{
	u8 b = OPP(p), j;
	for (j = 0U; j < 9U; j++) {
		u8 a = b + j;
		ent_t* ae = &plp(a)->e;
		u8 vel;
		if (ae->flags & F_FALL) { continue; }
		if (DOPP(p, j) > 30U) { continue; }
		if (ae->flags & F_OFF) { continue; }
		if (!sub_FC24(a)) { continue; }
		plp(p)->e.think = THINK_F2E2;
		if ((s16)rnd8() > tackle_prob(a, p)) { return; }
		plat_cold_wr(COLD(p, 12), (u8)(plat_cold_rd(COLD(p, 12)) + 1U));
		sub_EEFC_hit_by_tackle(a, p);
		ae->op = 0U;
		ae->flags |= F_BUSY | F_FALL;
		if (ae->think != THINK_F334 && ae->think != THINK_F33C && ae->think != THINK_ED56) { ae->think = THINK_RTS; }
		ae->dir = (plp(p)->e.flags & F_FALL) ? (u8)((plp(p)->e.dir + 4U) & 7U) : plp(p)->e.dir;
		vel = (plp(p)->e.flags & F_TACKLE) ? 4U : 3U;
		set_ops_vel(ae, OPT_5EE6, vel);
		if (!holder_is(a)) { return; }
		if (plp(p)->e.flags & F_FALL) { mt.holder = ID_NONE; return; }
		mt.holder = p;
		BALL->ops = OPS_5588;
		BALL->op = 0U;
		return;
	}
}

static void sub_ED56(u8 p)
{
	if (mt.flags & M_PAUSED) { return; }
	if (plp(p)->e.flags & F_OFF) { return; }
	sub_ED92(p);
}

static void sub_F2E2(u8 p)
{
	ent_t* e = &plp(p)->e;
	if ((u8)(plp(p)->bspd + 255U) > e->op) { return; }
	e->op = 15U;
	if (TEAM1(p)) { mt_input1 &= (u8)~IN_BTN; } else { mt_input2 &= (u8)~IN_BTN; }
	e->think = THINK_RTS;
}

static void sub_F290(u8 p)
{
	ent_t* e = &plp(p)->e;
	if ((u16)plp(p)->bspd + 2U > e->op) { return; }
	e->op = 18U;
	plat_sfx(SND_LAND);
	mt_input1 &= (u8)~IN_BTN;
	if (holder_is(p)) { BALL->op = 18U; }
	e->think = THINK_RTS;
	e->flags &= (u8)~F_JUMP;
}

static void sub_F078(u8 p)             /* the throw leaves the hand */
{
	ent_t* e = &plp(p)->e;
	ent_t* b = BALL;
	u8 old;
	if (e->op < 4U) { return; }
	if (!(mt.flags & M_PAUSED)) { mt.holder = ID_NONE; }
	ball_speed_thr(at_rd(p, A_THR));
	plat_sfx(SND_THROW);
	b->dir = e->dir;
	set_vel(b, e->dir, 8U);
	b->ops = OPS_5528;
	b->op = 0U;
	if (TEAM1(p)) {
		ebhits = (u8)(mult[0] + 1U);
		old = mt_input1;
		mt_input1 &= (u8)~IN_BTN;
		if (mt.flags & M_COMP1) { mt_input1 &= (u8)~(IN_LEFT | IN_RIGHT); }
	} else {
		ebhits = (u8)(mult[1] + 1U);
		old = mt_input2;
		mt_input2 &= (u8)~IN_BTN;
		if (mt.flags & M_COMP2) { mt_input2 &= (u8)~(IN_LEFT | IN_RIGHT); }
	}
	if (old & IN_BTN) { b->ops = OPS_54C6; }
	if (b->vx == 0) {
		if (old & IN_LEFT) { b->vx = -4; } else if (old & IN_RIGHT) { b->vx = 4; }
	} else if (b->vy == 0) {
		if (old & IN_UP) { b->vy = -4; } else if (old & IN_DOWN) { b->vy = 4; }
	}
	e->think = THINK_RTS;
}

static void sub_F020(u8 p)
{
	pl_t* q = plp(p);
	ent_t* e = &q->e;
	u8 db = dirbits_better(e, q->tx, q->ty);
	e->dir = (db == 0U) ? at_rd(p, A_IDIR) : (u8)dir_of_bits(db);
	e->op = 0U;
	set_ops_vel(e, OPT_5EA6, 0U);
	e->flags |= F_BUSY | F_THROW;
	e->think = THINK_F078;
	mt.thrower = p;
}
__attribute__((noinline)) static void sub_EFD8(u8 p) { if (TEAM1(p)) { mt_input1 |= IN_BTN; } else { mt_input2 |= IN_BTN; } sub_F020(p); }
__attribute__((noinline)) static void sub_EFFC(u8 p) { if (TEAM1(p)) { mt_input1 &= (u8)~IN_BTN; } else { mt_input2 &= (u8)~IN_BTN; } sub_F020(p); }

static void sub_F1B4(u8 p)
{
	ent_t* e = &plp(p)->e;
	u8 db = dirbits_better(e, BALL->x, BALL->y);
	if (db != 0U) {
		u8 tab;
		e->dir = (u8)dir_of_bits(db);
		if (at_rd(p, A_POS) == 0U) { tab = (at_rd(p, A_IDIR) == 0U) ? OPT_5F26 : OPT_5F46; }
		else { tab = OPT_5F06; }
		e->ops = pgm_read_word(&sb2_optab[tab][e->dir & 7U]);
		e->op = 0U;
		e->flags |= F_BUSY;
	}
	e->think = THINK_RTS;
}


static void sub_D632_hit_by_eball(u8 p)
{
	ent_t* e = &plp(p)->e;
	ebhits--;
	e->dir = BALL->dir;
	sub_EEFC_hit_by_tackle(p, mt.thrower);
	e->op = 0U;
	e->flags |= F_BUSY | F_FALL;
	e->think = THINK_RTS;
	set_ops_vel(e, OPT_5EE6, 3U);
}

static void sub_D672(u8 p)
{
	ent_t* b = BALL;
	u8 thr;
	if (b->spr > 2U) { return; }
	if ((b->flags & F_TEAM1) && ebhits != 0U && at_rd(mt.thrower, A_IDIR) != at_rd(p, A_IDIR)) {
		sub_D632_hit_by_eball(p);
		return;
	}
	if (at_rd(mt.thrower, A_IDIR) != at_rd(p, A_IDIR)) {
		plat_cold_wr(COLD(p, 13), (u8)(plat_cold_rd(COLD(p, 13)) + 1U));
		b->flags &= (u8)~F_TEAM1;
	}
	b->dir = pgm_read_byte(&sb2_goalblk[(plp(p)->e.dir & 7U) + ((at_rd(p, A_IDIR) != 0U) ? 8U : 0U)]);
	thr = at_rd(p, A_THR);
	ball_speed_thr((u8)(((thr / 2U) | thr) / 2U));
	set_vel(b, b->dir, 8U);
	b->ops = OPS_54C6;
	b->op = 0U;
}

static void sub_D520(u8 p)             /* catches a loose ball */
{
	pl_t* q = plp(p);
	ent_t* e = &q->e;
	ent_t* b = BALL;
	if (mt.holder != ID_NONE) { return; }
	if (e->flags & (F_FALL | F_THROW | F_INVIS)) { return; }
	if (q->dball > 16U) { return; }
	if (mt.flags & M_BALLMULT) { return; }
	if (e->think == THINK_F334) { sub_D672(p); return; }
	if (b->spr > 2U && !(e->flags & F_JUMP)) { return; }
	if ((b->flags & F_TEAM1) && ebhits != 0U && sub_FC24(p) && at_rd(p, A_IDIR) != at_rd(mt.thrower, A_IDIR)) {
		sub_D632_hit_by_eball(p);
		return;
	}
	if (e->flags & F_JUMP) { b->ops = OPS_554C; }
	else {
		b->ops = OPS_5588;
		if (!(e->flags & F_BUSY) && e->vx == 0 && e->vy == 0 && (b->vx != 0 || b->vy != 0)) { sub_F1B4(p); }
	}
	b->op = e->op;
	mt.holder = p;
	if (b->vx == 0 && b->vy == 0) { return; }
	if (at_rd(p, A_IDIR) == at_rd(mt.thrower, A_IDIR)) { return; }
	plat_cold_wr(COLD(p, 13), (u8)(plat_cold_rd(COLD(p, 13)) + 1U));
	b->flags &= (u8)~F_TEAM1;
}

static void sub_F47E(u8 p, u8 in)      /* the human player's input */
{
	pl_t* q = plp(p);
	ent_t* e = &q->e;
	s8 dir = dir_of_bits(in & 15U);
	u8 tab, vel;
	sub_F25C_B(p, &tab, &vel);
	if (dir < 0) { e->op = 0U; }
	else {
		if (!sub_FBE4(p)) { dir ^= 4; }
		e->dir = (u8)dir;
		sub_ECF6_A(p, &tab, &vel);
		e->op &= 7U;
	}
	if (in & IN_BTN) {
		if (holder_is(p)) {
			tab = OPT_5EA6; vel = 0U;
			e->flags |= F_BUSY | F_THROW;
			e->op = 0U;
			e->think = THINK_F078;
			mt.thrower = p;
		} else {
			q->bspd = sub_DE88_bonus_spd(p);
			if ((u16)q->bspd * 6U >= q->dball && mt.holder == ID_NONE && !(mt.flags & M_BALLMULT) && BALL->spr > 2U) {
				tab = OPT_5EC6;
				e->flags |= F_BUSY | F_JUMP;
				e->op = 0U;
				e->think = THINK_F290;
				plat_sfx(SND_JUMP);
			} else {
				e->flags |= F_BUSY;
				if (vel != 0U) { sub_EA62_C(p, &tab, &vel); }
				else {
					if (TEAM1(p)) { mt_input1 &= (u8)~IN_BTN; } else { mt_input2 &= (u8)~IN_BTN; }
					tab = OPT_5E66;
					e->think = THINK_ED56;
				}
			}
		}
	}
	set_ops_vel(e, tab, vel);
}

static void sub_D724(u8 p, u8 in)
{
	plp(p)->e.timer = 1U;
	if (!(plp(p)->e.flags & F_BUSY)) { plp(p)->e.think = THINK_RTS; sub_F47E(p, in); }
}

static void sub_E982(u8 p, s16 tx, s16 ty)
{
	pl_t* q = plp(p);
	ent_t* e = &q->e;
	u8 db;
	q->tx = tx; q->ty = ty;
	e->flags |= F_BUSY;
	q->bspd = sub_DE88_bonus_spd(p);
	db = dirbits_better(e, tx, ty);
	if (mt.holder != ID_NONE || (u16)q->bspd * 6U < q->dball || (mt.flags & M_BALLMULT) || BALL->spr <= 2U) {
		u8 tab, vel;
		e->dir = (db == 0U) ? at_rd(p, A_IDIR) : (u8)dir_of_bits(db);
		sub_EA62_C(p, &tab, &vel);
		set_ops_vel(e, tab, vel);
	} else {
		u8 vel = 0U;
		if (db != 0U) {
			u8 s = at_rd(p, A_SPD);
			e->dir = (u8)dir_of_bits(db);
			vel = 4U;
			if (s > 140U) { vel++; if (s > 170U) { vel++; if (s > 200U) { vel++; } } }
		}
		set_ops_vel(e, OPT_5EC6, vel);
		e->op = 0U;
		e->flags |= F_JUMP;
		e->think = THINK_F290;
		plat_sfx(SND_JUMP);
	}
}

static void sub_EA56(u8 p, u8 id) { s16 x, y; sub_F364(p, E(id), &x, &y); sub_E982(p, x, y); }

static void sub_EAF4(u8 p, u8 a)
{
	ent_t* e = &plp(p)->e;
	u8 db = dirbits_better(e, plp(a)->e.x, plp(a)->e.y);
	e->dir = (db == 0U) ? at_rd(p, A_IDIR) : (u8)dir_of_bits(db);
	e->op = 0U;
	e->flags |= F_BUSY;
	set_ops_vel(e, OPT_5E66, 0U);
	e->think = THINK_ED56;
}

static void sub_EB38(u8 p, u8 a)       /* backs away from an opponent */
{
	ent_t* e = &plp(p)->e;
	u8 db = dirbits_better(e, plp(a)->e.x, plp(a)->e.y), tab, vel;
	if (db == 0U) { e->dir = at_rd(p, A_IDIR); }
	else { e->dir = (u8)(((u8)dir_of_bits(db) + 4U) & 7U); }
	e->op &= 7U;
	sub_ECF6_A(p, &tab, &vel);
	set_ops_vel(e, tab, vel);
	e->think = THINK_RTS;
}

static u8 sub_E854(u8 p)               /* an opponent close by: tackle or step aside */
{
	pl_t* q = plp(p);
	u8 b = OPP(p), j, h;
	if (q->e.flags & F_OFF) { return 0U; }
	for (j = 0U; j < 9U; j++) {
		u8 a = b + j;
		if (plp(a)->e.flags & F_FALL) { continue; }
		if (DOPP(p, j) > 30U) { continue; }
		if (plp(a)->e.flags & F_OFF) { continue; }
		if (!holder_is(p) && (at_rd(p, A_POS) == 0U || holder_is(a) || at_rd(p, A_AGR) > q->rnd)) {
			if (p == mt.in1 || p == mt.in2) { sub_EA56(p, a); } else { sub_EAF4(p, a); }
			return 1U;
		}
		sub_EB38(p, a);
		return 1U;
	}
	h = TEAM1(p) ? mt.in1 : mt.in2;
	if (!(plp(h)->e.flags & F_FALL) && h != p) {
		s16 x = plp(h)->e.x + plp(h)->e.ox, y = plp(h)->e.y + plp(h)->e.oy;
		if (unk_in_rect(&q->e, x, y, 30) <= 30U && calc_vector(&q->e, x, y) <= 32U) {
			sub_EB38(p, h);
			return 1U;
		}
	}
	return 0U;
}

static u8 sub_D9DC(u8 p, u8 d1, u8 d2, ent_t* it)
{
	u8 db;
	set_onoff(it);
	if (it->flags & (F_OFF | F_INVIS)) { return 0U; }
	db = dirbits_better(&plp(p)->e, it->x, it->y);
	if (d1 == db || d2 == db) { return 0U; }
	plp(p)->tx = it->x; plp(p)->ty = it->y;
	return 1U;
}

static u8 sub_D97E_items(u8 p, u8 d1, u8 d2, u8* found)
{
	static const u8 order[7] PROGMEM = { E_TOKEN1, E_TOKEN2, E_EQUIP, E_COIN1, E_COIN2, E_COIN3, E_COIN4 };
	u8 k;
	for (k = 0U; k < 7U; k++) {
		u8 n = pgm_read_byte(&order[k]);
		*found = ID_E(n);
		if (sub_D9DC(p, d1, d2, &ent[n])) { return 1U; }
	}
	return 0U;
}

static u8 sub_E05C(u8 a, u8 p, u8 d1, u8 d2)   /* a's pass to p is not blocked */
{
	s16 x, y;
	u8 db;
	sub_F364(p, &plp(a)->e, &x, &y);
	db = dirbits_better(&plp(p)->e, x, y);
	return (db == d1 || db == d2) ? 0U : 1U;
}

static void sub_DBE8(u8 p, u8 d1, u8 d2)       /* pass to a team-mate */
{
	pl_t* q = plp(p);
	u16 dist = sub_DE7E(p);
	u8 found = ID_NONE, pos, b = OWN(p);
	if (BALL->flags & F_TEAM1) { d1 = 0U; d2 = 0U; }
	pos = (at_rd(p, A_POS) == 0U) ? 2U : (u8)(at_rd(p, A_POS) + 1U);
	for (;;) {
		u8 j;
		for (j = 0U; j < 9U; j++) {
			u8 a = b + j;
			if (plp(a)->e.flags & F_FALL) { continue; }
			if (pos > at_rd(a, A_POS)) { continue; }
			if (a == p) { continue; }
			if (!sub_E05C(a, p, d1, d2)) { continue; }
			if (dist < plp(a)->dball) { continue; }
			dist = plp(a)->dball;
			found = a;
		}
		if (found != ID_NONE || pos < at_rd(p, A_POS)) { break; }
		pos--;
		if (pos == 0U) { break; }
	}
	if (found != ID_NONE) {
		sub_F364(p, &plp(found)->e, &q->tx, &q->ty);
		if ((at_rd(p, A_POS) != 0U || at_rd(found, A_POS) == 1U) && (u16)at_rd(p, A_THR) * 2U > plp(found)->dball) { sub_EFFC(p); }
		else { sub_EFD8(p); }
	} else {
		/* sub_EF7C */
		s16 tx, ty;
		u8 db;
		sub_DEA4(p, &tx, &ty);
		q->tx = tx; q->ty = ty;
		db = dirbits_better(&q->e, q->tx, q->ty);
		if (db == dirA) {
			s16 x = (((q->rnd >> 4) & 1U) == 1U) ? 608 : 32;
			s16 dx;
			q->tx = x;
			dx = iabs(q->tx - q->e.x);
			q->ty = (at_rd(p, A_IDIR) == 0U) ? q->e.y - dx : q->e.y + dx;
		}
		sub_EFD8(p);
	}
}

static void sub_DEA4(u8 p, s16* xo, s16* yo)   /* aim at the goal (sets the input's left / right) */
{
	pl_t* q = plp(p);
	u8* in = TEAM1(p) ? &mt_input1 : &mt_input2;
	s16 x = 320;
	if (x < q->e.x) { x -= 16; *in |= IN_LEFT; }
	else if (x > q->e.x) { x += 16; *in |= IN_RIGHT; }
	else if (((q->rnd >> 6) & 1U) == 0U) { x = 272; *in |= IN_LEFT; }
	else { x = 368; *in |= IN_RIGHT; }
	if ((u8)(at_rd(p, A_INT) / 2U) <= q->rnd) { *in &= (u8)~(IN_LEFT | IN_RIGHT); }
	*xo = x;
	*yo = (at_rd(p, A_IDIR) == 0U) ? 0 : 1152;
}

static u8 sub_DE30(u8 p, ent_t* eb, u8 d1, u8 d2)
{
	pl_t* q = plp(p);
	u8 db;
	s8 dir;
	if (unk_in_rect(eb, q->e.x, q->e.y, 106) > 106U) { return 0U; }
	q->tx = eb->x; q->ty = eb->y;
	db = dirbits_better(&q->e, q->tx, q->ty);
	if (db == d1 || db == d2) { return 0U; }
	dir = dir_of_bits(db);
	if (dir == 0 || dir == 4) { return 0U; }
	sub_EFFC(p);
	return 1U;
}

static ent_t elec_e[2];                /* electrobounce positions for sub_DE30 */

static u8 sub_DCCC(u8 p, u8 d1, u8 d2)
{
	pl_t* q = plp(p);
	ent_t* e = &q->e;
	u8 m = TEAM1(p) ? mult[0] : mult[1];
	if (m != 2U) {
		if (((e->x >= 48 && e->x <= 64) && (e->y > 640 || e->y < 576)) ||
		    ((e->x >= 576 && e->x <= 592) && (e->y > 576 || e->y < 512))) {
			u8 db;
			q->tx = e->x; q->ty = 576;
			db = dirbits_better(e, q->tx, q->ty);
			if ((BALL->flags & F_TEAM1) || (db != d1 && db != d2)) { sub_EFFC(p); return 1U; }
		}
	}
	if (e->x <= 213 || e->x > 426) {
		u8 db;
		if (e->x <= 213) { q->tx = 32; q->ty = 464; } else { q->tx = 608; q->ty = 688; }
		db = dirbits_better(e, q->tx, q->ty);
		if ((BALL->flags & F_TEAM1) || (db != d1 && db != d2)) {
			s8 dir = dir_of_bits(db);
			if ((at_rd(p, A_IDIR) == 0U && (dir == 7 || dir == 1)) || (at_rd(p, A_IDIR) != 0U && (dir == 3 || dir == 5))) {
				sub_EFD8(p);
				return 1U;
			}
		}
	}
	if (!(BALL->flags & F_TEAM1) && (u8)(at_rd(p, A_AGR) / 2U) > q->rnd) {
		if (sub_DE30(p, &elec_e[0], d1, d2) || sub_DE30(p, &elec_e[1], d1, d2)) { return 1U; }
	}
	return 0U;
}

static void sub_D902(u8 p, u8 a3, u8* d1, u8* d2)
{
	u8 b = OPP(p), j, found = ID_NONE;
	u16 d0;
	s16 x, y;
	if (!(plp(a3)->e.flags & F_FALL)) { sub_F364(p, &plp(a3)->e, &x, &y); *d1 = dirbits_better(&plp(p)->e, x, y); }
	else { *d1 = 0U; }
	d0 = sub_DE7E(p);
	for (j = 0U; j < 9U; j++) {
		u8 a = b + j;
		if (d0 < plp(a)->dball) { continue; }
		if (a == a3) { continue; }
		if (plp(a)->e.flags & F_FALL) { continue; }
		found = a;
		d0 = plp(a)->dball;
	}
	if (found != ID_NONE) { sub_F364(p, &plp(found)->e, &x, &y); *d2 = dirbits_better(&plp(p)->e, x, y); }
	else { *d2 = 0U; }
	dirA = *d1; dirB = *d2;
}

static void sub_E382(u8 p, u8 a, s16* tx, s16* ty);
static void sub_E2B8(u8 p, u8 a, s16* tx, s16* ty);

static void sub_DF2E(u8 p, u8 a)       /* attacker with the ball */
{
	pl_t* q = plp(p);
	if (!(BALL->flags & F_TEAM1)) {
		s16 tx, ty;
		u8 db;
		sub_DEA4(p, &tx, &ty);
		db = dirbits_better(&q->e, tx, ty);
		if (db == dirA || !(db & (DB_UP | DB_DOWN))) {
			u16 dist;
			u8 found = ID_NONE, d5 = 3U;
			if ((plp(a)->e.flags & F_FALL) || plp(a)->dball > 64U) {
				s16 x2 = q->e.x, y2 = q->e.y;
				u8 db2;
				sub_E382(p, p, &x2, &y2);
				q->tx = x2; q->ty = y2;
				db2 = dirbits_better(&q->e, q->tx, q->ty);
				if (db2 != 0U && db2 != dirA && db2 != dirB) { sub_EB7A(p); return; }
			}
			dist = sub_DE7E(p);
			for (;;) {
				u8 b = OWN(p), j;
				for (j = 0U; j < 9U; j++) {
					u8 c = b + j;
					if (d5 > at_rd(c, A_POS)) { continue; }
					if (plp(c)->e.flags & F_FALL) { continue; }
					if (c == p) { continue; }
					if (!sub_E05C(c, p, dirA, dirB)) { continue; }
					if (dist < plp(c)->dball) { continue; }
					dist = plp(c)->dball;
					found = c;
				}
				if (found != ID_NONE) { break; }
				if (d5 == 2U) { break; }
				d5 = 2U;
			}
			if (found != ID_NONE) {
				sub_F364(p, &plp(found)->e, &q->tx, &q->ty);
				if ((u16)at_rd(p, A_THR) * 2U > plp(found)->dball) { sub_EFFC(p); } else { sub_EFD8(p); }
				return;
			}
		}
	}
	{	/* sub_EF50 */
		s16 tx, ty;
		sub_DEA4(p, &tx, &ty);
		q->tx = tx; q->ty = ty;
		if (calc_vector(&q->e, q->tx, q->ty) <= (u16)at_rd(p, A_THR) * 2U) { sub_EFFC(p); } else { sub_EFD8(p); }
	}
}

/* run-around helpers: targets from the player's zone */
__attribute__((noinline)) static u8 dirb_to(u8 p, s16 x, s16 y) { return dirbits_better(&plp(p)->e, x, y); }
static u8 sub_DA20(u8 p)
{
	s16 x = plp(p)->e.x;
	clamp_zx(p, &x);
	if (x <= 96) { x = 56; } else if (x >= 544) { x = 584; }
	clamp_zx(p, &x);
	plp(p)->tx = x;
	return dirb_to(p, x, plp(p)->ty);
}
static u8 sub_DA56(u8 p) { s16 x = (plp(p)->e.x + zx1(p)) / 2; plp(p)->tx = x; return dirb_to(p, x, plp(p)->ty); }
static u8 sub_DA6E(u8 p) { s16 x = (plp(p)->e.x + zx2(p)) / 2; plp(p)->tx = x; return dirb_to(p, x, plp(p)->ty); }
#define OK2(d) ((d1) != (d) && (d2) != (d))
static u8 sub_DA86(u8 p, u8 d1, u8 d2, u8 first56)
{
	u8 d = sub_DA20(p);
	if (OK2(d)) { return d; }
	d = first56 ? sub_DA56(p) : sub_DA6E(p); if (OK2(d)) { return d; }
	d = first56 ? sub_DA6E(p) : sub_DA56(p); if (OK2(d)) { return d; }
	plp(p)->ty = (plp(p)->e.y + zcy(p)) / 2;
	d = first56 ? sub_DA56(p) : sub_DA6E(p); if (OK2(d)) { return d; }
	d = first56 ? sub_DA6E(p) : sub_DA56(p); if (OK2(d)) { return d; }
	plp(p)->ty = (at_rd(p, A_IDIR) == 0U) ? (plp(p)->e.y + zy2(p)) / 2 : (plp(p)->e.y + zy1(p)) / 2;
	d = first56 ? sub_DA56(p) : sub_DA6E(p); if (OK2(d)) { return d; }
	return first56 ? sub_DA6E(p) : sub_DA56(p);
}

static void sub_E61A_goalie(u8 p);
static void sub_E456(u8 p);
static u8 sub_E188(u8 p);

static void sub_D742_AII(u8 p)         /* the computer's control of the team's input player */
{
	pl_t* q = plp(p);
	ent_t* e = &q->e;
	u8 a3;
	if (e->flags & F_BUSY) { return; }
	q->rnd = rnd8();
	sub_F346_bonus_int(p);
	if (!holder_is(p) && sub_E854(p)) { return; }
	a3 = (p == mt.in1) ? mt.in2 : mt.in1;
	if (!holder_is(p)) {
		if (at_rd(p, A_POS) == 0U) { sub_E61A_goalie(p); return; }
		if (!onscreen_m16(e)) { a3 = ID_E(E_BALL); }
		else {
			u8 it;
			u8 d0 = sub_D97E_items(p, 0U, 0U, &it);
			if (d0 && calc_vector(BALL, q->tx, q->ty) <= q->dball) { a3 = it; }
			else if (a3 != mt.holder && !(mt.flags & M_BALLMULT) &&
			         ((plp(a3)->e.flags & F_FALL) || (u8)(at_rd(p, A_AGR) / 2U) <= q->rnd || q->dball <= plp(a3)->dball)) {
				a3 = ID_E(E_BALL);
			}
			if ((u8)(at_rd(p, A_AGR) / 2U) > q->rnd) { sub_EA56(p, a3); return; }
		}
		sub_F364(p, E(a3), &q->tx, &q->ty);
		sub_EB7A(p);
	} else {
		u8 d6a, d6b, type = 0U;
		sub_D902(p, a3, &d6a, &d6b);
		if (at_rd(p, A_POS) == 0U) { type = 2U; }
		else {
			if (sub_DCCC(p, d6a, d6b)) { return; }
			if (!(plp(a3)->e.flags & F_FALL) && plp(a3)->dball <= 64U) { type = 2U; }
			else {
				u8 d0 = at_rd(p, A_INT), it;
				if (at_rd(p, A_POS) > 2U) { d0 /= 2U; }
				if (d0 > q->rnd && sub_D97E_items(p, d6a, d6b, &it)) { type = 1U; }
				if (type == 0U) {
					if (at_rd(p, A_IDIR) == 0U) {
						if (e->y <= zcy(p)) { type = 2U; } else { q->ty = (e->y + zy1(p)) / 2; }
					} else {
						if (e->y >= zcy(p)) { type = 2U; } else { q->ty = (e->y + zy2(p)) / 2; }
					}
					if (type == 0U) {
						u8 d = sub_DA86(p, d6a, d6b, ((q->rnd >> 3) & 1U) ? 1U : 0U);
						type = (d6a == d || d6b == d) ? 2U : 1U;
					}
				}
			}
		}
		if (type == 1U) { sub_EB7A(p); }
		else if (at_rd(p, A_POS) < 3U) { sub_DBE8(p, d6a, d6b); }
		else { sub_DF2E(p, a3); }
	}
}

static s16 sub_E5CC(u8 p) { return (at_rd(p, A_IDIR) == 0U) ? zy2(p) : zy1(p); }
static s16 sub_E5E2(u8 p) { return (at_rd(p, A_IDIR) == 0U) ? 1120 : 32; }
__attribute__((noinline)) static s16 sub_E5F8(s16 x, s16 y, s16 d3) { return x - iabs(d3 - y); }
__attribute__((noinline)) static s16 sub_E60A(s16 x, s16 y, s16 d3) { return x + iabs(d3 - y); }

static void sub_E7F6(u8 p, ent_t* e, s16* xo, s16* yo)   /* where the ball will be */
{
	s16 x = e->x, y = e->y, d0;
	u8 d3 = bonus_int2(p);
	for (;;) {
		d0 = (s16)((s16)e->vy << d3);
		y += d0;
		if (d3 == 0U) { break; }
		if ((at_rd(p, A_IDIR) != 0U || y <= zy2(p)) && y >= zy1(p)) { break; }
		y -= d0;
		d3--;
	}
	x += (s16)((s16)e->vx << d3);
	*xo = x; *yo = y;
}

static u8 ent_thinks_f078(u8 id) { return (id < NPL && plp(id)->e.think == THINK_F078) ? 1U : 0U; }

static void sub_E456(u8 p)             /* goalie without the ball (other team's input) */
{
	u8 id = (mt.holder != ID_NONE) ? mt.holder : ID_E(E_BALL);
	ent_t* e = E(id);
	s16 tx, ty, d3, d0 = -1;
	u8 type = 0U;
	sub_E7F6(p, e, &tx, &ty);
	d3 = sub_E5CC(p);
	if (tx < 272 || tx > 368) {
		if (tx < 272) { d0 = sub_E60A(tx, ty, d3); if (d0 <= 352) { if (d0 <= 256) { d0 = 256; } } else { d0 = 320; } }
		else { d0 = sub_E5F8(tx, ty, d3); if (d0 >= 288) { if (d0 >= 384) { d0 = 384; } } else { d0 = 320; } }
		type = 2U;
	}
	if (type == 0U) {
		u8 cas = 0U;
		if (at_rd(p, A_IDIR) == 0U) {
			if (ty < 1024) { type = 1U; }
			else if (e->dir == 3U) { cas = 2U; } else if (e->dir == 5U) { cas = 3U; } else if (e->dir == 4U) { cas = 1U; }
		} else {
			if (ty > 128) { type = 1U; }
			else if (e->dir == 7U) { cas = 3U; } else if (e->dir == 1U) { cas = 2U; } else if (e->dir == 0U) { cas = 1U; }
		}
		if (cas == 1U) {
			if (id == ID_E(E_BALL) || ent_thinks_f078(id)) { type = 1U; }
		} else if (cas == 2U || cas == 3U) {
			if (cas == 2U) {
				d0 = sub_E60A(tx, ty, d3);
				if (d0 > 352) { d0 = sub_E5F8(tx, ty, d3); type = (d0 >= 288) ? 3U : 1U; }
			} else {
				d0 = sub_E5F8(tx, ty, d3);
				if (d0 < 288) { d0 = sub_E60A(tx, ty, d3); type = (d0 <= 352) ? 3U : 1U; }
			}
			if (type == 0U) { type = (id == ID_E(E_BALL) || ent_thinks_f078(id)) ? 2U : 3U; }
		}
		if (type == 0U) {
			d0 = sub_E5F8(tx, ty, d3);
			if (d0 < 288) { d0 = sub_E60A(tx, ty, d3); type = (d0 > 352) ? 1U : 3U; }
			else {
				d0 = sub_E60A(tx, ty, d3);
				if (d0 <= 352) { type = 1U; } else { d0 = sub_E5F8(tx, ty, d3); type = 3U; }
			}
		}
	}
	if (type == 3U) { d0 = (d0 + tx) / 2; }
	if (type >= 2U) { tx = d0; }
	ty = d3;
	clamp_zx(p, &tx);
	plp(p)->tx = tx; plp(p)->ty = ty;
	sub_EB7A(p);
}

static void sub_E61A_goalie(u8 p)      /* goalie as the input player */
{
	pl_t* q = plp(p);
	u8 type = 0U, id = mt.holder;
	s16 tx = 0, ty = 0;
	if (mt.holder == ID_NONE || at_rd(p, A_IDIR) != at_rd(mt.holder < NPL ? mt.holder : 0, A_IDIR)) {
		if (mt.holder == ID_NONE) { id = ID_E(E_BALL); }
		if (!(q->e.flags & F_OFF)) {
			q->bspd = sub_DE88_bonus_spd(p);
			if ((u16)q->bspd * 8U >= q->dball) { sub_E7F6(p, E(id), &tx, &ty); sub_E982(p, tx, ty); return; }
		}
		if (E(id)->vx == 0 && E(id)->vy == 0) {
			if ((u8)(at_rd(p, A_AGR) / 2U) > rnd8()) { tx = q->e.x; ty = q->e.y; type = 1U; }
		}
	}
	if (type == 0U) {
		ent_t* e = E(id);
		s16 d3, d0 = -1;
		sub_E7F6(p, e, &tx, &ty);
		d3 = sub_E5E2(p);
		if (tx < 272 || tx > 368) {
			if (tx < 272) { d0 = sub_E60A(tx, ty, d3); if (d0 <= 368) { if (d0 <= 272) { d0 = 272; } } else { d0 = 320; } }
			else { d0 = sub_E5F8(tx, ty, d3); if (d0 <= 272) { if (d0 >= 368) { d0 = 368; } } else { d0 = 320; } }
			type = 3U;
		}
		if (type == 0U) {
			u8 cas = 0U;
			if (at_rd(p, A_IDIR) == 0U) {
				if (ty < 1024) { type = 2U; }
				else if (e->dir == 3U) { cas = 2U; } else if (e->dir == 5U) { cas = 3U; } else if (e->dir == 4U) { cas = 1U; }
			} else {
				if (ty > 128) { type = 2U; }
				else if (e->dir == 7U) { cas = 3U; } else if (e->dir == 1U) { cas = 2U; } else if (e->dir == 0U) { cas = 1U; }
			}
			if (cas == 1U) {
				if (id == ID_E(E_BALL) || ent_thinks_f078(id)) { type = 2U; }
			} else if (cas == 2U || cas == 3U) {
				if (cas == 2U) {
					d0 = sub_E60A(tx, ty, d3);
					if (d0 > 368) { d0 = sub_E5F8(tx, ty, d3); type = (d0 >= 272) ? 4U : 2U; }
				} else {
					d0 = sub_E5F8(tx, ty, d3);
					if (d0 < 272) { d0 = sub_E60A(tx, ty, d3); type = (d0 <= 368) ? 4U : 2U; }
				}
				if (type == 0U) { type = (id == ID_E(E_BALL) || ent_thinks_f078(id)) ? 3U : 4U; }
			}
			if (type == 0U) {
				d0 = sub_E5F8(tx, ty, d3);
				if (d0 < 272) { d0 = sub_E60A(tx, ty, d3); type = (d0 > 368) ? 2U : 4U; }
				else {
					d0 = sub_E60A(tx, ty, d3);
					if (d0 <= 352) { type = 2U; } else { d0 = sub_E5F8(tx, ty, d3); type = 4U; }
				}
			}
		}
		if (type == 4U) { d0 = (d0 + tx) / 2; }
		if (type >= 3U) { tx = (tx + d0) / 2; }
		if (type >= 2U) { ty = (ty + d3) / 2; }
	}
	clamp_zx(p, &tx);
	clamp_zy(p, &ty);
	q->tx = tx; q->ty = ty;
	sub_EB7A(p);
}

static u8 sub_E1F2(u8 p, s16 x, s16 y) { return (x >= zx1(p) && x <= zx2(p) && y >= zy1(p) && y <= zy2(p)) ? 1U : 0U; }

static u8 sub_E188(u8 p)               /* the nearest opponent in the zone */
{
	u8 b = OPP(p), j, found = ID_NONE;
	u16 dist = sub_DE7E(p);
	for (j = 0U; j < 9U; j++) {
		u8 a = b + j;
		s16 x, y;
		if (plp(a)->e.flags & (F_FALL | F_OFF)) { continue; }
		sub_F364(p, &plp(a)->e, &x, &y);
		if (!sub_E1F2(p, x, y)) { continue; }
		if (dist <= DOPP(p, j)) { continue; }
		found = a;
		dist = DOPP(p, j);
	}
	return found;
}

static void sub_E338(u8 p, s16* x) { *x = (*x + zcx(p)) / 2; clamp_zx(p, x); }

static void sub_E344(u8 p, s16* tx, s16* ty)
{
	s16 d0, t;
	if (*ty < zy1(p)) { d0 = zy1(p); } else if (*ty > zy2(p)) { d0 = zy2(p); } else { return; }
	t = *ty; *ty = d0; d0 = iabs(t - *ty);
	if (*tx <= zcx(p)) { *tx += d0; } else { *tx -= d0; }
	clamp_zx(p, tx);
}

static void sub_E2B8(u8 p, u8 a, s16* tx, s16* ty)
{
	s16 x;
	u8 pos = at_rd(a, A_POS), type;
	sub_E338(p, tx);
	x = iabs(*tx - plp(a)->e.x);
	if (pos >= 4U) { pos = 3U; }
	if (pos <= at_rd(p, A_POS)) {
		if (at_rd(p, A_IDIR) == 0U) { if (*ty >= zcy(p)) { x = -x; type = 0U; } else { type = 1U; } }
		else { type = (*ty <= zcy(p)) ? 0U : 1U; }
	} else {
		if (at_rd(p, A_IDIR) == 0U) { type = (*ty <= zcy(p)) ? 0U : 1U; }
		else { if (*ty >= zcy(p)) { x = -x; type = 0U; } else { type = 1U; } }
	}
	if (type == 0U) { *ty += x; sub_E344(p, tx, ty); }
	else { *ty = plp(a)->e.y + plp(a)->e.vy; clamp_zy(p, ty); }
}

static void sub_E246(u8 p, u8 a, s16* tx, s16* ty)
{
	u8 pos = at_rd(a, A_POS);
	if (pos >= 4U) { pos = 3U; }
	if (pos > at_rd(p, A_POS)) {
		if (at_rd(p, A_IDIR) == 0U) { *ty += (*ty >= zcy(p)) ? zy2(p) : zcy(p); }
		else { *ty += (*ty <= zcy(p)) ? zy1(p) : zcy(p); }
	} else {
		if (at_rd(p, A_IDIR) == 0U) { *ty += (*ty <= zcy(p)) ? zy1(p) : zcy(p); }
		else { *ty += (*ty >= zcy(p)) ? zy2(p) : zcy(p); }
	}
	*ty /= 2;
	clamp_zy(p, ty);
}

static void sub_E382(u8 p, u8 a, s16* tx, s16* ty)
{
	if (*tx >= 320) { *tx = 639 - *tx; }
	if (at_rd(p, A_IDIR) != 0U) { *ty = 1151 - *ty; }
	if (*ty >= 208) {
		*tx = plp(a)->e.x + plp(a)->e.vx;
		*ty = plp(a)->e.y + plp(a)->e.vy;
		sub_E2B8(p, a, tx, ty);
	} else {
		s16 i1 = ((*tx - 32) / 32) * 4, i2 = ((*ty - 32) / 32) * 36;
		u16 k = ((at_rd(p, A_POS) != 4U) ? D_AI0 : D_AI1) + (u16)(i1 + i2);
		u8 v[4];
		plat_data_rdn(k, v, 4U);
		*tx = (s16)(v[0] | ((u16)v[1] << 8));
		*ty = (s16)(v[2] | ((u16)v[3] << 8));
		if (plp(a)->e.x >= 320) { *tx = 639 - *tx; }
		if (at_rd(p, A_IDIR) != 0U) { *ty = 1151 - *ty; }
		clamp_zx(p, tx);
	}
}

static void sub_E218(u8 p, u8* a, s16* tx, s16* ty)
{
	if (at_rd(*a, A_POS) < 2U) { return; }
	*a = OWN(p);                       /* the team's goalie */
	*tx = plp(*a)->e.x + plp(*a)->e.vx;
	*ty = plp(*a)->e.y + plp(*a)->e.vy;
}

static void sub_E076(u8 p)             /* the other players, by their position */
{
	pl_t* q = plp(p);
	s16 tx = 0, ty = 0;
	u8 has = 0U;
	if (q->e.flags & F_BUSY) { return; }
	q->rnd = rnd8();
	sub_F346_bonus_int(p);
	if (sub_E854(p)) { return; }
	if (at_rd(p, A_POS) == 0U) { sub_E456(p); return; }
	if (!(q->e.flags & F_OFF) && (u8)(at_rd(p, A_AGR) / 2U) > q->rnd) {
		u8 a = sub_E188(p);
		if (a != ID_NONE) { sub_F364(p, &plp(a)->e, &tx, &ty); has = 1U; }
	}
	if (!has) {
		u8 a = TEAM1(p) ? mt.in1 : mt.in2;    /* the team's own input player */
		ent_t* b = BALL;
		s16 x = b->x + b->vx, y = b->y + b->vy;
		if ((plp(a)->e.flags & F_FALL) && plp(a)->e.spr == 94U && y >= zy1(p) && y <= zy2(p)) { tx = x; ty = y; has = 1U; }
		if (!has) {
			x = plp(a)->e.x + plp(a)->e.vx; y = plp(a)->e.y + plp(a)->e.vy;
			if (at_rd(a, A_POS) >= 3U && at_rd(p, A_POS) >= 3U) { tx = x; ty = y; sub_E382(p, a, &tx, &ty); has = 1U; }
		}
		if (!has) {
			tx = x; ty = y;
			if (at_rd(p, A_POS) == 1U) { sub_E218(p, &a, &tx, &ty); sub_E2B8(p, a, &tx, &ty); }
			else if (tx > zx1(p) && tx < zx2(p)) { sub_E246(p, a, &tx, &ty); }
			else { sub_E2B8(p, a, &tx, &ty); }
		}
	}
	q->tx = tx; q->ty = ty;
	sub_EB7A(p);
}

static void sub_D2DE_input(u8 p)
{
	pl_t* q = plp(p);
	ent_t* e = &q->e;
	if (mt.flags & M_PAUSED) {
		if (e->flags & F_BUSY) { return; }
		if (e->timer != 0U) { return; }
		sub_F346_bonus_int(p);
		if (mt.leg == 2U) {
			u8 k = (at_rd(p, A_IDIR) != 0U) ? 9U : 0U;
			pres_xy(k + IDX(p), &q->tx, &q->ty);
		} else { q->tx = lchx(p); q->ty = lchy(p); }
		if (!(e->flags & F_INVIS)) {
			set_onoff(e);
			if ((e->flags & F_OFF) && !is_onscreen(q->tx, q->ty)) { e->x = q->tx; e->y = q->ty; }
		} else { e->x = q->tx; e->y = q->ty; }
		sub_EB7A(p);
	} else if (p == mt.in1) {
		sub_D520(p);
		if (!(mt.flags & M_COMP1) && onscreen_m16(e)) { sub_D724(p, mt_input1); }
		else { if (e->timer != 0U) { return; } sub_D742_AII(p); }
	} else if (p == mt.in2) {
		sub_D520(p);
		if (!(mt.flags & M_COMP2) && onscreen_m16(e)) { sub_D724(p, mt_input2); }
		else { if (e->timer != 0U) { return; } sub_D742_AII(p); }
	} else {
		if (e->timer != 0U) { return; }
		sub_E076(p);
	}
}

static void sub_D448(u8 p)             /* PreventMoveOnPlayers */
{
	u8 b = OPP(p), j;
	ent_t* e = &plp(p)->e;
	if (mt.flags & M_PAUSED) { return; }
	if (e->flags & F_OFF) { return; }
	for (j = 0U; j < 9U; j++) {
		u8 a = b + j;
		u8 db;
		if (plp(a)->e.flags & F_FALL) { continue; }
		if (DOPP(p, j) > 30U) { continue; }
		if (plp(a)->e.flags & F_OFF) { continue; }
		if ((e->flags & F_FALL) && e->op >= 18U) { e->vx = 0; e->vy = 0; e->op = 18U; }
		db = dirbits_better(e, plp(a)->e.x, plp(a)->e.y);
		if (e->vy > 0) { if (db & DB_DOWN) { e->y -= e->vy; } }
		else if (e->vy < 0) { if (db & DB_UP) { e->y -= e->vy; } }
		if (e->vx > 0) { if (db & DB_RIGHT) { e->x -= e->vx; } }
		else if (e->vx < 0) { if (db & DB_LEFT) { e->x -= e->vx; } }
	}
}

static void sub_FB6C(u8 p)
{
	pl_t* q = plp(p);
	ent_t* e = &q->e;
	if (mt.flags & M_PAUSED) { return; }
	if (e->flags & F_FALL) { return; }
	if (at_rd(p, A_POS) == 0U) {
		if (e->vy > 0) { if (e->y + e->vy > zy2(p)) { e->y -= e->vy; } }
		else if (e->vy < 0) { if (e->y + e->vy < zy1(p)) { e->y -= e->vy; } }
	}
	if (tok_spr != 55U) { return; }       /* freeze team */
	if (at_rd(tok_holder, A_IDIR) == at_rd(p, A_IDIR)) { return; }
	e->x -= e->vx;
	e->y -= e->vy;
}

static void player_think(u8 p)
{
	ent_t* e = &plp(p)->e;
	sub_D2DE_input(p);
	if (e->timer != 0U) { e->timer--; }
	switch (e->think) {
	case THINK_EB7A: sub_EB7A(p); break;
	case THINK_EC0C: sub_EC0C(p); break;
	case THINK_ED56: sub_ED56(p); break;
	case THINK_F078: sub_F078(p); break;
	case THINK_F212: sub_F212(p); break;
	case THINK_F290: sub_F290(p); break;
	case THINK_F2E2: sub_F2E2(p); break;
	case THINK_F334:
	case THINK_F33C: sub_F2E2(p); sub_ED56(p); break;
	default: break;
	}
	sub_D448(p);
	exec_op(p);
	{	/* sub_F6B8: the origin from the sprite */
		u8 s = (u8)(e->spr - ORIGIN_LO);       /* (stored for sprites ORIGIN_LO-119; 0 elsewhere) */
		e->ox = 0; e->oy = 0;
		if (s < 120U - ORIGIN_LO) {
			e->ox = (s8)pgm_read_byte(&sb2_origin[2U * s]);
			e->oy = (s8)pgm_read_byte(&sb2_origin[2U * s + 1U]);
		}
	}
	sub_FB6C(p);
}

static void sub_CEEA_goal_anim(u8 p)   /* the scorer's team celebrates */
{
	u8 b = OWN(p), j;
	for (j = 0U; j < 9U; j++) {
		u8 a = b + j;
		ent_t* e = &plp(a)->e;
		u8 tab = OPT_6026, vel = 0U;
		if (e->flags & (F_FALL | F_INVIS)) { continue; }
		e->flags |= F_BUSY;
		e->op = 0U;
		e->dir &= 4U;
		if (a == p) {
			tab = OPT_6046;
			vel = 5U;
			e->dir = at_rd(a, A_IDIR) ^ 4U;
			if (mt.holder == ID_NONE) { mt.holder = a; }
		}
		set_ops_vel(e, tab, vel);
		e->think = THINK_RTS;
	}
}

/* ---------------------------------------------------------------------------------- tokens */

static void tok_dispose(void)
{
	u8 f, j;
	if (tok_spr == 0U) { return; }
	f = (u8)(tok_spr - 55U);
	if (f >= 2U && f <= 5U) {
		for (j = 0U; j < NPL; j++) {
			u8 t1 = TEAM1(j) ? 1U : 0U, h1 = TEAM1(tok_holder) ? 1U : 0U;
			if (f == 2U && t1 == h1) { continue; }          /* reduce: the other team */
			if (f == 3U && t1 != h1) { continue; }          /* increase: own team */
			if (f == 5U) { if (t1 == h1) { continue; } at_wr(j, A_SPD, plat_cold_rd(COLD(j, 3))); plat_cold_wr(COLD(j, 3), 0U); continue; }
			restore_attrs(j);
		}
	}
	tok_spr = 0U;
	mt.changed = 1U;
}

static void tok_take(u8 spr, u8 p)
{
	tok_dispose();
	plat_sfx(SND_TOKEN);
	tok_secs = 6U;
	tok_spr = spr;
	tok_holder = p;
	mt.changed = 1U;
}

static void tok_apply(u8 tk, u8 p)     /* sub_FC9C_Think_Token: the token's function */
{
	u8 f = (u8)(ent[E_TOKEN1 + tk].spr - 55U), j;
	u8 h1 = TEAM1(p) ? 1U : 0U;
	switch (f) {
	case 0: tok_take(55U, p); break;                    /* freeze team */
	case 1: tok_take(56U, p); break;                    /* reverse joystick */
	case 2: tok_take(57U, p); for (j = 0U; j < NPL; j++) { if ((TEAM1(j) ? 1U : 0U) != h1) { backup_set(j, 100U); } } break;
	case 3: tok_take(58U, p); for (j = 0U; j < NPL; j++) { if ((TEAM1(j) ? 1U : 0U) == h1) { backup_set(j, 250U); } } break;
	case 4: tok_take(59U, p); for (j = 0U; j < NPL; j++) { backup_set(j, 250U); } break;
	case 5: tok_take(60U, p); for (j = 0U; j < NPL; j++) { if ((TEAM1(j) ? 1U : 0U) != h1) {
	            plat_cold_wr(COLD(j, 3), at_rd(j, A_SPD)); at_wr(j, A_SPD, 100U); } } break;
	case 6: mt.holder = p; BALL->ops = OPS_5588; BALL->op = 0U; mt.flags &= (u8)~M_BALLMULT; break;   /* grab ball */
	case 7: {                                           /* transport: to the centre forward */
		u8 c = (u8)(OWN(p) + 8U);
		if (!(plp(c)->e.flags & F_FALL)) { mt.holder = c; BALL->ops = OPS_5588; BALL->op = 0U; mt.flags &= (u8)~M_BALLMULT; }
		break; }
	case 8: tok_take(63U, p); break;                    /* goal door */
	case 9: tok_take(64U, p); break;                    /* shield */
	case 10: init_attrs(p); break;                      /* full energy */
	case 11:                                            /* zap team */
		for (j = 0U; j < 9U; j++) {
			u8 a = OPP(p) + j;
			ent_t* e = &plp(a)->e;
			if (e->flags & (F_OFF | F_FALL)) { continue; }
			if (!sub_FC24(a)) { continue; }
			sub_EEFC_hit_by_tackle(a, p);
			e->op = 0U;
			e->flags |= F_BUSY | F_FALL;
			e->think = THINK_RTS;
			set_ops_vel(e, OPT_5EE6, (e->vx == 0 && e->vy == 0) ? 3U : 4U);
			if (holder_is(a)) { mt.holder = ID_NONE; }
		}
		break;
	default: break;
	}
	init_token(tk);
}

/* ------------------------------------------------------------------------------- items */

static void items_think(void)
{
	u8 k;
	for (k = 0U; k < 4U; k++) {        /* sub_D214_ExecuteOpcodeCoins */
		ent_t* e = &ent[E_COIN1 + k];
		u8 ok = 1U;
		if (!(mt.flags & M_PAUSED)) {
			if (e->flags & F_INVIS) {
				e->timer--;
				if (e->timer != 0U) { ok = 0U; }
				else if (credits[0] >= max_credits) { ok = 0U; }
				else { e->flags &= (u8)~F_INVIS; }
			}
			if (ok) {
				if (dist16(e, mt.in1)) { credits[0] += coins_credits; init_coins(k); plat_sfx(SND_COIN); }
				else if (dist16(e, mt.in2)) { credits[1] += coins_credits; init_coins(k); plat_sfx(SND_COIN); }
			}
		}
		exec_op(ID_E(E_COIN1 + k));
	}
	for (k = 0U; k < 2U; k++) {        /* sub_D272_ExecuteOpcodeToken */
		ent_t* e = &ent[E_TOKEN1 + k];
		u8 p;
		if (mt.flags & M_PAUSED) { continue; }
		if (e->timer != 0U) { e->timer--; if (e->timer != 0U) { continue; } }
		e->flags &= (u8)~F_INVIS;
		if (dist16(e, mt.in1)) { p = mt.in1; } else if (dist16(e, mt.in2)) { p = mt.in2; } else { continue; }
		tok_apply(k, p);
	}
	{	/* sub_D2A4_ExecuteOpcodeEquipment */
		ent_t* e = &ent[E_EQUIP];
		u8 p, kk;
		if (equip_floor == 0U || (mt.flags & M_PAUSED)) { return; }
		if (e->timer != 0U) { e->timer--; if (e->timer != 0U) { return; } }
		e->flags &= (u8)~F_INVIS;
		if (dist16(e, mt.in1)) { p = mt.in1; } else if (dist16(e, mt.in2)) { p = mt.in2; } else { return; }
		e->flags |= F_INVIS;
		equip_floor = 0U;
		plat_sfx(SND_EQUIP);
		plat_cold_wr(COLD(p, 8), e->spr);
		kk = equip_attr(e->spr);
		if (kk < 8U) { equip_helper(p, kk); }
		equip_left--;
	}
}

/* ------------------------------------------------------------------- stars, multipliers ... */

static void star_patch(u8 side_left, u8 i)
{
	/* which team's row is on the left: the one whose sprite index is positive */
	s8* rowL = (star_spr[0][0] >= 0) ? star_spr[0] : star_spr[1];
	s8* rowR = (star_spr[0][0] < 0) ? star_spr[0] : star_spr[1];
	s8 v = side_left ? rowL[i] : rowR[i];
	s8 type = (s8)((v < 0 ? -v : v) - 7);
	u8 st = (type >= 0) ? (u8)(type + 1) : 0U;
	u8 obj = (u8)((side_left ? PATCH_STARL0 : PATCH_STARR0) + i);
	star_state[(side_left ? 0U : 5U) + i] = st;
	if (patch_last[obj] != st) { patch_last[obj] = st; plat_patch(obj, st); }
}
static void stars_draw(void) { u8 i; for (i = 0U; i < 5U; i++) { star_patch(1U, i); star_patch(0U, i); } }

static void star_set(u8 t, u8 i, u8 on)
{
	u8 bit = (u8)(1U << i);
	s8 d = (t == 0U) ? 1 : 2;
	if (on) { if (star_bits[t] & bit) { return; } star_bits[t] |= bit; plat_sfx(SND_STAR); }
	else { if (!(star_bits[t] & bit)) { return; } star_bits[t] &= (u8)~bit; d = (s8)-d; }
	if (star_spr[t][i] >= 0) { star_spr[t][i] += d; } else { star_spr[t][i] -= d; }
}

static void stars_check_hit(void)
{
	ent_t* b = BALL;
	u8 left1, idx;
	if (mt.holder != ID_NONE && !ent_thinks_f078(mt.holder)) { return; }
	if (b->x <= 32) {
		if (b->y < 384 || b->y >= 544) { return; }
		idx = (u8)((b->y - 384) / 32);
		left1 = (star_spr[0][0] >= 0) ? 1U : 0U;
	} else if (b->x >= 608) {
		if (b->y < 608 || b->y >= 768) { return; }
		idx = (u8)((b->y - 608) / 32);
		left1 = (star_spr[0][0] < 0) ? 1U : 0U;
	} else { return; }
	if (TEAM1(mt.thrower)) {
		if (left1) { if (!(star_bits[0] & (1U << idx))) { star_set(0, idx, 1U); inc_score(1U, 2U); draw_scores(); } }
		else if (star_bits[1] & (1U << idx)) { star_set(1, idx, 0U); mt.score[1] -= 2U; draw_scores(); }
	} else {
		if (!left1) { if (!(star_bits[1] & (1U << idx))) { star_set(1, idx, 1U); inc_score(0U, 2U); draw_scores(); } }
		else if (star_bits[0] & (1U << idx)) { star_set(0, idx, 0U); mt.score[0] -= 2U; draw_scores(); }
	}
}

static void stars_full_row(void)       /* Stars.CheckFullRowActivated */
{
	u8 t, i;
	for (t = 0U; t < 2U; t++) {
		if (star_bits[t] == 31U) {
			for (i = 0U; i < 5U; i++) { star_set(t, i, 0U); }
			inc_score(t == 0U ? 1U : 0U, 10U);
			draw_scores();
		}
	}
}

static void stars_switch(void)
{
	u8 i;
	s8 tmp[5];
	for (i = 0U; i < 5U; i++) { star_set(0, i, 0U); star_set(1, i, 0U); }
	memcpy(tmp, star_spr[0], 5); memcpy(star_spr[0], star_spr[1], 5); memcpy(star_spr[1], tmp, 5);
}

static void mult_patch(void)
{
	u8 k;
	for (k = 0U; k < 2U; k++) {
		u8 s = mult_spr[k], st = (s & 0x80U) ? 0U : (u8)(((s - (k == 0U ? 41U : 39U)) & 1U) + 1U);
		u8 obj = (k == 0U) ? PATCH_MULTAC : PATCH_MULTBD;
		if (patch_last[obj] != st) { patch_last[obj] = st; plat_patch(obj, st); }
	}
}

static void mult_check_bounce(u8 left, s16 y1, s16 y2)
{
	ent_t* b = BALL;
	s16 d0 = b->x - 2 * b->vx, d1 = b->y - 2 * b->vy;
	if ((left && d0 >= 64) || (!left && d0 <= 576)) { b->vx = (s8)-b->vx; b->dir = pgm_read_byte(&sb2_mirx[b->dir & 7U]); }
	if (d1 < y1 || d1 > y2) { b->vy = (s8)-b->vy; b->dir = pgm_read_byte(&sb2_miry[b->dir & 7U]); }
}

static void mult_check_enter(void)
{
	ent_t* b = BALL;
	if (mt.holder != ID_NONE) { return; }
	if (mt.flags & M_BALLMULT) { return; }
	if (b->spr > 2U) { return; }
	if (b->x < 24 || b->x > 616) { return; }
	if (b->x < 64) {
		if (b->y > 640 || b->y < 576) { return; }
		if (b->x >= 48 && (b->dir == 0U || b->dir == 4U)) {
			manim = (b->dir == 4U) ? 1U : 0U;
			mt.flags |= M_BALLMULT; b->ops = OPS_55BE; b->op = 0U; manimi = 0U; morgx = 0; morgy = 576;
		} else { mult_check_bounce(1U, 576, 640); }
	} else if (b->x > 576) {
		if (b->y > 576 || b->y < 512) { return; }
		if (b->x <= 592 && (b->dir == 0U || b->dir == 4U)) {
			manim = (b->dir == 4U) ? 2U : 3U;
			mt.flags |= M_BALLMULT; b->ops = OPS_55BE; b->op = 0U; manimi = 0U; morgx = 640; morgy = 512;
		} else { mult_check_bounce(0U, 512, 576); }
	}
}

static void mult_leds(void)            /* ScoreMultipliers.UpdateLeds */
{
	u8 t1 = TEAM1(mt.thrower) ? 1U : 0U, k, up;
	u8 *mine = t1 ? &mult[0] : &mult[1], *theirs = t1 ? &mult[1] : &mult[0];
	k = t1 ? 1U : 0U;                  /* the entity pair of the other team's counter */
	if (*theirs != 0U) {
		(*theirs)--;
		up = 0U;
	} else {
		k ^= 1U;
		if (*mine == 2U) { return; }
		(*mine)++;
		up = 1U;
		plat_sfx(SND_MULT);
	}
	{
		u8 n = up ? *mine : *theirs;
		if (up) {
			if (n == 1U) { mult_spr[k] &= 0x7FU; } else { mult_spr[k]++; }
		} else {
			if (n == 0U) { mult_spr[k] |= 0x80U; } else { mult_spr[k]--; }
		}
	}
	mult_patch();
}

static void mult_update_inside(void)
{
	ent_t* b = BALL;
	s8 ox, oy;
	if (!(mt.flags & M_BALLMULT)) { return; }
	{
		u8 v[2];
		plat_data_rdn(D_MULTANIM + manim * 100U + manimi * 2U, v, 2U);
		ox = (s8)v[0]; oy = (s8)v[1];
	}
	if (ox == 0 && oy == 0) {
		ball_speed_thr(at_rd(mt.thrower, A_THR));
		mt.flags &= (u8)~M_BALLMULT;
		b->ops = OPS_5588; b->op = 0U;
		b->vy = (b->vy >= 0) ? 8 : -8;
	} else {
		manimi++;
		b->x = morgx + ox; b->y = morgy + oy;
		if (manimi == 22U) { mult_leds(); }
	}
}

static void warp_check(void)           /* WarpGateCheckEnter */
{
	ent_t* b = BALL;
	if (mt.holder != ID_NONE) { return; }
	if (b->spr > 2U) { return; }
	if ((b->y < 355 || b->y > 385) && (b->y < 767 || b->y > 797)) { return; }
	if (b->x < 32) { b->x = 608; } else if (b->x > 608) { b->x = 32; } else { return; }
	set_vel(b, b->dir, 8U);
	ball_speed_thr(at_rd(mt.thrower, A_THR));
}

static void domes_check(void)
{
	u8 k;
	if (mt.holder != ID_NONE) { return; }
	if (BALL->spr > 2U) { return; }
	for (k = 0U; k < 2U; k++) {
		ent_t* d = &ent[E_DOMET + k];
		ent_t* b = BALL;
		u8 db;
		if (iabs(b->y - d->y) > 16) { continue; }
		if (iabs(b->x - d->x) > 16) { continue; }
		if (calc_vector(d, b->x, b->y) > 16U) { continue; }
		d->op = 0U;
		db = dirbits_better(d, b->x, b->y);
		if (db == 0U) { continue; }
		b->dir = (u8)dir_of_bits(db);
		set_vel(b, b->dir, 8U);
		b->op = 0U;
		ball_speed_thr(at_rd(mt.thrower, A_THR));
		inc_score(TEAM1(mt.thrower) ? 1U : 0U, 2U);
		draw_scores();
	}
}

static void elec_check(void)
{
	u8 k;
	if (elight != 0U) {
		elight--;
		if (elight == 0U) { elvis = 0U; plat_patch(PATCH_ELECL, 0U); plat_patch(PATCH_ELECR, 0U); }
	}
	if (mt.holder != ID_NONE && !ent_thinks_f078(mt.holder)) { return; }
	if (BALL->spr > 2U) { return; }
	for (k = 0U; k < 2U; k++) {
		ent_t* b = BALL;
		ent_t* eb = &elec_e[k];
		u8 db;
		if (unk_in_rect(eb, b->x, b->y, 15) > 15U) { continue; }
		if (!(elvis & (1U << k))) { elvis |= (u8)(1U << k); plat_patch((u8)(PATCH_ELECL + k), 1U); }
		elight = 2U;
		db = dirbits_better(eb, b->x, b->y);
		if (db == 0U) { continue; }
		b->x = (b->x <= 320) ? 32 : 608;
		b->flags |= F_TEAM1;
		plat_sfx(SND_ELECTRO);
		b->dir = (u8)dir_of_bits(db);
		set_vel(b, b->dir, 8U);
		b->op = 0U;
		ball_speed_thr(at_rd(mt.thrower, A_THR));
	}
}

/* ------------------------------------------------------------------------------------ Match */

static void inc_helper(u8 t, u8 v) { mt.score[t] += v; }
static void inc_score(u8 side1, u8 value)   /* IncScoreWithBonusPoints (side1: team 1) */
{
	u8 t = side1 ? 0U : 1U;
	inc_helper(t, value);
	if (mult[t] != 0U) { inc_helper(t, (mult[t] == 1U) ? value / 2U : value); }
	mt.changed = 1U;
}

static void switch_side(void)          /* SwitchSide (zones and launch positions: slot()) */
{
	u8 i;
	for (i = 0U; i < 9U; i++) {
		u8 a = at_rd(i, A_IDIR), ai1 = plat_data_rd(D_PLATTR + i), ai2 = plat_data_rd(D_PLATTR + 9U + i), t;
		at_wr(i, A_IDIR, at_rd(9U + i, A_IDIR));
		at_wr(9U + i, A_IDIR, a);
		t = plat_cold_rd(ATTR(0, ai1, A_IDIR));
		plat_cold_wr(ATTR(0, ai1, A_IDIR), plat_cold_rd(ATTR(1, ai2, A_IDIR)));
		plat_cold_wr(ATTR(1, ai2, A_IDIR), t);
	}
	stars_switch();
	mt.changed = 1U;
}

static void substitute(u8 p)           /* SubstitutePlayer: the injured goes to the bench */
{
	u8 t = TEAM1(p) ? 0U : 1U, ai = plat_data_rd(D_PLATTR + p), k, j;
	u8 tmp[8];
	for (k = 0U; k < 8U; k++) { plat_cold_wr(ATTR(t, ai, 3U + k), (u8)((at_rd(p, A_AGR + k) / 10U) * 10U)); }
	/* the person rotates through the substitutes 9, 10, 11 (Person.CopySubstituteTo) */
	for (k = 0U; k < 8U; k++) { tmp[k] = plat_cold_rd(ATTR(t, ai, 3U + k)); }
	for (k = 0U; k < 8U; k++) { plat_cold_wr(ATTR(t, ai, 3U + k), plat_cold_rd(ATTR(t, 9U, 3U + k))); }
	for (j = 9U; j < 11U; j++) {
		for (k = 0U; k < 8U; k++) { plat_cold_wr(ATTR(t, j, 3U + k), plat_cold_rd(ATTR(t, j + 1U, 3U + k))); }
	}
	for (k = 0U; k < 8U; k++) { plat_cold_wr(ATTR(t, 11U, 3U + k), tmp[k]); }
}

static void medic_step(void)           /* AnimMedic */
{
	ent_t *m1 = &ent[E_MEDIC1], *m2 = &ent[E_MEDIC2];
	u8 p = mt.injured;
	ent_t* q;
	if (m1->flags & F_INVIS) { return; }
	q = &plp(p)->e;
	if (injstate == 0) {
		u8 db = dirbits_simple(m2, inj11x, inj11y);
		if (db != 0U) {
			s8 dir;
			m2->dir = (u8)dir_of_bits(db); set_ops_vel(m2, OPT_6066, 2U); m2->op = 0U;
			db = dirbits_simple(m1, inj10x + q->x, inj10y);
			dir = dir_of_bits(db);
			if (dir < 0) { m1->vx = 0; m1->vy = 0; } else { m1->dir = (u8)dir; set_ops_vel(m1, OPT_6066, 2U); m1->op = 0U; }
			return;
		}
		inj11y = q->y;
		if (q->x <= 320) { inj10x = -26; inj11x -= 4; } else { inj10x = 26; inj11x += 4; }
		injstate++;
	}
	if (injstate == 1) {
		u8 db = dirbits_simple(m2, inj11x, inj11y);
		if (db != 0U) {
			s8 dir;
			m2->dir = (u8)dir_of_bits(db); set_ops_vel(m2, OPT_6066, 2U);
			db = dirbits_simple(m1, inj10x + q->x, inj10y);
			dir = dir_of_bits(db);
			if (dir < 0) { m1->vx = 0; m1->vy = 0; } else { m1->dir = (u8)dir; set_ops_vel(m1, OPT_6066, 2U); m1->op = 0U; }
			return;
		}
		mt.text = TXT_INJURED;
		m2->vy = 0;
		inj10y = inj11y;
		if (q->x <= 320) { q->vx = 2; m2->vx = 2; m2->ops = OPS_5DAA; inj11x = 592; }
		else { m2->vx = -2; q->vx = -2; m2->ops = OPS_5DA6; inj11x = 48; }
		injstate++;
	}
	if (injstate == 2) {
		s16 tx = inj10x + q->x, ty = inj10y;
		u8 db = dirbits_simple(m1, tx, ty);
		if (ty != m1->y) {
			s8 dir = dir_of_bits(db);
			if (dir < 0) { dir = 0; }
			m1->dir = (u8)dir; set_ops_vel(m1, OPT_6066, 2U);
			return;
		}
		q->ops = OPS_5B76;
		if (m2->ops == OPS_5DA6) { m1->ops = OPS_5DB6; m2->ops = OPS_5DAE; }
		else { m1->ops = OPS_5DAE; m2->ops = OPS_5DB6; }
		injstate++;
	}
	/* 3 */
	m1->vx = m2->vx; m1->vy = m2->vy;
	if (m1->x + 16 >= mt.scrollx && m1->x + 16 - 352 <= mt.scrollx) { return; }
	mt.flags &= (u8)~M_INJURED;
	substitute(p);
	mt.text = TXT_VS;
	{
		u8 subs = plat_cold_rd(COLD(p, 14));
		init_attrs(p);
		plat_cold_wr(COLD(p, 14), (u8)(subs + 1U));
	}
	q->timer = 25U;
	plp(p)->tx = 320; plp(p)->ty = 576;
	q->flags &= (u8)~F_BUSY;
	q->y = 576;
	q->x = (q->x <= 320) ? 48 : 592;
	if (at_rd(p, A_IDIR) == 0U) { q->y += 32; } else { q->y -= 32; }
	sub_EB7A(p);
	mt.injured = ID_NONE;
	ent[E_CENTRE].flags &= (u8)~F_BUSY;
	m1->flags |= F_INVIS;
	m2->flags |= F_INVIS;
	draw_scores();
}

static void sub_F6DC_injured_init_medic(u8 p)
{
	ent_t* q = &plp(p)->e;
	ent_t *m1 = &ent[E_MEDIC1], *m2 = &ent[E_MEDIC2];
	if (mt.injured != ID_NONE && (plp(mt.injured)->e.flags & F_BUSY)) { return; }
	plat_sfx(SND_HURT);
	if (TEAM1(p)) { mt.in1 = p; } else { mt.in2 = p; }
	q->ops = OPS_5B72; q->op = 0U;
	q->x &= ~1; q->y &= ~1;
	if (q->x > 592) { q->x = 592; }
	if (q->x < 48) { q->x = 48; }
	if (q->y < 48) { q->y = 48; }
	if (q->y > 1104) { q->y = 1104; }
	mt.injured = p;
	mt.holder = ID_E(E_CENTRE);
	ent[E_CENTRE].flags |= F_BUSY;
	ent[E_CENTRE].x = q->x; ent[E_CENTRE].y = q->y;
	inj10x = inj11x = q->x; inj10y = inj11y = q->y;
	injstate = 0;
	m1->y = q->y; m2->y = q->y;
	if (q->x <= 320) { m2->x = 592; m1->x = 560; inj10x = -26; inj11x += 32; }
	else { m2->x = 48; m1->x = 80; inj10x = 26; inj11x -= 32; }
	if (q->y <= 576) { inj10y += 32; } else { inj10y -= 32; }
	mt.flags |= M_PAUSED | M_INJURED;
	m1->flags &= (u8)~F_INVIS;
	m2->flags &= (u8)~F_INVIS;
	inc_score(TEAM1(p) ? 0U : 1U, 10U);
}

static u8 nearest_ball(u8 b)           /* GetPlayerNearestToBall (<=: the last of equals) */
{
	u8 j, found = b;
	u16 d = 0xFFFFU;
	for (j = 0U; j < 9U; j++) { if (plp(b + j)->dball <= d) { d = plp(b + j)->dball; found = b + j; } }
	return found;
}

static void check_goal(void)
{
	ent_t* b = BALL;
	u8 mark, own = 0U;
	if (mt.holder != ID_NONE) { return; }
	if (mt.flags & M_PAUSED) { return; }
	if (b->spr > 2U) { return; }
	if (b->x < 272 || b->x > 368) { return; }
	if (b->y < 32 && b->vy < 0) { mark = 1U; }
	else if (b->y > 1120 && b->vy > 0) { mark = 0U; }
	else { return; }
	if (mt.leg & 1U) { mark ^= 1U; }   /* _reverseSide */
	if (tok_spr == 63U) {              /* goal door: only the holder's goal counts */
		u8 ok = (at_rd(tok_holder, A_IDIR) == 0U) ? (mark != (mt.leg & 1U)) : (mark == (mt.leg & 1U));
		if (!ok) { return; }
	}
	if (TEAM1(mt.thrower)) { if (!mark) { mt.thrower = mt.in2; mt.text = TXT_OWNGOAL; own = 1U; } }
	else { if (mark) { mt.thrower = mt.in1; mt.text = TXT_OWNGOAL; own = 1U; } }
	if (!own) { mt.text = TEAM1(mt.thrower) ? TXT_SCORED1 : TXT_SCORED2; }
	b->flags |= F_INVIS;
	plat_sfx(SND_CROWD);
	inc_score(mark, 10U);
	b->x = 320; b->y = 576; b->vx = 0; b->vy = 0;
	mt.flags |= M_PAUSED;
	plat_cold_wr(COLD(mt.thrower, 11), (u8)(plat_cold_rd(COLD(mt.thrower, 11)) + 1U));
	sub_CEEA_goal_anim(mt.thrower);
	draw_scores();
}

static void center_on(ent_t* e)        /* CenterScreenOnEntity */
{
	s16 d0, s, d2;
	d0 = e->x - 160; s = mt.scrollx;
	d2 = iabs(d0 - s); d2 >>= 3; d2++; if (d2 > 16) { d2 = 16; }
	if (mt.leg >= 2U || d2 >= 2) {
		if (d0 > s) { s += d2; if (s > d0) { s = d0; } if (s > 320) { s = 320; } }
		else if (d0 < s) { s -= d2; if (s < d0) { s = d0; } if (s < 0) { s = 0; } }
	}
	mt.scrollx = s;
	d0 = e->y - 92; s = mt.scrolly;
	d2 = iabs(d0 - s); d2 >>= 3; d2++; if (d2 > 16) { d2 = 16; }
	if (d0 > s) { s += d2; if (s > d0) { s = d0; } if (s > 968) { s = 968; } }
	else if (d0 < s) { s -= d2; if (s < d0) { s = d0; } if (s < 0) { s = 0; } }
	mt.scrolly = s;
}

static u8 at_launch(u8 p) { return plp(p)->e.x == lchx(p) && plp(p)->e.y == lchy(p) && plp(p)->e.dir == at_rd(p, A_IDIR); }

static void anim_goal_to_launch(void)  /* HandleAnimGoalToInitLaunch */
{
	u8 j;
	if (mt.flags & M_LAUNCH) { return; }
	if (mt.holder != ID_NONE) {
		if (E(mt.holder)->flags & F_BUSY) { return; }
		if (mt.text == TXT_NONE) { mt.text = TXT_VS; }
	}
	mt.holder = ID_E(E_CENTRE);
	ent[E_CENTRE].x = 320; ent[E_CENTRE].y = 576;
	ent[E_CENTRE].flags &= (u8)~F_BUSY;
	if (mt.scrolly != 484) { return; }
	BALL->flags |= F_INVIS;
	tok_dispose();
	for (j = 0U; j < NPL; j++) { if (!at_launch(j)) { return; } }
	ent[E_DECK].op = 0U;
	mt.holder = ID_NONE;
	mt.flags |= M_LAUNCH;
	if (mt.legtime == mt.legdur && mt.leg < 2U) { plat_sfx(SND_GETREADY); }   /* the start of a half */
	BALL->flags |= F_INVIS;
	BALL->x = 320; BALL->y = 576; BALL->vx = 0; BALL->vy = 0;
	mt.flags &= (u8)~M_BALLMULT;
}

static void handle_deck(void)
{
	if (!(mt.flags & M_LAUNCH)) { return; }
	if (ent[E_DECK].op < 19U) { return; }
	if (ent[E_DECK].op != 19U) {
		if (BALL->op < 11U) { return; }
		if (BALL->op != 11U) {
			if (BALL->op != 21U) { return; }
			if (mt.leg != 2U) { mt.flags &= (u8)~M_PAUSED; }
			mt.flags &= (u8)~M_LAUNCH;
			mt_input1 = 0U; mt_input2 = 0U;
			mt.text = TXT_NONE;
		} else { ent[E_HILAUNCH].flags &= (u8)~F_INVIS; plat_sfx(SND_LAUNCH); }
	} else {
		BALL->flags &= (u8)~F_INVIS;
		BALL->ops = OPS_561E;
		BALL->op = 0U;
	}
}

static void handle_time(void)
{
	mt.secsub -= 2;
	if (mt.secsub <= 0) {
		mt.secsub = 50;
		stars_full_row();
		if (!(mt.flags & M_PAUSED)) { mt.legtime--; }
		if (tok_spr != 0U) { tok_secs--; }
		mt.changed = 1U;
		if (tok_secs == 0U) { tok_dispose(); }
		if (!(mt.flags & M_PAUSED) && mt.legtime == 0U) {
			mt.leg++;
			switch_side();
			mt.flags |= M_PAUSED;
			mt.legtime = mt.legdur;
			mt.text = (mt.leg != 2U) ? TXT_HALFTIME : TXT_MATCHOVER;
			plat_sfx(SND_HORN);
			if (mt.leg == 1U) { plat_sfx(SND_ICECREAM); }   /* the break: "ICE CREAM!" */
		}
	}
	flashT--;
	if (flashT < 0) {
		u8 t = flashA;
		flashT = (s8)flashB; flashA = flashB; flashB = t;
		ent[E_MEDIC1].flags ^= F_TEAM1;
		ent[E_MEDIC2].flags ^= F_TEAM1;
		ind_vis ^= 7U;
	}
}

static void deck_patch(void)
{
	u8 s = ent[E_DECK].spr, st = (s < 140U) ? 0U : (s < 144U) ? 1U : 2U;
	if (patch_last[PATCH_DECK] != st) { patch_last[PATCH_DECK] = st; plat_patch(PATCH_DECK, st); }
	{
		u8 k;
		for (k = 0U; k < 2U; k++) {
			u8 d = (ent[E_DOMET + k].spr == 136U) ? 1U : 0U;
			if (patch_last[PATCH_DOMET + k] != d) { patch_last[PATCH_DOMET + k] = d; plat_patch((u8)(PATCH_DOMET + k), d); }
		}
	}
}

static u8 match_over_check(void)
{
	u8 j;
	if (mt.leg != 2U || mt.scrolly != 484 || (mt.flags & M_LAUNCH)) { return 0U; }
	for (j = 0U; j < NPL; j++) {
		u8 k = ((at_rd(j, A_IDIR) != 0U) ? 9U : 0U) + IDX(j);
		s16 x, y;
		pres_xy(k, &x, &y);
		if (plp(j)->e.x != x || plp(j)->e.y != y || plp(j)->e.dir != at_rd(j, A_IDIR)) { return 0U; }
	}
	return 1U;
}

void match_tick(void)                  /* Match.Iterate / Update */
{
	u8 j;
	if (mt.flags & M_PAUSED) { anim_goal_to_launch(); handle_deck(); }
	if (!(BALL->flags & F_INVIS)) {
		ball_velocity();
		mult_check_enter();
		mult_update_inside();
		stars_check_hit();
		warp_check();
		domes_check();
		elec_check();
		if (!(mt.flags & M_PAUSED)) {
			dist_ball((mt.holder != ID_NONE) ? mt.holder : ID_E(E_BALL));
			if (mt.in1 != mt.holder) { mt.in1 = nearest_ball(0U); }
			if (mt.in2 != mt.holder) { mt.in2 = nearest_ball(9U); }
		}
	}
	medic_step();
	if (!(mt.flags & M_PAUSED)) {      /* CalcDistanceBetweenOnscreenPlayers */
		u8 a, b;
		for (a = 0U; a < 9U; a++) {
			s16 x, y;
			if (plp(a)->e.flags & F_OFF) { continue; }
			x = plp(a)->e.x + plp(a)->e.ox; y = plp(a)->e.y + plp(a)->e.oy;
			for (b = 9U; b < NPL; b++) {
				u16 d;
				u8 d8;
				if (plp(b)->e.flags & F_OFF) { continue; }
				d = calc_vector(&plp(b)->e, x, y) >> 1;
				d8 = (d > 255U) ? 255U : (u8)d;
				dopp[a][b - 9U] = d8;
			}
		}
	}
	for (j = 0U; j < 9U; j++) { player_think((u8)(9U + j)); player_think(j); }
	exec_op(ID_E(E_DECK));
	exec_op(ID_E(E_DOMET));
	exec_op(ID_E(E_DOMEB));
	exec_op(ID_E(E_HILAUNCH));
	items_think();
	exec_op(ID_E(E_BALL));
	exec_op(ID_E(E_MEDIC1));
	exec_op(ID_E(E_MEDIC2));
	check_goal();
	{	/* MoveBallPlayersMedicsHandleWallsAndBounce */
		if (mt.holder == ID_NONE && !(mt.flags & M_BALLMULT)) { move_walls(BALL, (BALL->spr <= 2U) ? 32 : 24, 1U); }
		for (j = 0U; j < NPL; j++) { move_walls(&plp(j)->e, 48, 0U); }
		move_walls(&ent[E_MEDIC1], 48, 0U);
		move_walls(&ent[E_MEDIC2], 48, 0U);
	}
	{
		ent_t* focus = BALL;
		if (mt.holder != ID_NONE) {
			ent_t* h = E(mt.holder);
			if (!(mt.flags & M_PAUSED)) {
				ent_t* b = BALL;
				u8 s = h->spr;
				s16 dx, dy;
				b->x = h->x; b->y = h->y; b->vx = h->vx; b->vy = h->vy;
				dx = h->ox - 8; dy = h->oy - 8;
				if (s < BALLD_N) {                 /* (0 past BALLD_N) */
					dx += (s8)pgm_read_byte(&sb2_balldelta[2U * s]);
					dy += (s8)pgm_read_byte(&sb2_balldelta[2U * s + 1U]);
				}
				if (b->spr == 0U) { dx -= 4; dy -= 4; }
				b->x += dx; b->y += dy;
			}
			focus = h;
		}
		center_on(focus);
	}
	handle_time();
	deck_patch();
	stars_draw();
	mt.over = match_over_check();
}

void match_init(u8 team1, u8 team2, u8 comp1, u8 comp2, u8 legdur, u32 seed)
{
	u8 j, k;
	memset(&mt, 0, sizeof(mt));
	r1 = 0x31415926UL ^ seed; r2 = 0x53589793UL + seed;
	mt.team[0] = team1; mt.team[1] = team2;
	mt.flags = (comp1 ? M_COMP1 : 0U) | (comp2 ? M_COMP2 : 0U) | M_PAUSED;
	two_pl = (u8)(!comp1 && !comp2);
	max_credits = two_pl ? 2000U : 1100U;
	mt.legdur = legdur; mt.legtime = legdur; mt.secsub = 50;
	mt.text = TXT_VS;
	mt.holder = ID_NONE; mt.thrower = 8U; mt.injured = ID_NONE;
	mt.in1 = 8U; mt.in2 = 17U;
	ballspeed = 0U; dirA = dirB = 0U; flashA = 6U; flashB = 2U; flashT = 6;
	tok_secs = 0U; tok_spr = 0U; tok_holder = 0U; injstate = -1;
	ebhits = 0U; mult[0] = mult[1] = 0U; manim = 0U; manimi = 0U;
	mult_spr[0] = 41U | 0x80U; mult_spr[1] = 39U | 0x80U;
	star_bits[0] = star_bits[1] = 0U;
	for (k = 0U; k < 5U; k++) { star_spr[0][k] = 6; star_spr[1][k] = -6; }
	elight = 0U; elvis = 0U;
	credits[0] = credits[1] = 0U;
	mt_input1 = mt_input2 = 0U;
	ind_vis = 0U;
	elec_e[0].x = 20; elec_e[0].y = 880; elec_e[0].ox = -4; elec_e[0].oy = 0;
	elec_e[1].x = 620; elec_e[1].y = 272; elec_e[1].ox = 4; elec_e[1].oy = 0;
	for (j = 0U; j < N_PATCH; j++) { patch_last[j] = 0xFFU; }
	/* entities and players from the ST's initial records */
	for (j = 0U; j < N_ENTS; j++) { plat_data_rdn(D_ENT0 + (u16)j * 16U, (u8*)&ent[j], 16U); }
	for (j = 0U; j < NPL; j++) { plat_data_rdn(D_PL0 + (u16)j * 16U, (u8*)&pl[j].e, 16U); }
	memset(dopp, 0, sizeof(dopp));
	for (j = 0U; j < NPL; j++) {

		plp(j)->dball = 0U; plp(j)->tx = 0; plp(j)->ty = 0; plp(j)->rnd = 0U; plp(j)->bspd = 0U;
	}
	/* the persons' attributes: health, direction, position from the ST; the rest from the team's groups */
	for (j = 0U; j < 24U; j++) {
		u8 t = (j < 12U) ? 0U : 1U, i = (u8)(j % 12U), g = (i < 9U) ? (u8)(i / 3U) : 3U;
		for (k = 0U; k < 3U; k++) { plat_cold_wr(ATTR(t, i, k), plat_data_rd(D_ATTR0 + j * 3U + k)); }
		for (k = 0U; k < 8U; k++) {      /* (two players: every attribute 170, as the original's two-player game) */
			plat_cold_wr(ATTR(t, i, 3U + k), two_pl ? 170U : plat_data_rd(D_TEAM_GROUPS + mt.team[t] * 32U + g * 8U + k));
		}
	}
	for (j = 0U; j < NPL; j++) {
		for (k = 0U; k < 8U; k++) { plat_cold_wr(COLD(j, k), 0U); }
		init_attrs(j);
	}
	for (k = 0U; k < 4U; k++) { init_coins(k); }
	init_token(0U);
	init_token(1U);
	init_equipment();
	mt.scrollx = 160;                  /* (640 - 320) / 2 */
	mt.scrolly = 484;                  /* (1152 - 184) / 2 */
	mt.changed = 1U;
	deck_patch();
	stars_draw();
	mult_patch();
	plat_patch(PATCH_ELECL, 0U);
	plat_patch(PATCH_ELECR, 0U);
}
