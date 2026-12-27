// Frame interpolation: shows 60, 90 or 120 frames per second from a game that draws 30.
//
// The hook on process() keeps the command stream of a step instead of drawing it. At the end of the step, each draw
// gets a start position from the step before; the added frames are copies of the stream with positions between the
// start and the real one. The last frame of a step is the recording itself. The game transforms its models on the
// CPU, so nearly all vertices are in view space, and the work is done on positions seen from the camera.
//
// Matching: two draws can be the same object if primitive, vertex count, layout and vertex arrays (or texture, when
// there is no array) are equal. If several draws share this key, a pair must be the nearest in both directions,
// after the motion of the camera is taken out. That motion is found from the draws that occur once: most scenery is
// static, so many of them moved by the same rotation and translation.
//
// Not blended:
// - Draws without a partner. They only follow the camera, like the scenery around them.
// - A jump: a run of draws that moved together, far on the screen, by more than its size, and not like the step
//   before. It is shown at its new place.
// - Everything in 3D after a camera cut: the whole picture moved much more than in the step before.
// - The whole step if few draws have a partner (a new scene), or a command was unknown or damaged: no frames added.
// - Indexed or integer positions, and vertices with their own matrix. They are replayed as they are.
// Texture matrices and projections are blended if the draws that use them agree on the old value.
//
// SOA_INTERP_LOG=1   statistics every 300 recorded steps; 2: a line per step too
// SOA_INTERP_TEST=same   the added frames are the unchanged recording
// SOA_INTERP_SHOW=k   the last frame of a step shows the added frame k

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

struct SoaProcessResult {
    uint32_t bytesProcessed;
    bool drawDone;
};

extern "C" {
SoaProcessResult __real__ZN6aurora2gx4fifo7processEPKhj(const uint8_t* data, uint32_t size);
SoaProcessResult __wrap__ZN6aurora2gx4fifo7processEPKhj(const uint8_t* data, uint32_t size);
void GXDrawDone(void);
void soa_interp_set_pictures(int n);
int soa_interp_frame_end(void);
void soa_interp_draw(int k);
void soa_interp_skip(void);
int soa_interp_recording(void);
void soa_interp_force_record(int on);
int soa_interp_have_last(void);
void soa_interp_replay_last(void);
}

