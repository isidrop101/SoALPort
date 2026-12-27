#!/usr/bin/env python3
"""audiospeed: measure what the speed-audio modes did to a captured mix.

    port/tools/audiospeed.py same  A.wav B.wav                      # sample-identical prefix, envelope difference
    port/tools/audiospeed.py scale REF.wav T0 T1 TEST.wav [--smax 8]   # how a REF segment (seconds, speed x1) reappears in TEST
    port/tools/audiospeed.py env   WAV [--win 0.5] [--n 80]         # RMS per window (find where the sound is)
    port/tools/audiospeed.py tone  WAV                              # each burst of a SOA_AUDIO_TEST_TONE run: duration, pitch

`scale` answers two questions about the same sound played at game speed S:
  duration  the best time-scale s (TEST plays the segment s times faster) and where it starts in TEST;
  pitch     whether the best match has the spectrum unshifted ("same") or shifted up by the factor s ("resampled").
Both come from one search: the REF log-band spectrogram (36 bands, 150 Hz-5 kHz, 20 ms frames) is time-scaled by every s in
1..smax, shifted in frequency by 1 or by s, and matched against the TEST spectrogram at every offset (normalised correlation).
Modes: 0 "Speed up" gives p ~ s, mode 1 "keep pitch" gives p ~ 1, mode 2 plays BGM in real time (s ~ 1).

Limits: it does not say whether the music sounds good (a time-stretch at x8 is rough by construction), nor anything about the
device (only the mix the port rendered: SOA_AUDIO_WAV).  The REF segment must be deterministic game audio (the boot / title
music is, until the first input).  Needs numpy.
"""
import argparse
import wave

import numpy as np


def load(path):
    w = wave.open(path)
    a = np.frombuffer(w.readframes(w.getnframes()), dtype="<i2").reshape(-1, w.getnchannels()).astype(float)
    return w.getframerate(), a.mean(axis=1)


def rms_env(a, rate, hop=0.01):
    h = int(rate * hop)
    n = len(a) // h
    return np.sqrt((a[: n * h].reshape(n, h) ** 2).mean(axis=1)) + 1e-9


def cmd_same(args):
    ra, a = load(args.a)
    rb, b = load(args.b)
    m = min(len(a), len(b))
    ne = np.nonzero(a[:m] != b[:m])[0]
    print("rate %d/%d, length %.2f/%.2f s" % (ra, rb, len(a) / ra, len(b) / rb))
    print("identical prefix: %s samples (%.2f s)" % ("ALL %d" % m if len(ne) == 0 else ne[0], (m if len(ne) == 0 else ne[0]) / ra))
    ea, eb = rms_env(a, ra, 0.1), rms_env(b, rb, 0.1)
    k = min(len(ea), len(eb))
    print("0.1 s RMS envelope: max diff %.1f, corr %.4f" % (np.abs(ea[:k] - eb[:k]).max(), np.corrcoef(ea[:k], eb[:k])[0, 1]))


def cmd_env(args):
    r, a = load(args.wav)
    e = rms_env(a, r, args.win)
    print(" ".join("%d" % x for x in e[: args.n]))


def bands(a, rate, hop=0.02, nb=36, f0=150.0, f1=5000.0):
    """log band energies, nb bands log-spaced f0..f1, one frame per `hop` seconds: (nb, frames)"""
    n = 2048
    h = int(rate * hop)
    win = np.hanning(n)
    edges = np.geomspace(f0, f1, nb + 1)
    f = np.fft.rfftfreq(n, 1.0 / rate)
    idx = np.searchsorted(f, edges)
    out = []
    for i in range(0, len(a) - n, h):
        sp = np.abs(np.fft.rfft(a[i : i + n] * win)) ** 2
        c = np.concatenate([[0], np.cumsum(sp)])
        out.append(np.log10(np.array([c[max(idx[k + 1], idx[k] + 1)] - c[idx[k]] for k in range(nb)]) + 1.0))
    return np.array(out).T, nb / np.log2(f1 / f0)


