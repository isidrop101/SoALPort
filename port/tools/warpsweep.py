#!/usr/bin/env python3
"""warpsweep: does the port survive loading every area of the game? 

For each area of .reports/warp_areas.tsv (written by warp_areas.py) the tool boots the port headless (private Xvfb +
lavapipe + dummy audio, private XDG dir, private copy of your memory card), loads the newest save with a pad script,
warps with the game's own fldWarpTo (SOA_WARP / SOA_WARP_LIST, port/sdk/warp.c), runs --frames-after more retraces,
takes ONE screenshot and classifies:

  OK      the screenshot shows something (not black) and the process was still alive
  BLACK   alive, but the shot is (almost) all black: the area never drew, or the camera is blind
  CRASH   a fatal signal (SIGSEGV / SIGABRT / ...) or an exit before the shot; the top 5 backtrace frames are
          symbolised by gdb (the build is RelWithDebInfo); "site" = the first frame in the project's own sources
  HANG    the warp fired but the retrace counter stopped (infinite loop) or no shot within --shot-timeout seconds
  NOWARP  the warp never fired (the save did not reach a running field in --boot-timeout seconds): a tool/boot
          problem, not an area problem -- the chunk is retried once
  SKIP    the area's me*.sct / a*.mld is not on the disc

Two passes (default):  (1) CHAIN: areas are warped one after another in ONE boot (SOA_WARP_LIST, ~12 per boot),
much cheaper than a boot each; a crash/hang ends that boot, is charged to the area being warped, and the
remaining areas continue in a fresh boot (the first area of every boot is warped straight from the save, so its
result counts as isolated).  (2) every non-OK area is re-run ISOLATED (one boot, one warp, from the
save) and that result replaces the chained one -- so a CRASH/HANG/BLACK in the table is always an isolated
result; only an OK may be a chained one (column mode = chain|isolated).  --isolated runs every area isolated.

Input:  --card DIR or $SOA_CARD_SRC, a folder with your .gci saves (only read); the disc is $SOA_DISC or $SOA_DISC_US.
Output: <shots>/<area>.png, <shots>/results.jsonl (one record per finished area; --resume skips those), and with
--table the generated .reports/warpsweep.tsv (area, name, zone, playthrough order, result, site, bt5, mode).
Run:   port/tools/warpsweep.py --build build-us --jobs 3 --all --table .reports/warpsweep.tsv
       port/tools/warpsweep.py --areas me004a,me005a --isolated        (a few, one boot each)
Processes: every child (Xvfb, gdb, soa) is started in its own process group and ended by that group on every exit path
(including Ctrl-C); the tool never touches other soa runs.

Limits:
  - ONE warp from ONE save.  The story flags are that save's, not those of a real visit, so events, NPCs and gates of the
    area can differ (a cutscene stage may sit on a black frame; a boss area may hold a battle trigger the warp skips).
    OK means "the area loaded, ran --frames-after retraces and drew pixels", not that the area WORKS.
  - BLACK only says that >= 99.5% of the pixels are dark: some stages are dark by design.
  - two CRASH rows with the same site need not be the same bug (the site can be a generic helper: read the whole bt5).
  - nothing about audio, saving, battles reached from the area, or the real disc timing (SOA_FAST=1, software Vulkan).
"""
import argparse
import concurrent.futures as cf
import csv
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time

import soapaths  # noqa: E402
REPO = str(soapaths.DECOMP)
PORT_STORAGE = str(soapaths.WORK)
DISC = os.environ.get('SOA_DISC_US')
DEFAULT_PAD = '1300:START,1360:START,1420:START,1480:START,1850:A,2400:A,3560:A,3700:A'
SCRATCH = os.environ.get('SOA_SWEEP_TMP', tempfile.gettempdir())
CROP = '660x520+0+0'

_children = set()
_children_lock = threading.Lock()


def reap_all():
    with _children_lock:
        pids = list(_children)
    for pid in pids:
        try:
            os.killpg(pid, signal.SIGKILL)
        except (ProcessLookupError, PermissionError):
            pass