namespace {

// Two draws of a new scene can share a key by chance (full-screen quads), hence not zero.
constexpr float kSceneShare = 0.25f;
// Screen distances are in half screen widths. In recorded play the median draw moves up to 0.07 per step while the
// camera turns, and 0.2 to 10 over a gap of 33 steps if the view changed.
constexpr float kCutAlways = 0.6f, kCutSudden = 0.15f, kCutGrowth = 4.0f;
// A run of draws that moved further than this can be a jump. The limit is lower if its partners stand elsewhere in the
// order of the draws than those of its neighbours: then it may be another copy of the model. In recorded play,
// pieces of 0.06 screens move up to 0.14 in a step, and all of them keep the order.
constexpr float kJumpScreen = 0.25f, kLoneJump = 0.03f;
// A point is static if the camera motion predicts it this well, relative to its depth. Static scenery is within
// 0.001 in recorded play, walking people are at 0.01 and more.
constexpr float kStaticError = 0.002f;
// Larger groups of equal draws are searched only around the same place in the order.
constexpr int kGroupWindow = 32;

struct Vec {
    float x = 0, y = 0, z = 0;
};
Vec operator+(Vec a, Vec b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec operator-(Vec a, Vec b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec operator*(Vec a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
float length(Vec a) { return std::sqrt(dot(a, a)); }
Vec cross(Vec a, Vec b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }

using Mat = std::array<float, 12>;  // 3 rows of 4, as in the matrix memory
constexpr Mat kIdentity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};

Vec transform(const Mat& m, Vec p) {
    return {m[0] * p.x + m[1] * p.y + m[2] * p.z + m[3], m[4] * p.x + m[5] * p.y + m[6] * p.z + m[7],
            m[8] * p.x + m[9] * p.y + m[10] * p.z + m[11]};
}

bool invert(const Mat& m, Mat& out) {
    const Vec r0{m[0], m[1], m[2]}, r1{m[4], m[5], m[6]}, r2{m[8], m[9], m[10]};
    const Vec c0 = cross(r1, r2), c1 = cross(r2, r0), c2 = cross(r0, r1);
    const float det = dot(r0, c0);
    // A flattened model has no inverse: compare with the volume that the row lengths would give.
    if (!(std::fabs(det) > 1e-4f * length(r0) * length(r1) * length(r2))) return false;
    const float s = 1 / det;
    const Vec t{m[3], m[7], m[11]};
    const Vec a = Vec{c0.x, c1.x, c2.x} * s, b = Vec{c0.y, c1.y, c2.y} * s, c = Vec{c0.z, c1.z, c2.z} * s;
    out = {a.x, a.y, a.z, -dot(a, t), b.x, b.y, b.z, -dot(b, t), c.x, c.y, c.z, -dot(c, t)};
    return true;
}

uint16_t get16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
uint32_t get32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return std::endian::native == std::endian::little ? __builtin_bswap32(v) : v;
}
float getFloat(const uint8_t* p) { return std::bit_cast<float>(get32(p)); }
void putFloat(uint8_t* p, float f) {
    uint32_t v = std::bit_cast<uint32_t>(f);
    if (std::endian::native == std::endian::little) v = __builtin_bswap32(v);
    std::memcpy(p, &v, 4);
}

uint64_t mix(uint64_t h, uint64_t v) {
    h = (h ^ v) * 0x9E3779B97F4A7C15ull;
    return h ^ h >> 29;
}

enum class Path : uint8_t { Hold, Blend, Camera, Slide };

struct Draw {
    uint64_t key;
    uint64_t uv;       // hash of the direct texture coordinates; 0 if they come from an array
    uint32_t pos;      // offset of the first position in the stream
    uint32_t first;    // its index in Step::eye
    uint32_t stride, count;
    int matrix;        // index in Step::matrices
    int projection;    // index in Step::loads, or -1 if set in an earlier step
    int uses, useCount;  // range in Step::uses: the loads of its texture matrices
    bool usable;       // the positions can be read and changed
    bool ortho;
    float zoom;        // projection scale: half screen widths per unit (at depth 1 if not ortho)
    Vec center;
    float radius;
    // Filled in by the matching:
    int partner;
    Path path;
    Vec motion;        // of the center, without the camera
    bool hasMotion;
};

// A projection or texture matrix written by the stream.
struct Load {
    uint32_t offset, addr, words;
    int old;  // load of the previous step to blend from, -1 = none, -2 = the draws disagree
};

struct Step {
    std::vector<uint8_t> bytes;
    std::vector<Draw> draws;
    std::vector<Vec> eye;  // positions as the camera sees them
    std::vector<Mat> matrices;
    std::vector<Load> loads;
    std::vector<int> uses;
    std::vector<std::pair<uint64_t, int>> order;  // (key, draw), sorted
    bool good = true;
    bool valid = false;
    float travel = -1;  // how far the median draw moved on the screen; -1 = not known

    void clear() {
        bytes.clear();
        draws.clear();
        eye.clear();
        matrices.clear();
        loads.clear();
        uses.clear();
        order.clear();
        good = true;
        valid = false;
        travel = -1;
    }
};

// ---- Decoding ----

constexpr uint32_t kProjectionAddr = 0x1020;
constexpr uint32_t kFullProjection = 0x10000;  // stands for the address of Aurora's 4x4 projection

// The part of the GX state that is needed to find the vertices. It follows the stream also when nothing is recorded.
struct Decoder {
    uint32_t vcdLow = 0, vcdHigh = 0;
    std::array<std::array<uint32_t, 3>, 8> vat{};
    std::array<uint64_t, 16> arrays{};
    uint64_t texture = 0;  // map 0
    std::array<float, 256> xf{};
    uint32_t mtxIndexA = 0, mtxIndexB = 0, texGens = 0;
    bool ortho = false;
    float zoom = 1;

    // Loads of the recorded step that wrote these values last.
    std::array<int, 64> rowLoad{};
    int projectionLoad = -1;
    bool matrixDirty = true, usesDirty = true;

    struct Layout {
        uint32_t size, posOffset, posMode, posType, posCount, uvOffset, uvSize;
        bool valid;
        uint64_t arrayKey;
        bool hasArray;
    };
    std::array<Layout, 8> layouts{};
    uint8_t layoutKnown = 0;

    void beginStep() {
        rowLoad.fill(-1);
        projectionLoad = -1;
        matrixDirty = usesDirty = true;
    }

    const Layout& layout(int fmt) {
        Layout& l = layouts[fmt];
        if (layoutKnown >> fmt & 1) return l;
        layoutKnown |= uint8_t(1 << fmt);
        l = {};
        l.valid = true;
        const auto& [a, b, c] = vat[fmt];
        constexpr uint8_t numberSize[8] = {1, 1, 2, 2, 4, 0, 0, 0}, colorSize[8] = {2, 3, 4, 2, 3, 4, 0, 0};
        uint32_t size = uint32_t(std::popcount(vcdLow & 0x1FF));
        const auto add = [&](int array, uint32_t mode, uint32_t direct) {
            if (mode == 1 && direct == 0) l.valid = false;
            if (mode >= 2) {
                l.arrayKey = mix(l.arrayKey, arrays[array] + mode);
                l.hasArray = true;
            }
            size += mode == 0 ? 0 : mode == 1 ? direct : mode - 1;
        };
        l.posOffset = size;
        l.posMode = vcdLow >> 9 & 3;
        l.posCount = 2 + (a & 1);
        l.posType = a >> 1 & 7;
        add(0, l.posMode, l.posCount * numberSize[l.posType]);
        const uint32_t normal = vcdLow >> 11 & 3;
        add(1, normal, (a >> 9 & 1 ? 9 : 3) * numberSize[a >> 10 & 7]);
        if (normal >= 2 && (a >> 9 & 1) && a >> 31) size += 2 * (normal - 1);  // one index for each of N, B, T
        add(2, vcdLow >> 13 & 3, colorSize[a >> 14 & 7]);
        add(3, vcdLow >> 15 & 3, colorSize[a >> 18 & 7]);
        l.uvOffset = size;
        const uint32_t tex[8] = {a >> 21, b, b >> 9, b >> 18, b >> 27, c >> 5, c >> 14, c >> 23};
        for (int i = 0; i < 8; ++i)
            add(4 + i, vcdHigh >> 2 * i & 3, (1 + (tex[i] & 1)) * numberSize[tex[i] >> 1 & 7]);
        l.uvSize = size - l.uvOffset;
        l.size = size;
        return l;
    }

    void setMatrixIndex(bool high, uint32_t v) {
        uint32_t& index = high ? mtxIndexB : mtxIndexA;
        if (index == v) return;
        index = v;
        matrixDirty = usesDirty = true;
    }

    void addLoad(Step* step, const uint8_t* values, uint32_t addr, uint32_t words) {
        const int id = int(step->loads.size());
        step->loads.push_back({uint32_t(values - step->bytes.data()), addr, words, -1});
        if (addr >= kProjectionAddr) {
            projectionLoad = id;
            return;
        }
        for (uint32_t row = addr / 4; row <= (addr + words - 1) / 4; ++row) rowLoad[row] = id;
        usesDirty = true;
    }

    void loadXf(Step* step, uint32_t addr, uint32_t words, const uint8_t* values) {
        if (addr < xf.size()) {
            const uint32_t n = std::min<uint32_t>(words, uint32_t(xf.size()) - addr);
            for (uint32_t i = 0; i < n; ++i) xf[addr + i] = getFloat(values + 4 * i);
            matrixDirty = true;
            if (step) addLoad(step, values, addr, n);
            return;
        }
        for (uint32_t i = 0; i < words && i < 0x100; ++i) {
            const uint32_t v = get32(values + 4 * i);
            if (addr + i == 0x1018) setMatrixIndex(false, v);
            if (addr + i == 0x1019) setMatrixIndex(true, v);
            if (addr + i == 0x103F) texGens = v & 15, usesDirty = true;
        }
        if (addr <= kProjectionAddr + 6 && addr + words > kProjectionAddr) {
            projectionLoad = -1;
            if (addr != kProjectionAddr || words != 7) return;
            ortho = get32(values + 24) != 0;
            zoom = std::fabs(getFloat(values));
            if (step) addLoad(step, values, addr, 6);
        }
    }

    void draw(Step& step, int cmd, uint32_t count, const Layout& l, const uint8_t* vertices) {
        if (count == 0) return;
        Draw d{};
        d.partner = -1;
        d.pos = uint32_t(vertices - step.bytes.data()) + l.posOffset;
        d.first = uint32_t(step.eye.size());
        d.stride = l.size;
        d.count = count;
        d.ortho = ortho;
        d.zoom = zoom;
        d.projection = projectionLoad;
        d.key = mix(mix(mix(mix(uint64_t(cmd & 0xF8) << 32 | count, vcdLow), vcdHigh), l.size), ortho);
        d.key = mix(d.key, l.hasArray ? l.arrayKey : texture);
        if (!l.hasArray) {
            d.uv = 1;
            for (uint32_t i = 0; i < count; ++i)
                for (uint32_t j = 0; j < l.uvSize; j += 4) {
                    uint32_t v = 0;
                    std::memcpy(&v, vertices + size_t(i) * l.size + l.uvOffset + j, std::min(4u, l.uvSize - j));
                    d.uv = mix(d.uv, v);
                }
        }
        if (usesDirty) {
            usesDirty = false;
            useStart = int(step.uses.size());
            for (uint32_t i = 0; i < std::min(texGens, 8u); ++i) {
                const uint32_t row = i < 4 ? mtxIndexA >> (6 + 6 * i) & 63 : mtxIndexB >> 6 * (i - 4) & 63;
                const int id = rowLoad[row];
                if (row < 60 && id >= 0 && std::find(step.uses.begin() + useStart, step.uses.end(), id) == step.uses.end())
                    step.uses.push_back(id);
            }
            useEnd = int(step.uses.size());
        }
        d.uses = useStart;
        d.useCount = useEnd - useStart;
        if (matrixDirty) {
            matrixDirty = false;
            const uint32_t row = std::min(mtxIndexA & 63, 61u);
            Mat m;
            std::copy_n(xf.begin() + row * 4, 12, m.begin());
            step.matrices.push_back(m);
            matrixIsIdentity = m == kIdentity;
        }
        d.matrix = int(step.matrices.size()) - 1;
        d.usable = l.posMode == 1 && l.posType == 4 && l.posCount == 3 && !(vcdLow & 1);
        if (d.usable) {
            const Mat& m = step.matrices.back();
            Vec sum;
            for (uint32_t i = 0; i < count; ++i) {
                const uint8_t* p = vertices + size_t(i) * l.size + l.posOffset;
                Vec v{getFloat(p), getFloat(p + 4), getFloat(p + 8)};
                if (!matrixIsIdentity) v = transform(m, v);
                step.eye.push_back(v);
                sum = sum + v;
            }
            d.center = sum * (1.0f / float(count));
            float r = 0;
            for (uint32_t i = 0; i < count; ++i) {
                const Vec v = step.eye[d.first + i] - d.center;
                r = std::max(r, dot(v, v));
            }
            d.radius = std::sqrt(r);
            // Also false for NaN and infinity.
            if (!(length(d.center) < 1e9f && d.radius < 1e9f && zoom < 1e9f)) {
                d.usable = false;
                step.eye.resize(d.first);
            }
        }
        step.draws.push_back(d);
    }

    // Follows whole commands; adds the draws to the step if there is one. False if a command is unknown or too long.
    bool run(const uint8_t* data, size_t size, Step* step) {
        const uint8_t* p = data;
        const uint8_t* const end = data + size;
        const auto has = [&](uint64_t n) { return n <= uint64_t(end - p); };
        while (p < end) {
            const uint8_t cmd = *p++;
            switch (cmd & 0xF8) {
            case 0x00:  // no operation
            case 0x48:  // forget cached vertices
                break;
            case 0x08: {  // CP register
                if (!has(5)) return false;
                const uint8_t reg = p[0];
                const uint32_t v = get32(p + 1);
                p += 5;
                if (reg >> 4 == 5) vcdLow = v, layoutKnown = 0;
                else if (reg >> 4 == 6) vcdHigh = v, layoutKnown = 0;
                else if (reg >= 0x70 && reg < 0xA0) vat[reg & 7][(reg >> 4) - 7] = v, layoutKnown = 0;
                else if (reg >> 4 == 10) arrays[reg & 15] = v, layoutKnown = 0;
                else if (reg >> 4 == 3) setMatrixIndex(false, v);
                else if (reg >> 4 == 4) setMatrixIndex(true, v);
                break;
            }
            case 0x10: {  // XF registers
                if (!has(4)) return false;
                const uint32_t head = get32(p), words = (head >> 16) + 1;
                p += 4;
                if (!has(uint64_t(words) * 4)) return false;
                loadXf(step, head & 0xFFFF, words, p);
                p += words * 4;
                break;
            }
            case 0x20: case 0x28: case 0x30: case 0x38: {  // XF from an array in memory: the values are not known
                if (!has(4)) return false;
                const uint32_t v = get16(p + 2), addr = v & 0xFFF;
                p += 4;
                for (uint32_t i = addr; i <= addr + (v >> 12) && i < xf.size(); ++i) {
                    xf[i] = std::numeric_limits<float>::quiet_NaN();
                    rowLoad[i / 4] = -1;
                }
                matrixDirty = usesDirty = true;
                break;
            }
            case 0x40:  // display list call, which Aurora ignores
                if (!has(8)) return false;
                p += 8;
                break;
            case 0x50:
                if (!runAurora(p, end, step)) return false;
                break;
            case 0x60:  // BP register
                if (!has(4)) return false;
                p += 4;
                break;
            case 0x80: case 0x90: case 0x98: case 0xA0: case 0xA8: case 0xB0: case 0xB8: {
                if (!has(2)) return false;
                const uint32_t count = get16(p);
                p += 2;
                const Layout& l = layout(cmd & 7);
                if (!l.valid || !has(uint64_t(count) * l.size)) return false;
                if (step) draw(*step, cmd, count, l, p);
                p += count * l.size;
                break;
            }
            default:
                return false;
            }
        }
        return true;
    }

private:
    int useStart = 0, useEnd = 0;
    bool matrixIsIdentity = false;

    bool runAurora(const uint8_t*& p, const uint8_t* end, Step* step) {
        const auto has = [&](uint64_t n) { return n <= uint64_t(end - p); };
        if (!has(2)) return false;
        const uint32_t sub = get16(p);
        p += 2;
        uint32_t size = 0;
        switch (sub) {
        case 0x01: size = 24; break;    // viewport
        case 0x02: size = 16; break;    // scissor
        case 0x03: size = 64; break;    // 4x4 projection
        case 0x20: case 0x22:           // debug text
            if (!has(2)) return false;
            size = 2 + get16(p);
            break;
        case 0x21: size = 0; break;
        case 0x30: size = 34; break;    // texture
        case 0x31: size = 23; break;    // palette
        case 0x32: case 0x33: size = 4; break;
        case 0x34: case 0x37: size = 8; break;
        case 0x35: size = 16; break;    // copy source
        case 0x36: size = 13; break;    // copy size
        case 0x38: case 0x3A: size = 0; break;
        case 0x39: size = 8; break;     // offscreen target
        case 0x1000: size = 20; break;  // polygon offset
        case 0x40: {                    // draw with a length in bytes
            if (!has(5)) return false;
            const uint8_t cmd = p[0];
            const uint32_t bytes = get32(p + 1);
            p += 5;
            if (!has(bytes)) return false;
            if (bytes == 0) return true;
            const Layout& l = layout(cmd & 7);
            if (!l.valid || l.size == 0 || bytes % l.size != 0) return false;
            if (step) draw(*step, cmd, bytes / l.size, l, p);
            p += bytes;
            return true;
        }
        case 0x41: {                    // draw with its own indices
            if (!has(7)) return false;
            const uint8_t cmd = p[0];
            const uint32_t count = get16(p + 1);
            const uint64_t indexBytes = uint64_t(get32(p + 3)) * 2;
            p += 7;
            const Layout& l = layout(cmd & 7);
            if (!l.valid || !has(indexBytes + uint64_t(count) * l.size)) return false;
            p += indexBytes;
            if (step) draw(*step, cmd, count, l, p);
            p += count * l.size;
            return true;
        }
        default:
            if (sub < 0x10 || sub > 0x1F) return false;
            size = 13;                  // array base
        }
        if (!has(size)) return false;
        if (sub == 0x03) {
            ortho = getFloat(p + 4 * 14) == 0;
            zoom = std::fabs(getFloat(p));
            if (step) addLoad(step, p, kFullProjection, 16);
        } else if (sub >= 0x10 && sub <= 0x1F) {
            arrays[sub & 15] = uint64_t(get32(p)) << 32 | get32(p + 4);
            layoutKnown = 0;
        } else if (sub == 0x30 && p[0] == 0) {
            // Address, size and format. The id that follows is a new one in every step.
            texture = 0;
            for (int i = 1; i < 21; i += 4) texture = mix(texture, get32(p + i));
        }
        p += size;
        return true;
    }
};

// ---- Matching ----

struct Matcher {
    std::vector<Vec> from;       // where each vertex of the current step starts
    std::vector<int> best;       // for each draw of the previous step: the current draw nearest to it
    std::vector<float> bestCost;
    std::vector<std::pair<int, int>> single;
    std::vector<float> travels;
    Mat camera = kIdentity, cameraInverse = kIdentity;
    bool haveCamera = false;
    bool cut = false;
    int matched = 0, jumps = 0;

    static float depth(const Draw& d) { return d.ortho ? 1.0f : std::max({std::fabs(d.center.z), d.radius, 1e-3f}); }

    // Rigid motion that takes one triangle to another; false if their shapes differ.
    static bool fit(const Vec (&a)[3], const Vec (&b)[3], Mat& out) {
        const Vec u = a[1] - a[0], v = a[2] - a[0], s = b[1] - b[0], t = b[2] - b[0];
        const float lu = length(u), lv = length(v), lw = length(u - v);
        const float slack = 1e-3f * std::max(lu, lv);
        if (std::fabs(lu - length(s)) > slack || std::fabs(lv - length(t)) > slack ||
            std::fabs(lw - length(s - t)) > slack)
            return false;
        const Vec n = cross(u, v), m = cross(s, t);
        if (!(length(n) > 0.05f * lu * lv) || !(length(m) > 0)) return false;
        const Vec a0 = u * (1 / lu), a2 = n * (1 / length(n)), a1 = cross(a2, a0);
        const Vec b0 = s * (1 / length(s)), b2 = m * (1 / length(m)), b1 = cross(b2, b0);
        const auto row = [&](float x, float y, float z) { return a0 * x + a1 * y + a2 * z; };
        const Vec r[3] = {row(b0.x, b1.x, b2.x), row(b0.y, b1.y, b2.y), row(b0.z, b1.z, b2.z)};
        const Vec c = (a[0] + a[1] + a[2]) * (1 / 3.0f), d = (b[0] + b[1] + b[2]) * (1 / 3.0f);
        out = {r[0].x, r[0].y, r[0].z, d.x - dot(r[0], c), r[1].x, r[1].y, r[1].z, d.y - dot(r[1], c),
               r[2].x, r[2].y, r[2].z, d.z - dot(r[2], c)};
        return true;
    }

    // Takes three draws at a time, and keeps the motion that explains most of the others.
    void findCamera(const Step& prev, const Step& cur) {
        haveCamera = false;
        camera = cameraInverse = kIdentity;
        const size_t n = single.size();
        if (n < 8) return;
        const size_t stride = std::max<size_t>(1, n / 200);
        const float samples = float((n + stride - 1) / stride);
        const auto score = [&](const Mat& m) {
            float s = 0;
            for (size_t i = 0; i < n; i += stride) {
                const Draw& b = cur.draws[single[i].first];
                const Vec e = transform(m, prev.draws[single[i].second].center) - b.center;
                s += std::max(0.0f, 1 - length(e) / (kStaticError * depth(b)));
            }
            return s / samples;
        };
        float bestScore = score(kIdentity);
        uint32_t seed = 1;
        const auto pick = [&] {
            seed = seed * 1664525u + 1013904223u;
            return single[size_t(seed >> 8) % n];
        };
        for (int tries = 0, scored = 0; tries < 600 && scored < 40 && bestScore < 0.95f; ++tries) {
            const std::pair<int, int> p[3] = {pick(), pick(), pick()};
            Vec a[3], b[3];
            for (int i = 0; i < 3; ++i) a[i] = prev.draws[p[i].second].center, b[i] = cur.draws[p[i].first].center;
            Mat m;
            if (!fit(a, b, m)) continue;
            ++scored;
            const float s = score(m);
            if (s > bestScore) bestScore = s, camera = m;
        }
        haveCamera = bestScore > 0.15f && invert(camera, cameraInverse);
        if (!haveCamera) camera = cameraInverse = kIdentity;
    }

    // Mean squared distance of the vertices, from the old place as it is or moved with the camera.
    float cost(const Step& prev, const Draw& a, const Step& cur, const Draw& b) const {
        const Vec* p = &prev.eye[a.first];
        const Vec* q = &cur.eye[b.first];
        float still = 0, moved = 0;
        for (uint32_t i = 0; i < b.count; ++i) {
            const Vec d = p[i] - q[i];
            still += dot(d, d);
            if (haveCamera && !b.ortho) {
                const Vec e = transform(camera, p[i]) - q[i];
                moved += dot(e, e);
            }
        }
        const float c = haveCamera && !b.ortho ? std::min(still, moved) : still;
        return (a.uv != b.uv ? 16 * c : c) / float(b.count);
    }

    static bool samePlace(const Step& s, const Draw& a, const Draw& b) {
        return std::memcmp(&s.eye[a.first], &s.eye[b.first], a.count * sizeof(Vec)) == 0;
    }

    void matchGroup(const Step& prev, Step& cur, size_t p0, size_t p1, size_t c0, size_t c1) {
        const int np = int(p1 - p0), nc = int(c1 - c0);
        const auto old = [&](int i) -> const Draw& { return prev.draws[prev.order[p0 + i].second]; };
        const auto now = [&](int i) -> Draw& { return cur.draws[cur.order[c0 + i].second]; };
        if (!now(0).usable || !old(0).usable) return;
        // A text whose letters did not change keeps their order. The nearest letter would be wrong if it scrolls.
        if (np == nc && now(0).ortho) {
            bool same = true;
            for (int i = 0; i < nc && same; ++i) same = old(i).uv == now(i).uv;
            if (same) {
                for (int i = 0; i < nc; ++i) now(i).partner = prev.order[p0 + i].second;
                return;
            }
        }
        const int window = std::max(np, nc) <= 2 * kGroupWindow ? 2 * kGroupWindow : kGroupWindow + std::min(std::abs(np - nc), 2 * kGroupWindow);
        for (int i = 0; i < np; ++i) best[p0 + i] = -1, bestCost[p0 + i] = std::numeric_limits<float>::max();
        for (int c = 0; c < nc; ++c) {
            Draw& b = now(c);
            if (!b.usable) continue;
            float least = std::numeric_limits<float>::max();
            // The same place in the order comes first, so it wins if two passes draw the same thing twice.
            for (int k = 0; k <= 2 * window; ++k) {
                const int p = c + (k & 1 ? -(k + 1) / 2 : k / 2);
                if (p < 0 || p >= np || !old(p).usable) continue;
                float v = cost(prev, old(p), cur, b);
                // The pieces of a ribbon follow each other closely: keep their order unless another is much nearer.
                if (p == c && np == nc) v *= 0.25f;
                if (v < least) least = v, b.partner = p;
                if (v < bestCost[p0 + p]) bestCost[p0 + p] = v, best[p0 + p] = c;
            }
        }
        for (int c = 0; c < nc; ++c) {
            Draw& b = now(c);
            if (b.partner < 0) continue;
            const int back = best[p0 + b.partner];
            // Several passes at one place may share a partner, so that they stay together.
            const bool mutual = back == c || (back >= 0 && samePlace(cur, now(back), b));
            b.partner = mutual ? prev.order[p0 + b.partner].second : -1;
        }
    }

    // A pair of runs in the sorted lists for every key that occurs in both steps.
    template <class F>
    static void eachGroup(const Step& prev, const Step& cur, F f) {
        const auto &a = prev.order, &b = cur.order;
        size_t i = 0, j = 0;
        while (i < a.size() && j < b.size()) {
            if (a[i].first != b[j].first) {
                a[i].first < b[j].first ? ++i : ++j;
                continue;
            }
            size_t i1 = i, j1 = j;
            while (i1 < a.size() && a[i1].first == a[i].first) ++i1;
            while (j1 < b.size() && b[j1].first == b[j].first) ++j1;
            f(i, i1, j, j1);
            i = i1, j = j1;
        }
    }

    static bool follows(const Step& s, int i) {
        return i >= 0 && i + 1 < int(s.draws.size()) && s.draws[i].partner >= 0 &&
               s.draws[i + 1].partner == s.draws[i].partner + 1;
    }

    // Two draws that follow each other and are close in both steps: a leg swings, but it did not jump off the body.
    static bool attached(const Step& prev, const Step& cur, int a, int b) {
        if (std::min(a, b) < 0 || std::max(a, b) >= int(cur.draws.size())) return false;
        const Draw &p = cur.draws[a], &q = cur.draws[b];
        if (!follows(cur, std::min(a, b)) || q.path != Path::Blend || p.ortho != q.ortho) return false;
        const float reach = 1.5f * (p.radius + q.radius);
        return length(p.center - q.center) < reach &&
               length(prev.draws[p.partner].center - prev.draws[q.partner].center) < reach;
    }

    // One object is drawn in many pieces that follow each other in both steps. The jump is decided for the whole run.
    void findJumps(const Step& prev, Step& cur) {
        const int n = int(cur.draws.size());
        for (int i = 0; i < n;) {
            if (cur.draws[i].partner < 0) {
                ++i;
                continue;
            }
            Vec low = cur.draws[i].center, high = low, sum, oldSum;
            float screen = 0, weight = 0;
            bool known = true;
            int j = i;
            for (; j < n; ++j) {
                const Draw& d = cur.draws[j];
                if (d.partner < 0) break;
                if (j > i) {
                    const Draw& before = cur.draws[j - 1];
                    const float a = length(d.motion), b = length(before.motion);
                    const bool together = length(d.motion - before.motion) <= 0.5f * std::max(a, b) ||
                                          std::max(a, b) * d.zoom / depth(d) < 0.03f;
                    if (d.partner != before.partner + 1 || d.ortho != before.ortho || !together) break;
                }
                const float w = float(d.count);
                const Vec r{d.radius, d.radius, d.radius}, l = d.center - r, h = d.center + r;
                low = {std::min(low.x, l.x), std::min(low.y, l.y), std::min(low.z, l.z)};
                high = {std::max(high.x, h.x), std::max(high.y, h.y), std::max(high.z, h.z)};
                const Draw& o = prev.draws[d.partner];
                sum = sum + d.motion * w;
                oldSum = oldSum + o.motion * w;
                known = known && o.hasMotion;
                screen += w * length(d.motion) * d.zoom / depth(d);
                weight += w;
            }
            const float moved = length(sum);
            const bool inOrder = follows(cur, i - 1) || follows(cur, j - 1);
            const bool jump = screen > (inOrder ? kJumpScreen : kLoneJump) * weight && moved > weight * 0.5f * length(high - low) &&
                              !(known && length(sum - oldSum) < 0.5f * moved) &&
                              !attached(prev, cur, i, i - 1) && !attached(prev, cur, j - 1, j);
            if (jump) {
                ++jumps;
                for (int k = i; k < j; ++k) cur.draws[k].path = Path::Camera;
            }
            i = j;
        }
    }

    // Turning by more than about 120 degrees in a step, or a mirrored sprite: on the straight way between the vertices
    // the piece would collapse. Up to there it is closer to the real movement than a shift.
    static bool turnsOver(const Step& prev, const Draw& a, const Step& cur, const Draw& b) {
        float change = 0, size = 0;
        const Vec shift = b.center - a.center;
        for (uint32_t i = 0; i < b.count; ++i) {
            const Vec q = cur.eye[b.first + i], d = q - prev.eye[a.first + i] - shift, r = q - b.center;
            change += dot(d, d);
            size += dot(r, r);
        }
        return change > 3 * size;
    }

    void pairLoad(const Step& prev, Step& cur, int now, int old) {
        if (now < 0) return;
        Load& a = cur.loads[now];
        if (old >= 0 && (prev.loads[old].addr != a.addr || prev.loads[old].words != a.words)) old = -1;
        if (old < 0 || (a.old != -1 && a.old != old && !sameValues(prev, a.old, old))) a.old = -2;
        else if (a.old == -1) a.old = old;
    }

    static bool sameValues(const Step& s, int a, int b) {
        return a >= 0 && b >= 0 && s.loads[a].words == s.loads[b].words &&
               std::memcmp(&s.bytes[s.loads[a].offset], &s.bytes[s.loads[b].offset], s.loads[a].words * 4) == 0;
    }

    // Finds the start of every vertex. False if the steps show different scenes.
    bool run(const Step& prev, Step& cur) {
        matched = jumps = 0;
        haveCamera = cut = false;
        single.clear();
        int common = 0;
        eachGroup(prev, cur, [&](size_t p0, size_t p1, size_t c0, size_t c1) {
            common += int(std::min(p1 - p0, c1 - c0));
            const int c = cur.order[c0].second, p = prev.order[p0].second;
            if (p1 - p0 == 1 && c1 - c0 == 1 && cur.draws[c].usable && prev.draws[p].usable) {
                cur.draws[c].partner = p;
                if (!cur.draws[c].ortho) single.push_back({c, p});
            }
        });
        const size_t larger = std::max(prev.draws.size(), cur.draws.size());
        if (larger == 0 || float(common) < kSceneShare * float(larger)) return false;

        findCamera(prev, cur);
        if (best.size() < prev.order.size()) best.resize(prev.order.size()), bestCost.resize(prev.order.size());
        eachGroup(prev, cur, [&](size_t p0, size_t p1, size_t c0, size_t c1) {
            if (p1 - p0 > 1 || c1 - c0 > 1) matchGroup(prev, cur, p0, p1, c0, c1);
        });

        travels.clear();
        for (const auto& [c, p] : single) {
            const Draw& d = cur.draws[c];
            travels.push_back(length(d.center - prev.draws[p].center) * d.zoom / depth(d));
        }
        if (travels.size() >= 8) {
            const auto middle = travels.begin() + std::ptrdiff_t(travels.size() / 2);
            std::nth_element(travels.begin(), middle, travels.end());
            cur.travel = *middle;
            cut = cur.travel > kCutAlways ||
                  (cur.travel > kCutSudden && prev.travel >= 0 && cur.travel > kCutGrowth * prev.travel);
            if (cut) cur.travel = prev.travel;  // the next step is compared with the time before the cut
        }

        for (Draw& d : cur.draws) {
            d.path = d.usable && haveCamera && !cut && !d.ortho ? Path::Camera : Path::Hold;
            if (d.partner < 0) continue;
            if (cut && !d.ortho) {
                d.partner = -1;
                continue;
            }
            d.path = Path::Blend;
            const Vec old = prev.draws[d.partner].center;
            d.motion = d.center - old;
            if (haveCamera && !d.ortho) {
                const Vec m = d.center - transform(camera, old);
                if (dot(m, m) < dot(d.motion, d.motion)) d.motion = m;
            }
            d.hasMotion = true;
            ++matched;
        }
        findJumps(prev, cur);

        from.resize(cur.eye.size());
        for (Draw& d : cur.draws) {
            if (!d.usable) continue;
            if (d.path == Path::Camera && !haveCamera) d.path = Path::Hold;
            if (d.path == Path::Blend && turnsOver(prev, prev.draws[d.partner], cur, d)) d.path = Path::Slide;
            const Vec* now = &cur.eye[d.first];
            Vec* out = &from[d.first];
            switch (d.path) {
            case Path::Hold:
                break;
            case Path::Blend:
                std::copy_n(&prev.eye[prev.draws[d.partner].first], d.count, out);
                break;
            case Path::Camera:
                for (uint32_t i = 0; i < d.count; ++i) out[i] = transform(cameraInverse, now[i]);
                break;
            case Path::Slide: {
                const Vec shift = prev.draws[d.partner].center - d.center;
                for (uint32_t i = 0; i < d.count; ++i) out[i] = now[i] + shift;
                break;
            }
            }
            if (d.path != Path::Blend && d.path != Path::Slide) continue;
            const Draw& o = prev.draws[d.partner];
            pairLoad(prev, cur, d.projection, o.projection);
            if (d.useCount != o.useCount) continue;
            for (int i = 0; i < d.useCount; ++i) pairLoad(prev, cur, cur.uses[d.uses + i], prev.uses[o.uses + i]);
        }
        return true;
    }
};

// ---- Blending ----

void blendLoad(const Step& prev, const Step& cur, const Load& now, float t, uint8_t* out) {
    if (now.old < 0) return;
    const uint8_t* a = &prev.bytes[prev.loads[now.old].offset];
    const uint8_t* b = &cur.bytes[now.offset];
    if (std::memcmp(a, b, now.words * 4) == 0) return;
    const bool projection = now.addr >= kProjectionAddr;
    float shift[256];
    for (uint32_t i = 0; i < now.words; ++i) {
        const float v = getFloat(a + 4 * i), w = getFloat(b + 4 * i);
        float d = v - w;
        if (projection) {
            // A zoom is slow; a larger change is another lens.
            if (!(std::fabs(d) <= 0.2f * std::fabs(w) + 0.05f)) return;
        } else if ((now.addr + i) % 4 == 3) {
            // A texture repeats after 1, so an offset that wraps goes on in the same direction. A large step is
            // an animation that changes the picture, not a scroll.
            d -= std::round(d);
            if (!(std::fabs(d) < 0.2f)) return;
        } else if (!(std::fabs(d) < 0.5f * std::max(1.0f, std::fabs(w)))) {
            return;
        }
        shift[i] = d;
    }
    for (uint32_t i = 0; i < now.words; ++i)
        if (shift[i] != 0) putFloat(out + now.offset + 4 * i, getFloat(b + 4 * i) + shift[i] * (1 - t));
}

void blend(const Step& prev, const Step& cur, const std::vector<Vec>& from, float t, uint8_t* out) {
    Mat inverse{};
    int inverseOf = -1;
    bool identity = false, solvable = false;
    for (const Draw& d : cur.draws) {
        if (!d.usable || d.path == Path::Hold) continue;
        if (d.matrix != inverseOf) {
            inverseOf = d.matrix;
            identity = cur.matrices[d.matrix] == kIdentity;
            solvable = identity || invert(cur.matrices[d.matrix], inverse);
        }
        if (!solvable) continue;
        uint8_t* p = out + d.pos;
        for (uint32_t i = 0; i < d.count; ++i, p += d.stride) {
            const Vec a = from[d.first + i], b = cur.eye[d.first + i];
            if (a.x == b.x && a.y == b.y && a.z == b.z) continue;
            Vec v = b + (a - b) * (1 - t);
            // The matrix in the stream is the one of this step: write the position that it takes to v.
            if (!identity) v = transform(inverse, v);
            putFloat(p, v.x);
            putFloat(p + 4, v.y);
            putFloat(p + 8, v.z);
        }
    }
    for (const Load& l : cur.loads) blendLoad(prev, cur, l, t, out);
}

// ---- The steps ----

struct Settings {
    int log = 0, show = 0;
    bool same = false;
    Settings() {
        if (const char* v = std::getenv("SOA_INTERP_LOG")) log = std::atoi(v);
        if (const char* v = std::getenv("SOA_INTERP_SHOW")) show = std::atoi(v);
        if (const char* v = std::getenv("SOA_INTERP_TEST")) same = std::strcmp(v, "same") == 0;
    }
};

const Settings settings;
Decoder decoder;
Matcher matcher;
Step steps[3];
Step* recorded = &steps[0];  // written by the worker
Step* current = &steps[1];   // complete, on its way to the screen
Step* previous = &steps[2];
std::vector<uint8_t> blended;
std::atomic<bool> recording{false};
int wanted = 1, pictures = 1, shown = 1;
bool forced = false;
bool matchedStep = false, blendedReady = false;

struct Statistics {
    int steps = 0, added = 0, scenes = 0, cuts = 0, bad = 0;
    int64_t draws = 0, blend = 0, follow = 0, hold = 0, jumps = 0;
    double ms = 0, worst = 0;
} stats;
double stepMs = 0;

double now() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void replay(const std::vector<uint8_t>& bytes) {
    // While recording, the worker only writes to the next recording. Otherwise it may still be drawing.
    if (!recording.load(std::memory_order_relaxed)) GXDrawDone();
    size_t at = 0;
    while (at < bytes.size()) {
        const auto r = __real__ZN6aurora2gx4fifo7processEPKhj(bytes.data() + at, uint32_t(bytes.size() - at));
        if (r.bytesProcessed == 0) break;
        at += r.bytesProcessed;
    }
}

void count(bool scene) {
    int paths[4] = {};
    if (matchedStep)
        for (const Draw& d : current->draws) ++paths[int(d.path)];
    const int blends = paths[int(Path::Blend)] + paths[int(Path::Slide)];
    ++stats.steps;
    stats.added += shown - 1;
    stats.scenes += scene;
    stats.bad += !current->good;
    stats.cuts += matchedStep && matcher.cut;
    stats.draws += int64_t(current->draws.size());
    stats.blend += blends;
    stats.follow += paths[int(Path::Camera)];
    stats.hold += paths[int(Path::Hold)];
    stats.jumps += matchedStep ? matcher.jumps : 0;
    if (settings.log >= 2)
        std::fprintf(stderr, "soa: interp step %zu bytes, %zu draws: %d blended, %d with the camera, %d held, %d jumps%s%s%s, %.2f ms\n",
                     current->bytes.size(), current->draws.size(), blends, paths[int(Path::Camera)],
                     paths[int(Path::Hold)], matchedStep ? matcher.jumps : 0, matchedStep && matcher.cut ? ", cut" : "",
                     scene ? ", new scene" : "", current->good ? "" : ", damaged", stepMs);
}

void finishStatistics() {
    stats.ms += stepMs;
    stats.worst = std::max(stats.worst, stepMs);
    if (stats.steps < 300) return;
    const double all = double(std::max<int64_t>(stats.draws, 1)) / 100;
    std::fprintf(stderr,
                 "soa: interp %d steps, %d frames added; of %lld draws %.1f%% blended, %.1f%% with the camera, "
                 "%.1f%% held; %lld jumps, %d cuts, %d new scenes, %d damaged; %.2f ms per step, at most %.2f\n",
                 stats.steps, stats.added, static_cast<long long>(stats.draws), double(stats.blend) / all,
                 double(stats.follow) / all, double(stats.hold) / all, static_cast<long long>(stats.jumps), stats.cuts,
                 stats.scenes, stats.bad, stats.ms / stats.steps, stats.worst);
    stats = {};
}

}  // namespace

SoaProcessResult __wrap__ZN6aurora2gx4fifo7processEPKhj(const uint8_t* data, uint32_t size) {
    if (!recording.load(std::memory_order_acquire)) {
        const auto r = __real__ZN6aurora2gx4fifo7processEPKhj(data, size);
        decoder.run(data, std::min(r.bytesProcessed, size), nullptr);
        return r;
    }
    Step& s = *recorded;
    const size_t at = s.bytes.size();
    s.bytes.insert(s.bytes.end(), data, data + size);
    // Offsets are 32 bits; a step of 4 GB is not a real one.
    if (s.bytes.size() > std::numeric_limits<uint32_t>::max()) s.good = false;
    if (!decoder.run(s.bytes.data() + at, size, s.good ? &s : nullptr)) s.good = false;
    return {size, false};
}

void soa_interp_set_pictures(int n) { wanted = std::clamp(n, 1, 4); }

int soa_interp_recording(void) { return recording.load(std::memory_order_relaxed); }

void soa_interp_force_record(int on) { forced = on != 0; }

int soa_interp_frame_end(void) {
    const bool was = recording.load(std::memory_order_relaxed), next = wanted > 1 || forced;
    // A step that was closed but never shown cannot be the start of the next one.
    if (current->valid || !was) previous->valid = false;
    current->valid = false;
    if (was || next) GXDrawDone();
    if (was) std::swap(recorded, current);
    const int n = std::exchange(pictures, wanted);
    if (next) {
        recorded->clear();
        decoder.beginStep();
    }
    recording.store(next, std::memory_order_release);
    if (!was) return shown = 0;

    const double start = now();
    current->valid = true;
    matchedStep = blendedReady = false;
    shown = 1;
    bool scene = false;
    if (current->good) {
        for (int i = 0; i < int(current->draws.size()); ++i) current->order.push_back({current->draws[i].key, i});
        std::sort(current->order.begin(), current->order.end());
    }
    if (n > 1 && previous->valid) {
        if (current->good && previous->good) {
            matchedStep = matcher.run(*previous, *current);
            scene = !matchedStep;
        }
        if (matchedStep || settings.same) shown = n;
    }
    stepMs = now() - start;
    if (settings.log) count(scene);
    return shown;
}

void soa_interp_draw(int k) {
    if (!current->valid || k < 1 || k > shown) return;
    const bool last = k == shown;
    if (last && settings.show > 0) k = std::min(settings.show, shown - 1);
    if (k > 0 && k < shown && matchedStep && !settings.same) {
        const double start = now();
        // Every added frame changes the same places, so one copy is enough.
        if (!blendedReady) blended = current->bytes;
        blendedReady = true;
        blend(*previous, *current, matcher.from, float(k) / float(shown), blended.data());
        stepMs += now() - start;
        replay(blended);
    } else {
        replay(current->bytes);
    }
    if (!last) return;
    if (settings.log) finishStatistics();
    std::swap(previous, current);
    current->valid = false;
}

void soa_interp_skip(void) { current->valid = previous->valid = false; }

int soa_interp_have_last(void) { return previous->valid; }

void soa_interp_replay_last(void) {
    if (previous->valid) replay(previous->bytes);
}