def cmd_scale(args):
    rr, ref = load(args.ref)
    rt, test = load(args.test)
    hop = 0.02
    br, per_oct = bands(ref[int(args.t0 * rr) : int(args.t1 * rr)], rr, hop)
    bt, _ = bands(test, rt, hop)
    best = (-2, 0, 0, 0)
    for s in np.arange(1.0, args.smax + 1e-9, 0.05):
        n = int(br.shape[1] / s)
        if n < 15 or n >= bt.shape[1]:
            continue
        q0 = np.array([np.interp(np.linspace(0, br.shape[1] - 1, n), np.arange(br.shape[1]), r) for r in br])
        for pmode, p in (("same", 1.0), ("resampled", s)):
            sh = int(round(np.log2(p) * per_oct))
            q = q0[: q0.shape[0] - sh] if sh >= 0 else q0[-sh:]       # the ref bands that stay in range, shifted up by sh
            t = bt[sh:] if sh >= 0 else bt[: bt.shape[0] + sh]
            if q.shape[0] < 12:
                continue
            q = q - q.mean(axis=1, keepdims=True)
            tt = t - t.mean(axis=1, keepdims=True)
            L = tt.shape[1]
            num = sum(np.fft.irfft(np.fft.rfft(tt[r], L + n) * np.conj(np.fft.rfft(q[r], L + n)), L + n)[: L - n] for r in range(q.shape[0]))
            ssq = sum(np.convolve(tt[r] ** 2, np.ones(n), "valid")[: L - n] for r in range(q.shape[0]))
            nc = num / (np.sqrt(ssq * (q ** 2).sum()) + 1e-12)
            j = int(np.argmax(nc))
            if nc[j] > best[0]:
                best = (nc[j], s, j, pmode)
    corr, s, off, pmode = best
    print("duration: segment %.1f-%.1f s of REF reappears %.2fx faster in TEST at %.2f s" % (args.t0, args.t1, s, off * hop))
    print("pitch: %s  (spectrogram match %.3f; 'same' = pitch unchanged, 'resampled' = raised by the speed factor)" % (pmode, corr))


def cmd_tone(args):
    """SOA_AUDIO_TEST_TONE=hz renders a 1 s on / 1 s off sine in game time: at speed S (mode 0/1) every burst is 1/S s long, at
    S x the pitch in mode 0 and at the same pitch in mode 1."""
    r, a = load(args.wav)
    h = int(r * 0.005)
    e = rms_env(a, r, 0.005)
    on = e > 0.25 * e.max()
    i, runs = 0, []
    while i < len(on):
        if on[i]:
            j = i
            while j < len(on) and on[j]:
                j += 1
            runs.append((i, j))
            i = j
        else:
            i += 1
    print("burst  start(s)  length(ms)  peak(Hz)")
    for k, (i, j) in enumerate(runs):
        if j - i < 4:
            continue
        mid = a[(i + (j - i) // 4) * h : (j - (j - i) // 4) * h]
        if len(mid) < 256:
            continue
        sp = np.abs(np.fft.rfft(mid * np.hanning(len(mid)), 1 << 16))
        print("%5d  %8.3f  %10.1f  %8.1f" % (k, i * 0.005, (j - i) * 5.0, np.argmax(sp) * r / (1 << 16)))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("same"); p.add_argument("a"); p.add_argument("b"); p.set_defaults(f=cmd_same)
    p = sub.add_parser("env"); p.add_argument("wav"); p.add_argument("--win", type=float, default=0.5); p.add_argument("--n", type=int, default=80); p.set_defaults(f=cmd_env)
    p = sub.add_parser("tone"); p.add_argument("wav"); p.set_defaults(f=cmd_tone)
    p = sub.add_parser("scale"); p.add_argument("ref"); p.add_argument("t0", type=float); p.add_argument("t1", type=float); p.add_argument("test")
    p.add_argument("--smax", type=float, default=8.0); p.set_defaults(f=cmd_scale)
    args = ap.parse_args()
    args.f(args)


if __name__ == "__main__":
    main()
