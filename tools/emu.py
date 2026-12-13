#!/usr/bin/env python3
"""cuzebox-ex helpers for tools/play_test.py (after KungFUze's tools/run_test.py): the emulator's TCP API,
symbol addresses from the ELF (avr-nm), the statistics record (kfm_stats, filled in STATS=1 builds), and
the 192 Mode 748 pixels sampled from the cycle-exact screenshot."""
import argparse, json, os, socket, struct, subprocess, time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CEX = os.environ.get('CUZEBOX', str(Path.home() / 'src' / 'cuzebox-ex' / 'cuzebox'))
STATS = ['updates', 'fields', 'cpu', 'cpu_max', 'cpu_sum', 'late', 'late_count', 'blits', 'blits_max', 'rtbase',
         'rtmax', 'vblank_lines', 'err', 'rt_used', 'rt_max', 'rt_full', 'logic_ticks', 'logic_lines', 'logic_max',
         'logic_sum', 'onscreen', 'onscreen_max']
FMT = '<HHBBIBHBBBBBBBBHHBBIBB'


class Api:
    def __init__(self, port):
        self.s = socket.create_connection(('127.0.0.1', port), timeout=120)
        self.f = self.s.makefile('rb')
        self.f.readline()

    def cmd(self, text):
        self.s.sendall(text.encode() + b'\n')
        return json.loads(self.f.readline())


def symbols(elf):
    out = {}
    for line in subprocess.run(['avr-nm', '-S', elf], capture_output=True, text=True).stdout.splitlines():
        p = line.split()
        if len(p) >= 3:
            out[p[-1]] = int(p[0], 16)
    return out


def to192(src, dst, phase=49, cpp=7):
    from PIL import Image
    import numpy as np
    a = np.array(Image.open(src).convert('RGB'))
    sub = a[:, phase:phase + cpp * 192:cpp]
    Image.fromarray(sub).resize((sub.shape[1] * 3, sub.shape[0] * 2), Image.NEAREST).save(dst)


