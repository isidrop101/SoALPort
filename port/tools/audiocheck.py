#!/usr/bin/env python3
"""audiocheck: prove the PC port's sound from a captured mix, without listening.

    port/tools/audiocheck.py rms    CAP.wav [--step S]                 # RMS/peak per window
    port/tools/audiocheck.py stream CAP.wav TRACK [--at T ...]         # vs the disc's .dsp decode
    port/tools/audiocheck.py resid  CAP.wav TRACK T0 T1 [--step S]     # what plays ON TOP of TRACK
    port/tools/audiocheck.py underrun MIX.wav DEVICE.raw [--from T]   # did the mix REACH the device?

CAP.wav is what the port rendered: `SOA_AUDIO_WAV=<file>` (port/sdk/audio_pc.c), or the
SDL disk driver's raw S16LE stereo (`SDL_AUDIO_DRIVER=disk SDL_AUDIO_DISK_OUTPUT_FILE=`;
pass `--raw RATE` for that).  TRACK is a streamed track name (`m01`, `m02`, ...), decoded
from the extracted disc by tools/gamedata/dsp.py -- an independent DSP-ADPCM decoder.

`stream` resamples the reference to the capture rate, finds a 4 s window of the capture
in it by FFT cross-correlation and prints the waveform correlation, gain and the ref
offset.  A correct streamer gives corr > 0.99 and the SAME offset at every probe
(a drifting or growing offset = dropped/duplicated ring halves).  `resid` subtracts the
aligned, gain-matched track and prints the residual RMS: sound effects and jingles show
up as residual bursts at the times the game started them.

Limits.  For sequenced music and sound effects there is no reference: `resid` only shows that something of
the right loudness plays at the right time (compare with tools/gamedata/musyx.py renders by hand).
`stream`/`rms`/`resid` check the MIX, not its delivery: the mix can be perfect while the device
starves (when the render thread is blocked, for example).  So also run `underrun` on the SDL disk
driver's device.raw: silent gaps (>= 20 ms, 10 ms windows) that the device got and the mix did not
have = the render thread missed its deadline.  The disk driver paces in real time but is not a real
device: zero underruns here is necessary, not sufficient.
Needs numpy, $SOAL_TOOLS (tools/gamedata/) and the extracted disc (tools/gamedata/aklz.py DEFAULT_ROOT).
"""
import argparse
import io
import os
import sys
import wave

import numpy as np

import soapaths  # noqa: E402
ROOT = str(soapaths.DECOMP)
sys.path.insert(0, os.path.join(soapaths.need_tools(), "tools", "gamedata"))


def load_wav(data):
    w = wave.open(data if not isinstance(data, (bytes, bytearray)) else io.BytesIO(data))
    rate, ch = w.getframerate(), w.getnchannels()
    a = np.frombuffer(w.readframes(w.getnframes()), dtype="<i2").reshape(-1, ch).astype(float)
    return rate, a


def load_capture(path, raw_rate):
    if raw_rate:
        return raw_rate, np.fromfile(path, dtype="<i2").reshape(-1, 2).astype(float)
    return load_wav(path)


def load_track(name, rate):
    import dsp  # tools/gamedata/dsp.py

    rr, ref = load_wav(dsp.track_wav(name))
    n = int(len(ref) * rate / rr)
    x = np.arange(n) * rr / rate
    return np.stack([np.interp(x, np.arange(len(ref)), ref[:, k]) for k in range(ref.shape[1])], 1)


def align(cap, ref, rate, t0, secs=4.0, ch=0):
    """(ref index - capture index, waveform corr, gain) for the window at t0."""
    win = cap[int(t0 * rate):int((t0 + secs) * rate), ch]
    b = ref[:, ch]
    if len(win) == 0 or len(b) <= len(win):
        return None
    n = 1 << int(np.ceil(np.log2(len(b) + len(win))))
    xc = np.fft.irfft(np.fft.rfft(b, n) * np.conj(np.fft.rfft(win, n)), n)[:len(b) - len(win)]
    lag = int(np.argmax(xc))
    seg = b[lag:lag + len(win)]
    if not seg.any() or not win.any():
        return lag - int(t0 * rate), 0.0, 0.0
    return lag - int(t0 * rate), float(np.corrcoef(win, seg)[0, 1]), float(np.dot(win, seg) / np.dot(seg, seg))


