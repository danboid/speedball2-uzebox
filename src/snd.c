/*
 * Sound effects: two 2-bit ADPCM voices (the KungFuMasterAudio mixer's codec, as in KungFUze),
 * mixed in the foreground into a 128-byte queue that src/snd.s plays at 7867 Hz. The clips are in
 * SPI RAM (bank SB2_SND_BANK); which clip plays for which event comes from sounds/sounds.txt
 * (gen/sb2_snd.c). GPL version 3 or later, as the codec it decodes (third_party/kfa_mixer).
 */
#include <stdint.h>
#include <avr/pgmspace.h>
#include "sb2_snd.h"
#include "snd.h"

typedef struct {
	uint16_t position, bytes;       /* 0: SPI RAM address (bank SB2_SND_BANK), bytes left */
	uint16_t unused0[2];            /* [0]: the SPI RAM bank */
	uint16_t samplesLo, samplesHi;  /* 8 */
	uint8_t  packed, unused;        /* 12 */
	uint8_t  bits, accumulator, state, gain, index, count, active;   /* 14-20 */
	uint8_t  buffer[32];            /* 21 */
} voice_t;                          /* 53 bytes: src/snd_mix.s uses these offsets */
_Static_assert(sizeof(voice_t) == 53, "voice layout (src/snd_mix.s)");

extern voice_t snd_voices[2];                    /* 0x0E80 (src/snd.s) */
extern volatile uint8_t MixerReadIndex, MixerWriteIndex, MixerSamples[128];
extern uint8_t snd_prio[2];
extern uint8_t snd_mix2(uint8_t n);              /* src/snd_mix.s */

const uint8_t snd_adpcm2_tab[90][8] PROGMEM = {
#include "../third_party/kfa_mixer/codecs/adpcm2_table.inc"
};

void snd_init(void)
{
	snd_voices[0].active = 0U;
	snd_voices[1].active = 0U;
	MixerReadIndex = 0U;
	MixerWriteIndex = 0U;
	MixerSamples[127] = 128U;                    /* the silent sample repeated while the queue is empty */
}

void snd_play(uint8_t id)
{
	const snd_clip_t* c = &sb2_snd[id];
	uint16_t n = pgm_read_word(&c->samples);
	uint8_t vp = pgm_read_byte(&c->vp), v = vp & 1U, pr = (vp >> 1) & 63U;
	voice_t* p = &snd_voices[v];
	if (n == 0U || (p->active && pr < snd_prio[v])) { return; }
	p->active = 0U;
	p->position = pgm_read_word(&c->addr);
	p->unused0[0] = vp >> 7;                     /* (the clip's SPI RAM bank) */
	p->bytes = pgm_read_word(&c->bytes);
	p->samplesLo = n;
	p->samplesHi = 0U;
	p->accumulator = 128U;
	p->state = 0U;
	p->gain = pgm_read_byte(&c->gain);
	p->packed = p->bits = p->index = p->count = 0U;
	snd_prio[v] = pr;
	p->active = 1U;
}

void snd_stop(void)
{
	snd_voices[0].active = 0U;
	snd_voices[1].active = 0U;
}

/* top up the queue while room() says there is safe time (the refills read SPI RAM) */
void snd_fill(uint8_t (*room)(void))
{
	uint8_t v;
	while ((snd_voices[0].active || snd_voices[1].active) && room()) {
		if (snd_mix2(32U)) { continue; }
		for (v = 0U; v < 2U; v++) {              /* a voice waiting for bytes, or the queue full */
			voice_t* p = &snd_voices[v];
			if (p->active && !p->bits && p->index == p->count) {
				uint8_t m = (p->bytes > 32U) ? 32U : (uint8_t)p->bytes;
				if (!m) { p->active = 0U; continue; }
				snd_read((uint8_t)p->unused0[0], p->position, p->buffer, m);
				p->position += m; p->bytes -= m; p->index = 0U; p->count = m;
				goto again;
			}
		}
		return;                                  /* (the queue is full) */
	again:;
	}
}
