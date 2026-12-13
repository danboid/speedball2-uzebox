#!/usr/bin/env python3
"""Speedball 2 sound effects for the Uzebox port.

Reads sounds/sounds.txt (which sample plays for each game event), takes the samples from the Amiga
game's own sample table (the remake's Resources/Amiga.dmp, a memory dump of the Amiga game during a
match) or from WAV files, resamples them to the mixer's rate (half the line rate, 7867 Hz: each
queued sample plays for two scanlines) and encodes them with the bundled mixer's 2-bit ADPCM encoder.

  python3 tools/sb2_sound.py --amiga Amiga.dmp --list           # the Amiga sample table
  python3 tools/sb2_sound.py --amiga Amiga.dmp --wav DIR        # every table sample as a WAV file

As a module: build(manifest, amiga_dump) -> (blob, clips) for tools/sb2_build.py, which places the
blob in SPI RAM and writes gen/sb2_snd.h.
"""
import argparse, struct, sys, wave
from math import gcd
from pathlib import Path
import numpy as np

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'third_party' / 'kfa_mixer' / 'tools'))

AMIGA_RATE = 8287                       # the Amiga's period 428 (PAL)
PAL_CLOCK = 3546895
# The Amiga game's sound driver (Amiga.dmp): the game plays a sound by number (SOUND_TAB: 6 bytes each,
# bytes 2-5 an effect per channel); an effect is a script for the driver (EFFECTS: offsets from DRV),
# which picks a sample (an instrument: the sample table), a volume, a pitch (PERIODS: quarter
# semitones) and note lengths.
SOUND_TAB, SOUND_N, DRV, PERIODS = 0x13958, 56, 0x1BC3E, 0x14A9A
RATE = 28636360 / 1820 / 2              # the mixer: one sample every two scanlines (7867 Hz)
TABLE, TABLE_N, SAMPLE_BASE = 0x35F7C, 43, 0x1BC3E

# the game's events, in the order of the SND_* numbers the C code uses
EVENTS = ['horn', 'getready', 'icecream', 'crowd', 'throw', 'hit', 'hit2', 'hit3', 'hit4', 'hurt', 'bounce',
          'electro', 'star', 'token', 'coin', 'equip', 'launch', 'mult', 'jump', 'land', 'slide']


def amiga_table(dump):
    """the Amiga game's sample table: [(start, bytes)] for its 43 entries"""
    out = []
    for i in range(TABLE_N):
        w = struct.unpack('>HHHIHH', dump[TABLE + i * 14:TABLE + i * 14 + 14])
        out.append((SAMPLE_BASE + w[3], w[2] * 2))
    return out


def amiga_sample(dump, n):
    start, size = amiga_table(dump)[n]
    if size < 64:
        raise SystemExit('Amiga table entry %d is not a sample (%d bytes)' % (n, size))
    return np.frombuffer(dump[start:start + size], np.int8).astype(float) / 128.0, AMIGA_RATE


