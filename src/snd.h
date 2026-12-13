/* Sound effects (src/snd.c, src/snd.s, src/snd_mix.s) */
#ifndef SND_H
#define SND_H
#include <stdint.h>
void snd_init(void);
void snd_play(uint8_t id);                 /* SND_* (gen/sb2_snd.h) */
void snd_stop(void);
void snd_fill(uint8_t (*room)(void));      /* room(): nonzero while there is safe time for SPI RAM reads */
void snd_read(uint8_t bank, uint16_t pos, uint8_t* dst, uint8_t n);   /* provided by main.c */
#endif