def popen(*a, **kw):
    p = subprocess.Popen(*a, start_new_session=True, **kw)
    with _children_lock:
        _children.add(p.pid)
    return p


def kill_group(p):
    try:
        os.killpg(p.pid, signal.SIGKILL)
    except (ProcessLookupError, PermissionError):
        pass
    try:
        p.wait(timeout=10)
    except Exception:
        pass
    with _children_lock:
        _children.discard(p.pid)


# ---------------------------------------------------------------- areas / zones
def load_areas():
    rows = []
    with open(soapaths.report('warp_areas.tsv'), encoding='utf-8') as f:
        for r in csv.DictReader(f, delimiter='\t'):
            rows.append(r)
    zones = {}
    zp = os.path.join(soapaths.TOOLS or '', 'docs/data/zones.json')
    if os.path.exists(zp):
        z = json.load(open(zp, encoding='utf-8'))
        for r in z.get('raw', []):
            zones.setdefault(r['id'], (r.get('zone', ''), None))
        for zn in z.get('zones', []):
            for a in zn.get('areas', []):
                zones[a] = (zn['zone'], zn.get('first'))
    out = []
    for r in rows:
        a = r['area']
        key = 'a' + a[2:]
        zn, order = zones.get(key, ('', None))
        out.append({'area': a, 'name': r['name_en'], 'zone': zn, 'order': order})
    return out


# ---------------------------------------------------------------- one boot
BT_RE = re.compile(r'^#(\d+)\s+(?:0x[0-9a-f]+ in )?(\S+) \(.*?\)(?: at (\S+?):(\d+))?(?: from (\S+))?', re.S)


def parse_bt(lines):
    """-> list of (func, 'file:line' | lib | '')"""
    frames = []
    cur = ''
    for ln in lines:
        if re.match(r'^#\d+\s', ln):
            if cur:
                frames.append(cur)
            cur = ln.rstrip('\n')
        elif cur and ln.startswith((' ', '\t')) and not ln.startswith('#'):
            cur += ' ' + ln.strip()
        elif cur and not ln.startswith('#'):
            frames.append(cur)
            cur = ''
    if cur:
        frames.append(cur)
    out = []
    for fr in frames:
        m = BT_RE.match(fr)
        if not m:
            continue
        func, path, line, lib = m.group(2), m.group(3), m.group(4), m.group(5)
        where = ''
        if path:
            where = '%s:%s' % (os.path.basename(path), line)
            if '/port/' in path or '/src/' in path:
                where += '*'
        elif lib:
            where = os.path.basename(lib)
        out.append((func, where))
    return out


def bt_summary(frames):
    """site = first frame in the project's own sources (marked '*'), else frame 0; bt5 = top 5"""
    if not frames:
        return '', ''
    site = None
    for fn, wh in frames:
        if wh.endswith('*'):
            site = '%s@%s' % (fn, wh[:-1])
            break
    if site is None:
        site = '%s@%s' % frames[0]
    bt5 = ' < '.join('%s@%s' % (fn, wh.rstrip('*')) if wh else fn for fn, wh in frames[:5])
    return site, bt5


