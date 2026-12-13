#!/usr/bin/env python3
"""Drive the game headless in cuzebox-ex: scripted input or a demo match, screenshots, state, timing.

    python3 tools/play_test.py --demo 20 --frames 3000 --shots 600,1200   # CPU vs CPU, 20 s halves
    python3 tools/play_test.py --script "start*2;*60;up*300:b/30" --shots 200

    python3 tools/play_test.py --demo 10 --frames 1800 --audio build/demo.wav   # record the sound

Script: ';'-separated steps "buttons*frames"; buttons '+'-joined from left right up down a b x y start
select (prefix 2 for the second joypad: 2up+2b); ":b/N" adds a tap of B every N frames. Screenshots go to build/shots/play_NNNNN.png.
"""
import argparse, json, struct, subprocess, sys, time
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
from emu import Api, symbols, to192, CEX, STATS, FMT
BTN = dict(b=1 << 0, y=1 << 1, select=1 << 2, start=1 << 3, up=1 << 4, down=1 << 5, left=1 << 6, right=1 << 7,
           a=1 << 8, x=1 << 9)
MT = '<BBBBbBBBHHBBBBBhhBB'
MT_NAMES = ['flags', 'leg', 'legdur', 'legtime', 'secsub', 'text', 'team1', 'team2', 'score1', 'score2', 'holder',
            'in1', 'in2', 'thrower', 'injured', 'scrollx', 'scrolly', 'over', 'changed']


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--script', default='')
    ap.add_argument('--demo', type=int, default=0, help='start a CPU vs CPU match with halves of N seconds')
    ap.add_argument('--frames', type=int, default=0, help='frames to run after the script')
    ap.add_argument('--shots', default='')
    ap.add_argument('--trace', type=int, default=0, help='print the match state every N frames')
    ap.add_argument('--audio', default='', help='record the sound output during --frames to this WAV file')
    ap.add_argument('--port', type=int, default=24990)
    a = ap.parse_args()
    sym = symbols(str(ROOT / '_bin_' / 'sb2748.elf'))
    S = lambda n: sym[n] - 0x800000
    p = subprocess.Popen([CEX, '--headless', '--paused', '--unthrottled', '--api-port', str(a.port), 'sb2748.uze'],
                         cwd=str(ROOT / '_bin_'), stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
    try:
        for _ in range(100):
            try:
                api = Api(a.port)
                break
            except OSError:
                time.sleep(0.1)
        api.cmd('SCREENSHOT_SETTINGS SET Y_SCALE 1')

        def run(n):
            api.cmd('RUN_FRAMES %d' % n)
            while int(api.cmd('GET_STATE')['run_frames_remaining']):
                time.sleep(0.005)
        rd = lambda n, k: bytes(api.cmd('READ_MEM SRAM %d %d' % (S(n), k))['values'])
        full = 'kfm_stats' in sym                     # (release builds: no statistics, only the start-up error)
        stats = lambda: dict(zip(STATS, struct.unpack(FMT, rd('kfm_stats', struct.calcsize(FMT))))) if full else \
            dict(err=rd('sb2_err', 1)[0])
        state = lambda: dict(zip(MT_NAMES, struct.unpack(MT, rd('mt', struct.calcsize(MT)))))
        boot = 0
        while True:                                  # bootloader and loading
            run(30)
            boot += 30
            s = stats()
            if (full and s['vblank_lines'] >= 80 and s['updates'] > 30) or (not full and boot >= 600):
                break
            if boot > 6000:
                raise SystemExit('never started: %r' % s)
        if s['err']:
            raise SystemExit('start-up error %d' % s['err'])
        if a.demo:
            api.cmd('WRITE_MEM SRAM %d %d' % (S('game_demo_frames'), a.demo))
        shots = {int(x) for x in a.shots.split(',') if x}
        f = 0
        s0 = stats()
        traces = []

        def frame(mask, mask2=0):
            nonlocal f
            api.cmd('SET_INPUT 0 %d 1' % mask)
            if mask2:
                api.cmd('SET_INPUT 1 %d 1' % mask2)
            run(1)
            f += 1
            if f in shots:
                cap = api.cmd('SCREENSHOT_CAPTURE PNG')
                data, off = b'', 0
                while off < cap['size']:
                    q = api.cmd('SCREENSHOT_READ %d 4096' % off)
                    data += bytes(q['values'])
                    off += len(q['values'])
                raw = ROOT / 'build' / 'shots' / ('play_raw_%05d.png' % f)
                raw.parent.mkdir(parents=True, exist_ok=True)
                raw.write_bytes(data)
                to192(raw, ROOT / 'build' / 'shots' / ('play_%05d.png' % f))
            if a.trace and f % a.trace == 0:
                st = state()
                xy = lambda p: struct.unpack('<hh', bytes(api.cmd('READ_MEM SRAM %d 4' % (S('pl') + 24 * p + 2))['values'])) \
                    if p < 18 else (0, 0)
                traces.append((f, rd('game_state', 1)[0], st['leg'], st['legtime'], st['score1'], st['score2'], st['injured'],
                               st['holder'], st['flags'], st['scrollx'], st['scrolly']) + xy(st['in1']) + xy(st['in2']))
        for step in [x for x in a.script.split(';') if x]:
            tap = None
            if ':' in step:
                step, t = step.split(':')
                tb, tn = t.split('/')
                tap = (BTN[tb], int(tn))
            btns, _, n = step.partition('*')
            n = int(n or 4)
            mask = mask2 = 0
            for b in btns.split('+'):
                if b.startswith('2'):
                    mask2 |= BTN[b[1:]]
                elif b:
                    mask |= BTN[b]
            for k in range(n):
                frame(mask | (tap[0] if tap and k % tap[1] < 2 else 0), mask2)
        api.cmd('CLEAR_INPUT 0')
        if a.frames:
            if a.audio:                              # the scope keeps the last 4096 line samples: 15 frames at a time
                pcm = bytearray()
                for _ in range(a.frames // 15):
                    run(15)
                    f += 15
                    pcm += bytes(api.cmd('AUDIO_SCOPE SOURCE 4096')['samples'][-15 * 262:])
                import wave
                with wave.open(a.audio, 'wb') as w:
                    w.setnchannels(1); w.setsampwidth(1); w.setframerate(15734); w.writeframes(bytes(pcm))
            elif not shots and not a.trace:
                run(a.frames)
                f += a.frames
            else:
                for _ in range(a.frames):
                    frame(0)
        s1 = stats()
        if not full:
            print(json.dumps(dict(frames=f, game_state=rd('game_state', 1)[0], err=s1['err'], match=state(),
                                  poses_skipped=struct.unpack('<H', rd('kfm_dropped', 2))[0])))
            for t in traces:
                print('f%5d state %d leg %d time %2d score %3d-%3d inj %3d holder %3d flags %02X scroll %d,%d  in1 %d,%d in2 %d,%d' % t)
            return
        nu = (s1['updates'] - s0['updates']) & 0xFFFF
        nl = (s1['logic_ticks'] - s0['logic_ticks']) & 0xFFFF
        out = dict(frames=f, game_state=rd('game_state', 1)[0], match=state(),
                   cpu_avg=round((s1['cpu_sum'] - s0['cpu_sum']) / max(nu, 1), 1), cpu_max=s1['cpu_max'],
                   late=(s1['late_count'] - s0['late_count']) & 0xFFFF,
                   logic_avg=round((s1['logic_sum'] - s0['logic_sum']) / max(nl, 1), 1), logic_max=s1['logic_max'],
                   logic_ticks=nl, rt_avail=s1['rtmax'], rt_max=s1['rt_max'],
                   frames_rt_full=(s1['rt_full'] - s0['rt_full']) & 0xFFFF,
                   cells_missed=struct.unpack('<H', rd('kfb_rt_drop', 2))[0],
                   poses_skipped=struct.unpack('<H', rd('kfm_dropped', 2))[0],
                   bad=struct.unpack('<H', rd('kfb_bad', 2))[0], onscreen_max=s1['onscreen_max'])
        print(json.dumps(out))
        for t in traces:
            print('f%5d state %d leg %d time %2d score %3d-%3d inj %3d holder %3d flags %02X scroll %d,%d  in1 %d,%d in2 %d,%d' % t)
    finally:
        try:
            api.cmd('QUIT')
        except Exception:
            pass
        try:
            p.wait(5)
        except Exception:
            p.kill()


if __name__ == '__main__':
    main()
