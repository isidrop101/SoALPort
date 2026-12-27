/* Time-stretch for "Speed up, keep pitch": a C wrapper around Signalsmith Stretch (MIT, header-only,
 * FetchContent in port/CMakeLists.txt) for the audio thread in audio_pc.c, and the resampler of "Speed up" (pitch rises).
 *
 * The synth is rendered at game speed (more cycles per second of wall time); this squeezes the rendered game-time audio
 * into less wall time WITHOUT raising the pitch: n_in interleaved s16 frames in, n_out < n_in frames out.  The ratio may
 * change on every call (the audio thread ramps it).  Not thread safe: one audio thread owns an instance. */
#include <cmath>
#include <cstdint>
#include <vector>

#include "signalsmith-stretch/signalsmith-stretch.h"

struct SoaStretch {
    signalsmith::stretch::SignalsmithStretch<float> st;
    int channels;
    std::vector<float> in, out; /* planar, channels x capacity */
    int cap;
};

extern "C" {

void* soa_stretch_new(int channels, int rate) {
    SoaStretch* s = new SoaStretch();
    s->channels = channels;
    s->cap = 0;
    s->st.presetCheaper(channels, (float)rate); /* 100 ms block / 40 ms hop: ~half the CPU of presetDefault */
    return s;
}

void soa_stretch_free(void* p) { delete static_cast<SoaStretch*>(p); }

void soa_stretch_reset(void* p) { static_cast<SoaStretch*>(p)->st.reset(); }

/* One output frame per `step` input frames is the caller's business; this just converts and runs the stretcher. */
void soa_stretch_process(void* p, const int16_t* in, int n_in, int16_t* out, int n_out) {
    SoaStretch* s = static_cast<SoaStretch*>(p);
    int ch = s->channels, c, i;
    if (n_in > s->cap || n_out > s->cap) {
        s->cap = n_in > n_out ? n_in : n_out;
        s->in.assign((size_t)ch * s->cap, 0.f);
        s->out.assign((size_t)ch * s->cap, 0.f);
    }
    std::vector<float*> ip(ch), op(ch);
    for (c = 0; c < ch; c++) {
        ip[c] = s->in.data() + (size_t)c * s->cap;
        op[c] = s->out.data() + (size_t)c * s->cap;
        for (i = 0; i < n_in; i++) ip[c][i] = in[i * ch + c] * (1.0f / 32768.0f);
    }
    s->st.process(ip, n_in, op, n_out);
    for (c = 0; c < ch; c++)
        for (i = 0; i < n_out; i++) {
            float v = op[c][i] * 32768.0f;
            out[i * ch + c] = (int16_t)(v > 32767.f ? 32767 : v < -32768.f ? -32768 : (int)(v < 0 ? v - 0.5f : v + 0.5f));
        }
}

} /* extern "C" */

/* ---- "Speed up": play the rendered audio `ratio` times faster, pitch up by the same factor -------------------------------------
 * A band-limited (windowed sinc) resampler, because plain interpolation (SDL's stream resampler included) lets everything above
 * (rate / 2) / ratio fold back as noise.  The kernel's cutoff is
 * 0.94 * (rate / 2) / max(1, ratio), 10 zero crossings, Blackman window; the ratio may change on every call.  Latency: half a
 * kernel (<= 7 ms up to x8). */
struct SoaResamp {
    int channels;
    std::vector<float> hist[8]; /* input history, per channel */
    double pos;                 /* position of the next output sample in hist */
    std::vector<float> kern;    /* K(x) for x in [0, ZC], KRES samples per unit */
};

static const int ZC = 10, KRES = 1024;
static const double MAXRATIO = 32.0, CUT = 0.94;

extern "C" {

void* soa_resample_new(int channels) {
    SoaResamp* r = new SoaResamp();
    const double pi = 3.14159265358979323846;
    r->channels = channels > 8 ? 8 : channels;
    r->kern.resize((size_t)ZC * KRES + 2);
    for (size_t i = 0; i < r->kern.size(); i++) {
        double x = (double)i / KRES, w = x / ZC;
        double sinc = x == 0.0 ? 1.0 : std::sin(pi * x) / (pi * x);
        double win = w >= 1.0 ? 0.0 : 0.42 + 0.5 * std::cos(pi * w) + 0.08 * std::cos(2 * pi * w);
        r->kern[i] = (float)(sinc * win);
    }
    return r;
}

void soa_resample_free(void* p) { delete static_cast<SoaResamp*>(p); }

void soa_resample_reset(void* p) {
    SoaResamp* r = static_cast<SoaResamp*>(p);
    int pad = (int)std::ceil(ZC * MAXRATIO / CUT) + 2;
    for (int c = 0; c < r->channels; c++) r->hist[c].assign((size_t)pad, 0.f);
    r->pos = pad;
}

/* Appends n_in interleaved frames, writes up to `cap` output frames, returns how many. */
int soa_resample_process(void* p, const int16_t* in, int n_in, double ratio, int16_t* out, int cap) {
    SoaResamp* r = static_cast<SoaResamp*>(p);
    int ch = r->channels, c, i, n_out = 0;
    double scale = CUT / (ratio > 1.0 ? ratio : 1.0); /* 2 * cutoff, in cycles per input sample */
    double half = ZC / scale;
    if (r->hist[0].empty()) soa_resample_reset(p);
    for (c = 0; c < ch; c++)
        for (i = 0; i < n_in; i++) r->hist[c].push_back(in[i * ch + c] * (1.0f / 32768.0f));
    while (n_out < cap && r->pos + half + 1 < (double)r->hist[0].size()) {
        int i0 = (int)std::ceil(r->pos - half), i1 = (int)std::floor(r->pos + half);
        for (c = 0; c < ch; c++) {
            const float* h = r->hist[c].data();
            double acc = 0.0;
            for (i = i0; i <= i1; i++) {
                double x = std::fabs((i - r->pos) * scale) * KRES;
                int k = (int)x;
                float f = (float)(x - k);
                acc += h[i] * (r->kern[(size_t)k] * (1.f - f) + r->kern[(size_t)k + 1] * f);
            }
            double v = acc * scale * 32768.0;
            out[n_out * ch + c] = (int16_t)(v > 32767.0 ? 32767 : v < -32768.0 ? -32768 : (int)(v < 0 ? v - 0.5 : v + 0.5));
        }
        n_out++;
        r->pos += ratio;
    }
    /* drop what no future kernel can reach */
    {
        int keep_from = (int)std::floor(r->pos - ZC * MAXRATIO / CUT) - 2;
        if (keep_from > 0) {
            for (c = 0; c < ch; c++) r->hist[c].erase(r->hist[c].begin(), r->hist[c].begin() + keep_from);
            r->pos -= keep_from;
        }
    }
    return n_out;
}

} /* extern "C" */