class Boot:
    """one soa process under gdb in a private Xvfb; yields marker events."""

    def __init__(self, cfg, tag, areas):
        self.cfg, self.tag, self.areas = cfg, tag, areas
        self.base = tempfile.mkdtemp(prefix='warpsweep.', dir=SCRATCH)
        self.log_path = os.path.join(cfg.shots, 'logs', '%s.log' % tag)
        os.makedirs(os.path.dirname(self.log_path), exist_ok=True)
        self.xvfb = self.soa = None
        self.display = None
        self.again = os.path.join(self.base, 'again')

    def start(self):
        cfg = self.cfg
        r, w = os.pipe()
        self.xvfb = popen(['Xvfb', '-displayfd', str(w), '-wr', '-screen', '0', '1280x960x24'],
                          pass_fds=(w,), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        os.close(w)
        buf = b''
        t0 = time.time()
        os.set_blocking(r, False)
        while time.time() - t0 < 30 and b'\n' not in buf:
            try:
                buf += os.read(r, 64)
            except BlockingIOError:
                time.sleep(0.2)
        os.close(r)
        self.display = ':' + buf.split(b'\n')[0].decode().strip()
        card = os.path.join(self.base, 'Skies of Arcadia Legends', 'USA', 'Card A')
        os.makedirs(card)
        for f in os.listdir(cfg.card):
            if f.endswith('.gci'):
                shutil.copy(os.path.join(cfg.card, f), card)
        env = dict(os.environ)
        env.update({
            'XDG_DATA_HOME': self.base, 'DISPLAY': self.display, 'SDL_AUDIO_DRIVER': 'dummy',
            'VK_ICD_FILENAMES': '/usr/share/vulkan/icd.d/lvp_icd.x86_64.json',
            'SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT': '0x0000/0x0000',
            'SOA_FAST': '1', 'SOA_HOLD_SEC': str(cfg.hold_sec),
            'SOA_PAD_SCRIPT': cfg.pad_script, 'SOA_WARP_AT': str(cfg.warp_at),
            'SOA_WARP_SHOT': str(cfg.frames_after), 'SOA_WARP_AGAIN': self.again,
        })
        env.pop('SOA_WARP', None)
        env['SOA_WARP_LIST'] = ','.join(self.areas)
        exe = os.path.join(PORT_STORAGE, cfg.build, 'soa')
        cmd = ['gdb', '-q', '-batch', '-ex', 'handle SIGPIPE nostop noprint', '-ex', 'run',
               '-ex', 'bt 14']
        for x in cfg.gdbx:
            cmd += ['-ex', x]
        cmd += ['--args', exe, cfg.disc]
        self.logf = open(self.log_path, 'wb')
        self.soa = popen(cmd, env=env, stdout=self.logf, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
        self.pos = 0

    def new_lines(self):
        with open(self.log_path, 'rb') as f:
            f.seek(self.pos)
            data = f.read()
        # only whole lines
        n = data.rfind(b'\n')
        if n < 0:
            return []
        self.pos += n + 1
        return data[:n + 1].decode('utf-8', 'replace').splitlines()

    def alive(self):
        return self.soa.poll() is None

    def shot(self, path):
        try:
            subprocess.run(['import', '-window', 'root', '-crop', CROP, '+repage', path],
                           env={**os.environ, 'DISPLAY': self.display}, timeout=60,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        except Exception:
            pass

    def close(self):
        for p in (self.soa, self.xvfb):
            if p is not None:
                kill_group(p)
        try:
            self.logf.close()
        except Exception:
            pass
        shutil.rmtree(self.base, ignore_errors=True)


def analyse_shot(path):
    """-> (dark_fraction, mean) of the shot; (1.0, 0) if missing"""
    try:
        from PIL import Image
        im = Image.open(path).convert('L')
        px = []
        for y in range(0, 480):
            for x in range(0, 640):
                if x >= 365 and y < 85:     # the F3 frame-counter overlay
                    continue
                px.append(im.getpixel((x, y)))
        n = len(px)
        dark = sum(1 for v in px if v < 20) / n
        return dark, sum(px) / n
    except Exception:
        return 1.0, 0.0


def run_boot(cfg, tag, areas):
    """boot once, warp through `areas`; returns (results, left): one record per area that got an outcome, and the
    areas not reached (to be re-queued in a fresh boot).  A crash/hang is charged to the area being warped."""
    b = Boot(cfg, tag, areas)
    st = {'tries': {}, 'cur': None, 't_warp': None, 'done': [], 't_event': time.time()}
    results = []

    def handle(ln):
        m = re.match(r'soa: warp: fldWarpTo\((me\d+[a-z])\.sct\) at frame (\d+)', ln)
        if m:
            st['cur'], st['t_warp'], st['t_event'] = m.group(1), time.time(), time.time()
            st['n_warps'] = st.get('n_warps', 0) + 1
            if st['n_warps'] == 1:
                st['first'] = m.group(1)    # warped straight from the save: an isolated result
        m = re.match(r'soa: warpshot (me\d+[a-z])(?:\.sct)? (\d+)', ln)
        if m:
            a = m.group(1)
            time.sleep(0.5)
            png = os.path.join(cfg.shots, a + '.png')
            b.shot(png)
            dark, mean = analyse_shot(png)
            st['tries'][a] = st['tries'].get(a, 0) + 1
            if dark >= 0.995 and st['tries'][a] <= cfg.retries:
                st['t_warp'] = time.time()
                open(b.again, 'w').close()      # still black: warp.c repeats the shot --frames-after later
                return
            results.append({'area': a, 'result': 'BLACK' if dark >= 0.995 else 'OK', 'site': '', 'bt5': '',
                            'detail': 'dark=%.3f mean=%.1f frame=%s' % (dark, mean, m.group(2))})
            st['done'].append(a)
            st['cur'], st['t_warp'], st['t_event'] = None, None, time.time()

    try:
        b.start()
        t_start = time.time()
        while True:
            time.sleep(1.0)
            for ln in b.new_lines():
                handle(ln)
            now = time.time()
            if len(st['done']) >= len(areas) or not b.alive():
                break
            if st['cur'] is None and not st['done'] and now - t_start > cfg.boot_timeout:
                results.append({'area': areas[0], 'result': 'NOWARP', 'site': '', 'bt5': '',
                                'detail': 'no warp in %ds' % cfg.boot_timeout})
                st['done'].append(areas[0])
                break
            if st['cur'] is not None and now - st['t_warp'] > cfg.shot_timeout:
                results.append({'area': st['cur'], 'result': 'HANG', 'site': '', 'bt5': '',
                                'detail': 'no shot %ds after the warp (retraces stopped, or too slow)' % cfg.shot_timeout})
                st['done'].append(st['cur'])
                st['cur'] = None
                break
            if st['cur'] is None and st['done'] and now - st['t_event'] > cfg.next_timeout:
                # the previous area left the game outside a running field: the next warp cannot fire here
                break
        time.sleep(2)
        for ln in b.new_lines():
            handle(ln)
        full = open(b.log_path, 'rb').read().decode('utf-8', 'replace').splitlines()
        died = not b.alive()
        if died and len(st['done']) < len(areas):
            who = st['cur'] or next((x for x in areas if x not in st['done']), areas[0])
            sig = [i for i, l in enumerate(full) if 'received signal' in l or l.startswith('Program terminated')]
            if sig:
                frames = parse_bt(full[sig[0] + 1:])
                site, bt5 = bt_summary(frames)
                results.append({'area': who, 'result': 'CRASH', 'site': site, 'bt5': bt5,
                                'detail': full[sig[0]] + ('' if st['cur'] else ' (between warps)')})
            else:
                last = [l for l in full if l.startswith('soa:')][-3:]
                ex = [l for l in full if l.startswith('[Inferior 1')]
                results.append({'area': who, 'result': 'CRASH', 'site': 'exit', 'bt5': '',
                                'detail': (ex[0] if ex else 'process ended') + ' | ' + ' / '.join(last)})
            st['done'].append(who)
        for ln in full:
            m = re.match(r'soa: warp: (?:bad area|(me\d+[a-z])\.sct: .*not on the disc)', ln)
            if m and m.group(1) and m.group(1) not in st['done']:
                results.append({'area': m.group(1), 'result': 'SKIP', 'site': '', 'bt5': '', 'detail': 'not on the disc'})
                st['done'].append(m.group(1))
    finally:
        b.close()
    for r in results:
        if r['area'] == st.get('first'):
            r['first'] = True
    return results, [a for a in areas if a not in st['done']]


# ---------------------------------------------------------------- driver
class Cfg:
    pass


def main():
    ap = argparse.ArgumentParser(description='warp to every area from the newest save, screenshot and classify (see docstring)')
    ap.add_argument('--build', default='build-us', help='port build dir under %s' % PORT_STORAGE)
    ap.add_argument('--all', action='store_true', help='every area of warp_areas.tsv')
    ap.add_argument('--areas', help='comma list (me002a,...)')
    ap.add_argument('--jobs', type=int, default=3, help='concurrent soa instances')
    ap.add_argument('--chunk', type=int, default=12, help='areas per boot in the chain pass')
    ap.add_argument('--isolated', action='store_true', help='one boot per area, no chain pass')
    ap.add_argument('--no-recheck', action='store_true', help='skip the isolated re-run of non-OK chain results')
    ap.add_argument('--frames-after', type=int, default=900, help='retraces to run after the warp before the shot')
    ap.add_argument('--retries', type=int, default=3, help='extra shots (each --frames-after later) while the shot is black')
    ap.add_argument('--warp-at', type=int, default=7000, help='earliest retrace for the first warp')
    ap.add_argument('--pad-script', default=DEFAULT_PAD)
    ap.add_argument('--card', default=os.environ.get('SOA_CARD_SRC'), help='dir with the *.gci saves; only read (default: $SOA_CARD_SRC)')
    ap.add_argument('--disc', default=os.environ.get('SOA_DISC', DISC))
    ap.add_argument('--shots', default=os.path.join(PORT_STORAGE, 'shots', 'warpsweep'))
    ap.add_argument('--table', help='write the generated result table here (.reports/warpsweep.tsv)')
    ap.add_argument('--resume', action='store_true', help='skip areas already in <shots>/results.jsonl')
    ap.add_argument('--boot-timeout', type=int, default=900, help='s from start to the first warp')
    ap.add_argument('--shot-timeout', type=int, default=300, help='s from a warp to its shot')
    ap.add_argument('--next-timeout', type=int, default=240, help='s after a shot to wait for the next warp to fire')
    ap.add_argument('--hold-sec', type=int, default=3)
    ap.add_argument('--gdbx', action='append', default=[], help='extra gdb command run after the bt on a crash (repeatable), e.g. "frame 1" "print *w"; the output lands in <shots>/logs/<tag>-*.log')
    ap.add_argument('--tag', default='sweep')
    cfg = ap.parse_args()

    def _die(sig, frm):
        reap_all()
        os._exit(130)
    signal.signal(signal.SIGTERM, _die)
    signal.signal(signal.SIGINT, _die)
    os.makedirs(cfg.shots, exist_ok=True)

    areas = load_areas()
    byname = {a['area']: a for a in areas}
    if cfg.areas:
        todo = [x.strip() for x in cfg.areas.split(',') if x.strip()]
        for x in todo:
            if x not in byname:
                sys.exit('unknown area %s' % x)
    elif cfg.all:
        todo = [a['area'] for a in sorted(areas, key=lambda a: (a['order'] is None, a['order'] or 0))]
    elif not cfg.table:
        sys.exit('give --all or --areas')
    else:
        todo = []        # --table alone: rebuild the table from results.jsonl
    if todo and not os.path.isdir(cfg.card or ''):
        sys.exit('warpsweep: no folder with .gci saves: give --card DIR or set SOA_CARD_SRC')

    rpath = os.path.join(cfg.shots, 'results.jsonl')
    have = {}
    allrec = []
    if os.path.exists(rpath):
        for ln in open(rpath):
            r = json.loads(ln)
            allrec.append(r)
            have[r['area']] = r      # later lines win (isolated re-runs)
    lock = threading.Lock()

    def record(r, mode):
        r = dict(r, mode='isolated' if r.get('first') else mode)
        with lock:
            allrec.append(r)
            have[r['area']] = r
            with open(rpath, 'a') as f:
                f.write(json.dumps(r) + '\n')
        print('%-7s %-6s %s %s' % (r['area'], r['result'], r['site'], r['detail'][:80]), flush=True)

    def run_chunk(areas_, mode, tag):
        left = list(areas_)
        tries = 0
        n = 0
        while left:
            n += 1
            res, rest = run_boot(cfg, '%s-%s%d' % (cfg.tag, tag, n), left)
            for r in res:
                if r['result'] == 'NOWARP' and tries < 1:
                    tries += 1
                    rest = left            # retry the whole thing once
                    break
                record(r, mode)
            if rest == left and not res:
                # nothing happened at all
                record({'area': left[0], 'result': 'NOWARP', 'site': '', 'bt5': '', 'detail': 'boot produced nothing'}, mode)
                rest = left[1:]
            left = rest

    def sweep(names, mode):
        if mode == 'isolated':
            chunks = [[a] for a in names]
        else:
            chunks = [names[i:i + cfg.chunk] for i in range(0, len(names), cfg.chunk)]
        with cf.ThreadPoolExecutor(max_workers=cfg.jobs) as ex:
            futs = [ex.submit(run_chunk, c, mode, '%s%d' % (mode[0], i)) for i, c in enumerate(chunks)]
            for f in futs:
                f.result()

    try:
        if cfg.resume:
            todo = [a for a in todo if a not in have]
        if todo:
            if cfg.isolated:
                sweep(todo, 'isolated')
            else:
                sweep(todo, 'chain')
                if not cfg.no_recheck:
                    bad = [a for a in todo if have.get(a, {}).get('result') not in ('OK', 'SKIP')
                           and have[a]['mode'] != 'isolated']
                    if bad:
                        print('-- isolated re-run of %d non-OK areas' % len(bad), flush=True)
                        sweep(bad, 'isolated')
    except KeyboardInterrupt:
        print('interrupted', file=sys.stderr)
    finally:
        reap_all()

    if cfg.table:
        write_table(cfg.table, areas, have, allrec)


def leave_crashes(areas, allrec, have):
    """A CHAIN crash whose backtrace is the area teardown (fldLeave) is a bug of the area that was being LEFT (the
    one warped just before in the same chunk), not of the area being warped to: only claimed when that area's
    final (isolated) result is OK.
    -> {left_area: site}.  prev = the previous area of the sorted list (chunks are consecutive runs of it)."""
    order = [a['area'] for a in sorted(areas, key=lambda a: (a['order'] is None, a['order'] or 0))]
    out = {}
    for r in allrec:
        if r['mode'] == 'chain' and r['result'] == 'CRASH' and 'fldLeave' in r.get('bt5', '') \
                and have.get(r['area'], {}).get('result') == 'OK' and r['area'] in order and order.index(r['area']) > 0:
            out[order[order.index(r['area']) - 1]] = r['site'] + ' (fldLeave of the area, seen warping to ' + r['area'] + ')'
    return out


def write_table(path, areas, have, allrec=()):
    cols = ['area', 'name', 'zone', 'order', 'result', 'site', 'bt5', 'mode', 'leave_crash']
    leave = leave_crashes(areas, allrec, have)
    with open(path, 'w', encoding='utf-8') as f:
        f.write('# GENERATED by port/tools/warpsweep.py -- do not hand-edit.  One warp per area from one save '
                '(mode chain = several warps in one boot, only OK rows; CRASH/HANG/BLACK rows are isolated re-runs). '
                'leave_crash = a chained crash in the area teardown (fldLeave) that happened when warping AWAY from this area.\n')
        f.write('\t'.join(cols) + '\n')
        for a in areas:
            r = have.get(a['area'])
            if r is None:
                continue
            row = [a['area'], a['name'], a['zone'], '' if a['order'] is None else a['order'], r['result'],
                   r['site'], r['bt5'], r['mode'], leave.get(a['area'], '')]
            f.write('\t'.join(str(x).replace('\t', ' ') for x in row) + '\n')


if __name__ == '__main__':
    main()