def _effect_notes(dump, e, depth=0):
    """an effect's notes: [(start tick, sample entry, rate, volume 0-63)] (50 ticks a second)"""
    etab = DRV + struct.unpack('>I', dump[DRV:DRV + 4])[0]
    itab = DRV + struct.unpack('>I', dump[DRV + 4:DRV + 8])[0]
    a = DRV + struct.unpack('>I', dump[etab + 4 * e:etab + 4 * e + 4])[0]
    ins, vol, fine, tempo, length, t, notes = None, 63, 0, 1, 1, 0, []
    for _ in range(400):
        c = dump[a]; a += 1
        if c < 0x80 or c == 0x90:                   # a note, or a rest of one note length
            if c < 0x80 and ins is not None:
                typ = dump[itab + 14 * ins + 13]
                i = {0: 0, 1: 48}.get(typ, 96) + c * 4 + fine
                p = struct.unpack('>H', dump[PERIODS + 2 * i:PERIODS + 2 * i + 2])[0] if 0 <= i < 400 else 428
                notes.append((t, ins, PAL_CLOCK / max(p, 100), vol))
            t += length
            continue
        if c in (0xAC, 0x88):                         # the end; a loop (played once here)
            break
        arg = dump[a]; a += 1
        if c == 0xD0: ins = arg
        elif c == 0x80: vol = arg
        elif c == 0xBC: fine = arg - 256 if arg > 127 else arg
        elif c == 0x94: tempo = max(1, 0x2EE // max(arg, 1))
        elif c == 0x8C: length = max(1, arg * tempo)
        elif c == 0x98: a += arg
        elif c == 0xD4:
            if depth < 2:
                notes += [(t + n[0],) + n[1:] for n in _effect_notes(dump, arg, depth + 1)]
            break
    return notes


def amiga_sound(dump, sid, rate=None):
    """the Amiga game's sound number sid, rendered as its driver plays it (all its channels mixed),
    as floats at rate"""
    rate = rate or RATE
    rec = dump[SOUND_TAB + 6 * sid:SOUND_TAB + 6 * sid + 6]
    table = amiga_table(dump)
    voices = []
    for ch in range(4):
        if not rec[2 + ch]:
            continue
        notes = _effect_notes(dump, rec[2 + ch])
        for k, (t, ins, r, vol) in enumerate(notes):
            start, size = table[ins]
            if size < 64 or vol == 0:
                continue
            x = np.frombuffer(dump[start:start + size], np.int8).astype(float) / 128.0
            n_out = int(len(x) * rate / r)
            if k + 1 < len(notes):                      # cut by the channel's next note
                n_out = min(n_out, int((notes[k + 1][0] - t) * rate / 50.0) or n_out)
            y = np.interp(np.arange(n_out) * (r / rate), np.arange(len(x)), x) * (vol / 63.0)
            voices.append((int(t * rate / 50.0), y))
    if not voices:
        return np.zeros(1)
    out = np.zeros(max(s + len(y) for s, y in voices))
    for s0, y in voices:
        out[s0:s0 + len(y)] += y
    return out


def wav_sample(path):
    with wave.open(str(path), 'rb') as w:
        ch, sw, rate, n = w.getnchannels(), w.getsampwidth(), w.getframerate(), w.getnframes()
        raw = w.readframes(n)
    if sw == 1:
        x = (np.frombuffer(raw, np.uint8).astype(float) - 128) / 128
    elif sw == 2:
        x = np.frombuffer(raw, '<i2').astype(float) / 32768
    elif sw == 4:
        x = np.frombuffer(raw, '<i4').astype(float) / 2147483648
    else:
        raise SystemExit('%s: %d-byte samples are not supported' % (path, sw))
    return x.reshape(-1, ch).mean(1), rate


def resample(x, rate):
    from scipy.signal import resample_poly
    up, down = int(round(RATE * 10)), int(round(rate * 10))
    g = gcd(up, down)
    return resample_poly(x, up // g, down // g)


def to_u8(x):
    """to unsigned 8-bit, normalised to the full range (the mixer's gain sets the level)"""
    peak = np.max(np.abs(x)) or 1.0
    return np.clip(np.round(128 + x * (124.0 / peak)), 0, 255).astype(np.uint8)


def parse(manifest):
    entries = {}
    for ln, line in enumerate(Path(manifest).read_text().splitlines(), 1):
        line = line.split('#', 1)[0].split()
        if not line:
            continue
        if len(line) == 2 and line[1] == '-':
            entries[line[0]] = None
            continue
        if len(line) != 5:
            raise SystemExit('%s:%d: expected: event source gain voice priority' % (manifest, ln))
        name, src, gain, voice, prio = line
        if name not in EVENTS:
            raise SystemExit('%s:%d: unknown event %s (events: %s)' % (manifest, ln, name, ' '.join(EVENTS)))
        gain, voice, prio = int(gain), int(voice), int(prio)
        if not (1 <= gain <= 128 and voice in (0, 1) and 0 <= prio <= 63):
            raise SystemExit('%s:%d: gain 1-128, voice 0 or 1, priority 0-63' % (manifest, ln))
        entries[name] = (src, gain, voice, prio)
    return entries


def build(manifest, amiga):
    """-> (blob, clips): clips[k] = (offset in blob, bytes, samples, gain, voice, priority) or None,
    in EVENTS order"""
    from mixer_codecs import encode
    entries = parse(manifest)
    dump = Path(amiga).read_bytes() if amiga else None
    blob, clips, done = bytearray(), [], {}
    for name in EVENTS:
        e = entries.get(name)
        if e is None:
            clips.append(None)
            print('  sound %-8s -' % name)
            continue
        src, gain, voice, prio = e
        parts = []
        if src.startswith('amiga:'):
            if dump is None:
                print('  sound %-8s %-12s silent: no Amiga dump (copy the remake\'s Resources/Amiga.dmp into the project folder)' % (name, src))
                clips.append(None)
                continue
            for n in src[6:].split('+'):
                x, r = amiga_sample(dump, int(n))
                parts.append(resample(x, r))
        elif src.startswith('sound:'):                 # a sound number of the Amiga game, as it plays it
            if dump is None:
                print('  sound %-8s %-12s silent: no Amiga dump (copy the remake\'s Resources/Amiga.dmp into the project folder)' % (name, src))
                clips.append(None)
                continue
            for part in src[6:].split('+'):            # N or N@S: cut to S seconds, with a short fade
                num, _, secs = part.partition('@')
                y = amiga_sound(dump, int(num))
                if secs:
                    y = y[:int(float(secs) * RATE)].copy()
                    f = min(len(y), int(0.04 * RATE)); y[len(y) - f:] *= np.linspace(1, 0, f)
                parts.append(y)
        else:
            x, r = wav_sample(Path(manifest).parent / src)
            parts.append(resample(x, r))
        s = to_u8(np.concatenate(parts))
        enc = encode(bytes(s), 'adpcm2')
        if enc in done:                                # (the same sound as an earlier event: shared)
            clips.append((done[enc], len(enc), len(s), gain, voice, prio))
            print('  sound %-8s %-12s (shared)' % (name, src))
            continue
        done[enc] = len(blob)
        clips.append((len(blob), len(enc), len(s), gain, voice, prio))
        print('  sound %-8s %-12s %5d samples (%.2f s), %4d bytes' % (name, src, len(s), len(s) / RATE, len(enc)))
        blob += enc
    return bytes(blob), clips


def header(clips):
    """clips[k]: (bank, address, bytes, samples, gain, voice, priority) or None"""
    h = ['/* Generated by tools/sb2_build.py (tools/sb2_sound.py) from sounds/sounds.txt. */',
         '#ifndef SB2_SND_H', '#define SB2_SND_H']
    for k, name in enumerate(EVENTS):
        h.append('#define SND_%s %d' % (name.upper(), k))
    h.append('#define SND_N %d' % len(EVENTS))
    h += ['#ifndef __ASSEMBLER__',
          '/* per event: SPI RAM address, bytes, samples (0: none), gain, voice | priority (0-63) << 1 | bank << 7 */',
          'typedef struct { unsigned int addr, bytes, samples; unsigned char gain, vp; } snd_clip_t;',
          'extern const snd_clip_t sb2_snd[SND_N];', '#endif', '#endif']
    c = ['/* Generated by tools/sb2_build.py from sounds/sounds.txt. */', '#include <avr/pgmspace.h>',
         '#include "sb2_snd.h"', 'const snd_clip_t sb2_snd[SND_N] PROGMEM = {']
    for k, cl in enumerate(clips):
        if cl is None:
            c.append('\t{0, 0, 0, 0, 0},')
        else:
            bank, addr, nb, ns, gain, voice, prio = cl
            if ns > 0xFFFF:
                raise SystemExit('sound %s: more than 65535 samples (%.1f s)' % (EVENTS[k], ns / RATE))
            c.append('\t{0x%04X, %d, %d, %d, %d},   /* %s */' % (addr, nb, ns, gain, voice | (min(prio, 63) << 1) | (bank << 7), EVENTS[k]))
    c.append('};')
    return '\n'.join(h) + '\n', '\n'.join(c) + '\n'


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--amiga', required=True, help='Amiga.dmp from the remake\'s Resources folder')
    ap.add_argument('--list', action='store_true', help='print the Amiga sample table')
    ap.add_argument('--wav', help='write every table sample to this directory as sfxNN.wav')
    ap.add_argument('--sounds', help='write each of the game\'s sound numbers, as it plays them, to this directory as soundNN.wav')
    a = ap.parse_args()
    dump = Path(a.amiga).read_bytes()
    if a.sounds:
        Path(a.sounds).mkdir(parents=True, exist_ok=True)
        for sid in range(SOUND_N):
            y = amiga_sound(dump, sid, 22050)
            if len(y) < 200 or not np.any(y):
                continue
            y = np.clip(y / max(1.0, np.max(np.abs(y))), -1, 1)
            with wave.open(str(Path(a.sounds) / ('sound%02d.wav' % sid)), 'wb') as w:
                w.setnchannels(1); w.setsampwidth(2); w.setframerate(22050)
                w.writeframes((y * 32000).astype('<i2').tobytes())
    seen = {}
    for i, (start, size) in enumerate(amiga_table(dump)):
        note = ''
        if size < 64:
            note = '(not a sample)'
        elif (start, size) in seen:
            note = '(same as %d)' % seen[(start, size)]
        else:
            seen[(start, size)] = i
            if a.wav:
                Path(a.wav).mkdir(parents=True, exist_ok=True)
                with wave.open(str(Path(a.wav) / ('sfx%02d.wav' % i)), 'wb') as w:
                    w.setnchannels(1); w.setsampwidth(1); w.setframerate(AMIGA_RATE)
                    w.writeframes(bytes((b + 128) & 255 for b in dump[start:start + size]))
        if a.list:
            print('%2d  0x%05X  %5d bytes  %.2f s  %s' % (i, start, size, size / AMIGA_RATE, note))


if __name__ == '__main__':
    main()