def to192(src, dst, phase=49, cpp=7):
    from PIL import Image
    import numpy as np
    a = np.array(Image.open(src).convert('RGB'))
    sub = a[:, phase:phase + cpp * 192:cpp]
    Image.fromarray(sub).resize((sub.shape[1] * 3, sub.shape[0] * 2), Image.NEAREST).save(dst)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--frames', type=int, default=1200)
    ap.add_argument('--scene', type=int, default=0)
    ap.add_argument('--players', type=int, default=18)
    ap.add_argument('--deadline', action='store_true')
    ap.add_argument('--logic-x', type=int, default=1)
    ap.add_argument('--nodraw', action='store_true')
    ap.add_argument('--shots', default='')
    ap.add_argument('--tag', default='')
    ap.add_argument('--port', type=int, default=24741)
    a = ap.parse_args()
    uze = ROOT / '_bin_' / 'sb2748.uze'
    sym = symbols(str(ROOT / '_bin_' / 'sb2748.elf'))
    sram = lambda name: sym[name] - 0x800000
    p = subprocess.Popen([CEX, '--headless', '--paused', '--unthrottled', '--api-port', str(a.port), str(uze)],
                         cwd=str(uze.parent), stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    try:
        for _ in range(100):
            try:
                api = Api(a.port)
                break
            except OSError:
                time.sleep(0.1)
        api.cmd('SCREENSHOT_SETTINGS SET Y_SCALE 1')
        rd = lambda addr, n: bytes(api.cmd('READ_MEM SRAM %d %d' % (addr, n))['values'])
        wr = lambda addr, v: api.cmd('WRITE_MEM SRAM %d %d' % (addr, v))

        def run(n):
            api.cmd('RUN_FRAMES %d' % n)
            while True:
                st = api.cmd('GET_STATE')
                if int(st.get('run_frames_remaining', 0)) == 0 and int(st.get('paused', 0)):
                    return
                time.sleep(0.01)

        def stats():
            return dict(zip(STATS, struct.unpack(FMT, rd(sram('kfm_stats'), struct.calcsize(FMT)))))

        boot, prev = 0, stats()
        while True:
            run(30)
            boot += 30
            cur = stats()
            if cur['vblank_lines'] == 262 - 168 and 0 < cur['err'] < 8 and cur['fields'] == prev['fields']:
                raise SystemExit('start-up error %d' % cur['err'])
            if cur['vblank_lines'] >= 38 and 28 <= ((cur['fields'] - prev['fields']) & 0xFFFF) <= 31:
                break
            prev = cur
            if boot > 6000:
                raise SystemExit('the program never started %r' % cur)
        wr(sram('bench_scene'), a.scene)
        wr(sram('bench_players'), a.players)
        wr(sram('bench_logic_x'), a.logic_x)
        if a.deadline:
            wr(sram('bench_deadline'), 16)
        if a.nodraw:
            wr(sram('bench_draw'), 0)
        run(120)                                   # settle: the camera reaches the play, the scene forms
        shots = sorted(int(x) for x in a.shots.split(',') if x)
        (ROOT / 'build' / 'shots').mkdir(parents=True, exist_ok=True)
        s0 = stats()
        r16 = lambda n: struct.unpack('<H', rd(sram(n), 2))[0]
        d0, w0, m0 = r16('kfm_dropped'), r16('kfb_wait_lines'), r16('kfb_rt_drop')
        done = 0
        rt_trace = []
        for f in sorted(set(shots + list(range(10, a.frames + 1, 10)))):
            run(f - done)
            done = f
            k = stats()
            rt_trace.append((k['rt_used'], k['onscreen'], k['cpu']))
            if f in shots:
                cap = api.cmd('SCREENSHOT_CAPTURE PNG')
                data, off = b'', 0
                while off < cap['size']:
                    q = api.cmd('SCREENSHOT_READ %d 4096' % off)
                    data += bytes(q['values'])
                    off += len(q['values'])
                raw = ROOT / 'build' / 'shots' / ('raw%s_%05d.png' % (a.tag, f))
                raw.write_bytes(data)
                to192(raw, ROOT / 'build' / 'shots' / ('shot%s_%05d.png' % (a.tag, f)))
        s1 = stats()
        nu = (s1['updates'] - s0['updates']) & 0xFFFF
        nf = (s1['fields'] - s0['fields']) & 0xFFFF
        nl = (s1['logic_ticks'] - s0['logic_ticks']) & 0xFFFF
        waited = (r16('kfb_wait_lines') - w0) & 0xFFFF
        res = dict(scene=a.scene, players=a.players, deadline=a.deadline, logic_x=a.logic_x, frames=nf,
                   fps=round(59.94 * nu / max(nf, 1), 1), blank_lines=s1['vblank_lines'],
                   cpu_avg=round((s1['cpu_sum'] - s0['cpu_sum']) / max(nu, 1), 1),
                   cpu_avg_excl_wait=round(((s1['cpu_sum'] - s0['cpu_sum']) - waited) / max(nu, 1), 1),
                   cpu_max=s1['cpu_max'], late_frames=(s1['late_count'] - s0['late_count']) & 0xFFFF,
                   logic_avg=round((s1['logic_sum'] - s0['logic_sum']) / max(nl, 1), 1), logic_max=s1['logic_max'],
                   rt_avail=s1['rtmax'], rt_used_max=max(t[0] for t in rt_trace),
                   rt_used_avg=round(sum(t[0] for t in rt_trace) / len(rt_trace), 1),
                   frames_rt_full=(s1['rt_full'] - s0['rt_full']) & 0xFFFF,
                   cells_missed=(r16('kfb_rt_drop') - m0) & 0xFFFF,
                   poses_skipped=(r16('kfm_dropped') - d0) & 0xFFFF,
                   onscreen_avg=round(sum(t[1] for t in rt_trace) / len(rt_trace), 1),
                   onscreen_max=max(t[1] for t in rt_trace), bad=r16('kfb_bad'))
        print(json.dumps(res))
    finally:
        try:
            api.cmd('QUIT')
        except Exception:
            pass
        try:
            p.wait(5)
        except Exception:
            p.kill()


