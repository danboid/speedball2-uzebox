/*
 * The sound output: update_sound, called by the kernel's video core every scanline, plays the
 * mixer's sample queue (filled in the foreground by src/snd.c and src/snd_mix.s). Each sample is
 * played for two scanlines (7867 Hz), which halves both the sample data and the mixing time.
 *
 * Adapted from KungFUze's src/kfm_sound.s (its music generator and crash log removed); like that,
 * it replaces the stock inline mixer's update_sound on the same cycle contract, so Mode 748 and
 * the kernel's sync code need no change:
 *   ZL bit 0 (pre/post-equalising): the SYNC rising edge's sbi completes 62 cycles after entry
 *   ZL bit 1 (normal HSYNC):        the sbi completes 129 cycles after entry
 *   total, including ret: 189 cycles with either bit set (188 with neither)
 * Every branch is balanced. Destroys Z and r0 (r1 is left alone).
 *
 * The queue: 128 bytes at 0x0E00 (indices 0-127); an empty queue repeats the last sample played.
 * The kernel's sound engine is not linked (the Makefile leaves it out); the few symbols its core
 * still refers to are defined at the end (as KungFUze's src/kfm_nokernsnd.s).
 *
 * SRAM 0x0E00-0x0EFF (below the RAM tiles' top, KFM_SRAM_TOP):
 *   0x0E00 the queue (128), 0x0E80 the two voices (2 x 53), 0x0EEA the indices and state,
 *   0x0EF0 the kernel's 16-colour palette (M74_PAL_OFF, src/m74cfg.h)
 */
#include <avr/io.h>
#include <defines.h>

.global MixerSamples
.global snd_voices
.global MixerReadIndex
.global MixerWriteIndex
.global snd_half
.global snd_prio
.set MixerSamples,    0x800E00
.set snd_voices,      0x800E80
.set MixerReadIndex,  0x800EEA
.set MixerWriteIndex, 0x800EEB
.set snd_half,        0x800EEC
.set snd_prio,        0x800EED      ; 2 bytes: the priority of the sound on each voice

/* n cycles (n >= 3), using r19 */
.macro DELAY n
	ldi   r19,     (\n) / 3
1:	dec   r19
	brne  1b
.rept (\n) % 3
	nop
.endr
.endm

.global update_sound
.section .text.snd_update_sound

update_sound:
	push  r18                          ; 2   (2)
	push  r19                          ; 2   (4)
	mov   r18,     ZL                  ; 1   (5)
	lds   r19,     snd_half            ; 2   (7)  every other line: the next sample
	subi  r19,     0x80                ; 1   (8)
	sts   snd_half, r19                ; 2   (10)
	lds   ZL,      MixerReadIndex      ; 2   (12)
	lds   r0,      MixerWriteIndex     ; 2   (14)
	cp    ZL,      r0                  ; 1   (15)
	breq  1f                           ; 1 / 2
	ldi   ZH,      hi8(MixerSamples)   ; 1   (17)
	ld    r0,      Z                   ; 2   (19)
	sbrc  r19,     7                   ; 1 / 2
	inc   ZL                           ; 1   (21) (the second line of the pair: advance)
	rjmp  2f                           ; 2   (23)
1:	dec   ZL                           ; 1   (18) empty: repeat the last one
	andi  ZL,      0x7F                ; 1   (19)
	ldi   ZH,      hi8(MixerSamples)   ; 1   (20)
	ld    r0,      Z                   ; 2   (22)
	inc   ZL                           ; 1   (23)
2:	andi  ZL,      0x7F                ; 1   (24)
	sts   MixerReadIndex, ZL           ; 2   (26)
	sts   _SFR_MEM_ADDR(OCR2A), r0     ; 2   (28) out
	DELAY 31                           ;     (59)
	sbrc  r18,     0                   ; --- SYNC, 68-cycle pulse (equalising) ---
	sbi   _SFR_IO_ADDR(SYNC_PORT), SYNC_PIN   ; completes at 62 (bit 0 set; 61 if not)
	DELAY 65                           ;     (65 to the next sync)
	sbrc  r18,     1                   ; --- SYNC, 136-cycle pulse (HSYNC) ---
	sbi   _SFR_IO_ADDR(SYNC_PORT), SYNC_PIN   ; completes at 129 (bit 1 set)
	DELAY 52                           ;     (181) (before the pops: DELAY uses r19)
	pop   r19                          ; 2
	pop   r18                          ; 2   (185)
	ret                                ; 4   (189; 188 with neither bit)

/* what the kernel's core still refers to without its sound engine (the same sizes) */
.section .bss.snd_nokernsnd
.global sound_enabled
.global mixer
.global tr4_params
.global tr4_barrel_lo
.global tr4_barrel_hi
sound_enabled: .space 1
mixer:         .space 19
tr4_params:    .space 1
tr4_barrel_lo: .space 1
tr4_barrel_hi: .space 1

.section .text.snd_nokernsnd
.global process_music
process_music:
	ret