def cmd_rms(a):
    rate, cap = load_capture(a.capture, a.raw)
    step = int(a.step * rate)
    out = []
    for i in range(0, len(cap) - step + 1, step):
        seg = cap[i:i + step]
        out.append("%g:%d/%d" % (i / rate, np.sqrt((seg ** 2).mean()), np.abs(seg).max()))
    print("%d Hz, %.1f s  (time:rms/peak)" % (rate, len(cap) / rate))
    print(" ".join(out))


def cmd_stream(a):
    rate, cap = load_capture(a.capture, a.raw)
    ref = load_track(a.track, rate)
    probes = a.at or [t for t in np.arange(5, len(cap) / rate - 5, 10)]
    for t in probes:
        for ch in range(min(cap.shape[1], ref.shape[1])):
            r = align(cap, ref, rate, t, ch=ch)
            if r is None:
                continue
            off, cc, g = r
            print("t=%6.1fs ch%d  ref offset %+9.3fs  corr %.4f  gain %.3f" % (t, ch, off / rate, cc, g))


def cmd_resid(a):
    rate, cap = load_capture(a.capture, a.raw)
    ref = load_track(a.track, rate)
    anchor = a.anchor if a.anchor is not None else max(0.0, a.t0 - 6)
    off, cc, g = align(cap, ref, rate, anchor)
    print("aligned at %.1fs: corr %.4f gain %.3f" % (anchor, cc, g))
    step = int(a.step * rate)
    out = []
    for i in range(int(a.t0 * rate), int(a.t1 * rate), step):
        j = i + step
        if i + off < 0 or j + off > len(ref):
            break
        res = cap[i:j] - g * ref[i + off:j + off, :cap.shape[1]]
        out.append("%.2f:%d/%d" % (i / rate, np.sqrt((cap[i:j] ** 2).mean()), np.sqrt((res ** 2).mean())))
    print("time:capture rms/residual rms")
    print(" ".join(out))


def silent_gaps(cap, rate, t_from, thresh=5.0, min_len=0.02):
    win = int(rate * 0.01)
    n = len(cap) // win
    rms = np.sqrt((cap[:n * win, 0].reshape(n, win) ** 2).mean(1))
    gaps, start = [], None
    for i in range(int(t_from / 0.01), n):
        if rms[i] < thresh and start is None:
            start = i
        elif rms[i] >= thresh and start is not None:
            if (i - start) * 0.01 >= min_len:
                gaps.append((start * 0.01, (i - start) * 0.01))
            start = None
    return gaps


def cmd_underrun(a):
    mr, mix = load_wav(a.mix)
    dr, dev = load_capture(a.device, a.device_rate)
    gm, gd = silent_gaps(mix, mr, a.t_from), silent_gaps(dev, dr, a.t_from)
    print("mix:    %d gaps, %.2f s silent (from %.0f s)" % (len(gm), sum(g[1] for g in gm), a.t_from))
    print("device: %d gaps, %.2f s silent" % (len(gd), sum(g[1] for g in gd)))
    print("first device gaps (start s, len s):", [(round(t, 2), round(l, 2)) for t, l in gd[:12]])
    extra = len(gd) - len(gm)
    print("RESULT: %s (%+d gaps at the device vs the mix)" % ("UNDERRUNS" if extra > 3 else "OK", extra))
    sys.exit(1 if extra > 3 else 0)


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("--raw", type=int, metavar="RATE", help="capture is SDL disk raw S16LE stereo at RATE")
    sub = p.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("rms")
    s.add_argument("capture")
    s.add_argument("--step", type=float, default=1.0)
    s = sub.add_parser("stream")
    s.add_argument("capture")
    s.add_argument("track")
    s.add_argument("--at", type=float, nargs="*")
    s = sub.add_parser("resid")
    s.add_argument("capture")
    s.add_argument("track")
    s.add_argument("t0", type=float)
    s.add_argument("t1", type=float)
    s.add_argument("--step", type=float, default=0.1)
    s.add_argument("--anchor", type=float, help="time of a stretch with no effects (default t0-6)")
    s = sub.add_parser("underrun")
    s.add_argument("mix")
    s.add_argument("device")
    s.add_argument("--device-rate", type=int, default=44100, help="device.raw rate (S16LE stereo)")
    s.add_argument("--from", dest="t_from", type=float, default=16.0, help="ignore the boot silence before T s")
    a = p.parse_args(argv)
    {"rms": cmd_rms, "stream": cmd_stream, "resid": cmd_resid, "underrun": cmd_underrun}[a.cmd](a)


if __name__ == "__main__":
    main()
