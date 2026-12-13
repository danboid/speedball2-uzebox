/* Speedball 2 match engine: a C port of the C# remake "Speedball 2 - WIP 02" (Match, Entity, Player,
** Token, Stars, ScoreMultipliers, Electrobounces, BounceDomes), itself a translation of the Atari ST
** game's 68000 code. Function names keep the original's addresses (sub_EB7A ...). */
#ifndef MATCH_H
#define MATCH_H
#include <stdint.h>
#include "sb2_data.h"
#include "sb2_rom.h"
#include "sb2_snd.h"

typedef uint8_t  u8;
typedef int8_t   s8;
typedef uint16_t u16;
typedef int16_t  s16;
typedef uint32_t u32;
typedef int32_t  s32;

/* entity flags (Entity._flags) */
#define F_BUSY   0x01
#define F_JUMP   0x02
#define F_THROW  0x04
#define F_TEAM1  0x08      /* players: team 1 (blue); ball: electrobounced; medics: blue this flash */
#define F_FALL   0x10
#define F_TACKLE 0x20
#define F_OFF    0x40
#define F_INVIS  0x80

typedef struct {
	u16 ops;               /* animation list: offset into sb2_ops (0xFFFF: none) */
	s16 x, y;              /* ST arena pixels */
	s8  vx, vy;
	u8  op;                /* index in the list */
	u8  dir;               /* 0 up, clockwise */
	u8  timer;
	u8  spr;               /* sprite index */
	u8  flags;
	s8  ox, oy;            /* origin */
	u8  think;             /* players: THINK_* */
} ent_t;

/* attribute order (Attributes) */
#define A_HEALTH 0
#define A_IDIR   1
#define A_POS    2
#define A_AGR    3
#define A_ATT    4
#define A_DEF    5
#define A_SPD    6
#define A_THR    7
#define A_POW    8
#define A_STA    9
#define A_INT    10

typedef struct {
	ent_t e;
	u16 dball;             /* distance to the ball */
	s16 tx, ty;            /* target */
	u8  rnd;
	u8  bspd;              /* _unkBonusFromSpd */
} pl_t;                    /* (_distanceToOpposingPlayers: one 9 x 9 table, dopp[], in match.c) */

/* entity ids: players 0-8 team 1, 9-17 team 2; then the sb2_ent0 entities */
#define NPL     18
#define ID_E(n) (NPL + (n))
#define ID_NONE 255

#define M_COMP1    0x01
#define M_COMP2    0x02
#define M_BALLMULT 0x04
#define M_INJURED  0x08
#define M_LAUNCH   0x20
#define M_PAUSED   0x80

enum { TXT_NONE, TXT_VS, TXT_INJURED, TXT_OWNGOAL, TXT_SCORED1, TXT_SCORED2, TXT_HALFTIME, TXT_MATCHOVER };

typedef struct {
	u8  flags;
	u8  leg;
	u8  legdur, legtime;
	s8  secsub;
	u8  text;
	u8  team[2];           /* team numbers (0-15) */
	u16 score[2];
	u8  holder, in1, in2, thrower, injured;
	s16 scrollx, scrolly;
	u8  over;              /* the match is over (players back in their places) */
	u8  changed;           /* HUD: something to redraw */
} match_pub_t;

extern match_pub_t mt;
extern pl_t  pl[NPL];
extern ent_t ent[N_ENTS];
extern u8 mt_input1, mt_input2;      /* Input bits: 1 up, 2 down, 4 left, 8 right, 0x80 button */
extern u8 ind_vis;                   /* indicators visible this flash: 1 team 1, 2 team 2, 4 goal posts */
extern u8 star_state[10];            /* patch states, kept for the drawing code */

void match_init(u8 team1, u8 team2, u8 comp1, u8 comp2, u8 legdur, u32 seed);
void match_tick(void);               /* one 25 Hz update (Match.Iterate) */
ent_t* ent_of(u8 id);

/* provided by main.c */
void plat_patch(u8 obj, u8 state);   /* draw a fixed object's state into the pitch map */
#include "snd.h"
void plat_sfx(u8 id);                /* a sound effect (SND_*, gen/sb2_snd.h): queued, played after the update */
/* the players' attributes (health, initial direction, position, agr att def spd thr pow sta int):
** 18 x 11 bytes in SPI RAM bank 0, in the text page's unused rows (src/main.c clears rows 0-23 only) */
#define SB2_SPI_AT  (SB2_SPI_TEXT + 24U * 32U)
u8 at_rd(u8 p, u8 k);                /* a player's attribute (the position from SRAM: no SPI RAM access) */        /* play a sound effect (SND_*, gen/sb2_snd.h; src/snd.c) */
u8   plat_cold_rd(u16 off);          /* cold player data in SPI RAM */
u8   plat_data_rd(u16 off);          /* the match's rarely read tables (SPI RAM, SB2_SPI_DATA + D_...) */
void plat_data_rdn(u16 off, u8* dst, u8 n);
void plat_cold_wr(u16 off, u8 v);
#define COLD(p, k)  (SB2_SPI_COLD + (u16)(p) * 16U + (k))   /* k: 0-7 temporary attributes, 8 equipment,
                                                               9 its backup, 10 backup temp, 11 goals, 12 tackles,
                                                               13 saved, 14 substitutions, 15 possession */
#define ATTR(t, i, k) (SB2_SPI_ATTR + ((u16)(t) * 12U + (i)) * 11U + (k))
#endif
