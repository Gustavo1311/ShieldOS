// Véu: PNG, JPEG and GIF decoders. Every read is bounds-checked: these files come from strangers.
#include "image.h"
#include "svg.h"

#include <zlib.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace web {

namespace {

bool fail(std::string *err, const char *why) {
    if (err) *err = why;
    return false;
}

uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

bool size_ok(long w, long h) { return w > 0 && h > 0 && w <= MAX_IMAGE_SIDE && h <= MAX_IMAGE_SIDE && w * h <= MAX_IMAGE_PIXELS; }

// ---------------- PNG ----------------

int paeth(int a, int b, int c) {
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    if (pa <= pb && pa <= pc) return a;
    return pb <= pc ? b : c;
}

bool unfilter(uint8_t *data, size_t rows, size_t stride, size_t bpp) {
    std::vector<uint8_t> prev(stride, 0);
    for (size_t y = 0; y < rows; y++) {
        uint8_t *line = data + y * (stride + 1);
        uint8_t f = line[0];
        uint8_t *cur = line + 1;
        for (size_t x = 0; x < stride; x++) {
            int a = x >= bpp ? cur[x - bpp] : 0, b = prev[x], c = x >= bpp ? prev[x - bpp] : 0, v;
            switch (f) {
                case 0: v = cur[x]; break;
                case 1: v = cur[x] + a; break;
                case 2: v = cur[x] + b; break;
                case 3: v = cur[x] + ((a + b) >> 1); break;
                case 4: v = cur[x] + paeth(a, b, c); break;
                default: return false;
            }
            cur[x] = (uint8_t)v;
        }
        memcpy(prev.data(), cur, stride);
    }
    return true;
}

}  // namespace

bool decode_png(const std::string &s, Image &out, std::string *err) {
    const uint8_t *d = (const uint8_t *)s.data();
    size_t n = s.size();
    static const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (n < 8 || memcmp(d, sig, 8) != 0) return fail(err, "not png");
    uint32_t w = 0, h = 0;
    int depth = 0, type = 0, interlace = 0;
    std::vector<uint8_t> idat, palette, trns;
    bool header = false, end = false;
    for (size_t p = 8; p + 12 <= n && !end;) {
        uint32_t len = be32(d + p);
        if (len > n - p - 12) return fail(err, "truncated chunk");
        const uint8_t *type_p = d + p + 4, *body = d + p + 8;
        uint32_t crc = (uint32_t)crc32(0, type_p, len + 4);
        if (crc != be32(body + len)) return fail(err, "bad crc");
        if (!memcmp(type_p, "IHDR", 4)) {
            if (len < 13) return fail(err, "bad header");
            w = be32(body), h = be32(body + 4), depth = body[8], type = body[9], interlace = body[12];
            if (!size_ok(w, h)) return fail(err, "too large");
            bool ok = (type == 0 && (depth == 1 || depth == 2 || depth == 4 || depth == 8 || depth == 16)) || (type == 3 && depth <= 8 && depth && !(depth & (depth - 1))) ||
                      ((type == 2 || type == 4 || type == 6) && (depth == 8 || depth == 16));
            if (!ok || body[10] != 0 || body[11] != 0 || interlace > 1) return fail(err, "unsupported png");
            header = true;
        } else if (!memcmp(type_p, "PLTE", 4)) {
            palette.assign(body, body + len);
        } else if (!memcmp(type_p, "tRNS", 4)) {
            trns.assign(body, body + len);
        } else if (!memcmp(type_p, "IDAT", 4)) {
            if (idat.size() + len > (64u << 20)) return fail(err, "too large");
            idat.insert(idat.end(), body, body + len);
        } else if (!memcmp(type_p, "IEND", 4)) end = true;
        else if (!(type_p[0] & 0x20)) return fail(err, "unknown critical chunk");
        p += 12 + len;
    }
    if (!header || idat.empty()) return fail(err, "no image data");
    int channels = type == 0 ? 1 : type == 2 ? 3 : type == 3 ? 1 : type == 4 ? 2 : 4;
    size_t bits = (size_t)channels * (size_t)depth, bpp = std::max<size_t>(1, bits / 8);
    // the passes of Adam7, or one pass with everything
    static const int ax[7] = {0, 4, 0, 2, 0, 1, 0}, ay[7] = {0, 0, 4, 0, 2, 0, 1}, dx[7] = {8, 8, 4, 4, 2, 2, 1}, dy[7] = {8, 8, 8, 4, 4, 2, 2};
    int passes = interlace ? 7 : 1;
    size_t total = 0;
    size_t pw[7], ph[7];
    for (int k = 0; k < passes; k++) {
        pw[k] = interlace ? (w + (uint32_t)dx[k] - 1 - (uint32_t)ax[k]) / (uint32_t)dx[k] : w;
        ph[k] = interlace ? (h + (uint32_t)dy[k] - 1 - (uint32_t)ay[k]) / (uint32_t)dy[k] : h;
        if (w <= (uint32_t)ax[k]) pw[k] = 0;
        if (h <= (uint32_t)ay[k]) ph[k] = 0;
        if (pw[k] && ph[k]) total += ph[k] * (1 + (pw[k] * bits + 7) / 8);
    }
    std::vector<uint8_t> raw(total);
    z_stream z;
    memset(&z, 0, sizeof z);
    if (inflateInit(&z) != Z_OK) return fail(err, "zlib");
    z.next_in = idat.data();
    z.avail_in = (uInt)idat.size();
    z.next_out = raw.data();
    z.avail_out = (uInt)raw.size();
    int zr = inflate(&z, Z_FINISH);
    size_t got = raw.size() - z.avail_out;
    inflateEnd(&z);
    if ((zr != Z_STREAM_END && zr != Z_BUF_ERROR && zr != Z_OK) || got < total) return fail(err, "broken image data");
    out.w = (int)w;
    out.h = (int)h;
    out.rgba.assign((size_t)w * h * 4, 0);
    size_t at = 0;
    for (int k = 0; k < passes; k++) {
        if (!pw[k] || !ph[k]) continue;
        size_t stride = (pw[k] * bits + 7) / 8;
        uint8_t *pd = raw.data() + at;
        if (!unfilter(pd, ph[k], stride, bpp)) return fail(err, "bad filter");
        at += ph[k] * (stride + 1);
        for (size_t y = 0; y < ph[k]; y++) {
            const uint8_t *row = pd + y * (stride + 1) + 1;
            for (size_t x = 0; x < pw[k]; x++) {
                size_t ox = interlace ? (size_t)ax[k] + x * (size_t)dx[k] : x, oy = interlace ? (size_t)ay[k] + y * (size_t)dy[k] : y;
                uint8_t *o = &out.rgba[(oy * w + ox) * 4];
                auto sample = [&](size_t idx) -> int {  // channel value idx of this pixel, scaled to 8 bits
                    if (depth == 8) return row[x * (size_t)channels + idx];
                    if (depth == 16) return row[(x * (size_t)channels + idx) * 2];
                    size_t bit = (x * (size_t)channels + idx) * (size_t)depth;
                    int v = (row[bit / 8] >> (8 - depth - (int)(bit % 8))) & ((1 << depth) - 1);
                    return type == 3 ? v : v * 255 / ((1 << depth) - 1);
                };
                auto raw16 = [&](size_t idx) -> int {
                    if (depth == 16) return row[(x * (size_t)channels + idx) * 2] << 8 | row[(x * (size_t)channels + idx) * 2 + 1];
                    size_t bit = (x * (size_t)channels + idx) * (size_t)depth;
                    if (depth == 8) return row[x * (size_t)channels + idx];
                    return (row[bit / 8] >> (8 - depth - (int)(bit % 8))) & ((1 << depth) - 1);
                };
                switch (type) {
                    case 0: {
                        int g = sample(0);
                        o[0] = o[1] = o[2] = (uint8_t)g;
                        o[3] = 255;
                        if (trns.size() >= 2 && raw16(0) == be16(trns.data())) o[3] = 0;
                        break;
                    }
                    case 2:
                        o[0] = (uint8_t)sample(0), o[1] = (uint8_t)sample(1), o[2] = (uint8_t)sample(2), o[3] = 255;
                        if (trns.size() >= 6 && raw16(0) == be16(trns.data()) && raw16(1) == be16(trns.data() + 2) && raw16(2) == be16(trns.data() + 4)) o[3] = 0;
                        break;
                    case 3: {
                        size_t i = (size_t)sample(0);
                        if (i * 3 + 2 < palette.size()) o[0] = palette[i * 3], o[1] = palette[i * 3 + 1], o[2] = palette[i * 3 + 2];
                        o[3] = i < trns.size() ? trns[i] : 255;
                        break;
                    }
                    case 4: o[0] = o[1] = o[2] = (uint8_t)sample(0), o[3] = (uint8_t)sample(1); break;
                    case 6: o[0] = (uint8_t)sample(0), o[1] = (uint8_t)sample(1), o[2] = (uint8_t)sample(2), o[3] = (uint8_t)sample(3); break;
                }
            }
        }
    }
    return true;
}

// ---------------- JPEG ----------------

namespace {

const uint8_t ZZ[64 + 16] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13,
                             6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31,
                             39, 46, 53, 60, 61, 54, 47, 55, 62, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63};

struct Huff {
    uint8_t fast[512];  // 9-bit lookup: index into values, 255 when longer
    uint16_t code[256];
    uint8_t size[256], values[256];
    int maxcode[18], delta[17];
    bool ok = false;
};

bool build_huff(Huff &h, const uint8_t *counts, const uint8_t *vals, int nvals) {
    int k = 0, code = 0;
    for (int i = 0; i < 16; i++)
        for (int j = 0; j < counts[i]; j++) {
            if (k >= 256) return false;
            h.size[k++] = (uint8_t)(i + 1);
        }
    if (k != nvals) return false;
    memcpy(h.values, vals, (size_t)nvals);
    memset(h.fast, 255, sizeof h.fast);
    k = 0;
    for (int j = 1; j <= 16; j++) {
        h.delta[j] = k - code;
        if (k < nvals && h.size[k] == j) {
            while (k < nvals && h.size[k] == j) h.code[k++] = (uint16_t)code++;
            if (code - 1 >= (1 << j)) return false;
        }
        h.maxcode[j] = code << (16 - j);
        code <<= 1;
    }
    h.maxcode[17] = 0x7fffffff;
    for (int i = 0; i < nvals; i++) {
        int s = h.size[i];
        if (s <= 9) {
            int c = h.code[i] << (9 - s), m = 1 << (9 - s);
            for (int j = 0; j < m; j++) h.fast[c + j] = (uint8_t)i;
        }
    }
    h.ok = true;
    return true;
}

struct Comp {
    int id = 0, h = 1, v = 1, tq = 0, td = 0, ta = 0;
    int bw = 0, bh = 0;  // blocks, padded to whole MCUs
    int cw = 0, ch = 0;  // blocks really covered by the picture
    std::vector<int16_t> coef;
    int pred = 0;
};

class Jpeg {
public:
    Jpeg(const std::string &s) : d((const uint8_t *)s.data()), n(s.size()) {}

    bool run(Image &out, std::string *err) {
        if (n < 4 || d[0] != 0xFF || d[1] != 0xD8) return fail(err, "not jpeg");
        pos = 2;
        bool frame = false;
        for (;;) {
            // next marker
            while (pos < n && d[pos] != 0xFF) pos++;
            while (pos < n && d[pos] == 0xFF) pos++;
            if (pos >= n) break;
            uint8_t m = d[pos++];
            if (m == 0xD9) break;
            if (m == 0xD8 || (m >= 0xD0 && m <= 0xD7) || m == 0x01) continue;
            if (pos + 2 > n) return fail(err, "truncated");
            size_t len = be16(d + pos);
            if (len < 2 || pos + len > n) return fail(err, "truncated segment");
            const uint8_t *p = d + pos + 2;
            size_t L = len - 2;
            pos += len;
            if (m == 0xDB) {
                for (size_t i = 0; i < L;) {
                    int pq = p[i] >> 4, t = p[i] & 15;
                    i++;
                    if (t > 3 || i + (pq ? 128u : 64u) > L) return fail(err, "bad quant table");
                    for (int k = 0; k < 64; k++) q[t][ZZ[k]] = (uint16_t)(pq ? be16(p + i + k * 2) : p[i + (size_t)k]);
                    i += pq ? 128 : 64;
                }
            } else if (m == 0xC4) {
                for (size_t i = 0; i < L;) {
                    if (i + 17 > L) return fail(err, "bad huffman table");
                    int tc = p[i] >> 4, th = p[i] & 15;
                    int total = 0;
                    for (int k = 0; k < 16; k++) total += p[i + 1 + (size_t)k];
                    if (tc > 1 || th > 3 || total > 256 || i + 17 + (size_t)total > L) return fail(err, "bad huffman table");
                    if (!build_huff(tc ? ac[th] : dc[th], p + i + 1, p + i + 17, total)) return fail(err, "bad huffman table");
                    i += 17 + (size_t)total;
                }
            } else if (m == 0xC0 || m == 0xC1 || m == 0xC2) {
                if (L < 6 || frame) return fail(err, "bad frame");
                progressive = m == 0xC2;
                if (p[0] != 8) return fail(err, "12-bit jpeg");
                H = be16(p + 1), W = be16(p + 3);
                int nc = p[5];
                if (!size_ok(W, H) || (nc != 1 && nc != 3 && nc != 4) || L < 6 + (size_t)nc * 3) return fail(err, "unsupported jpeg");
                for (int k = 0; k < nc; k++) {
                    Comp c;
                    c.id = p[6 + k * 3];
                    c.h = p[7 + k * 3] >> 4;
                    c.v = p[7 + k * 3] & 15;
                    c.tq = p[8 + k * 3] & 3;
                    if (c.h < 1 || c.h > 4 || c.v < 1 || c.v > 4) return fail(err, "bad sampling");
                    comps.push_back(c);
                }
                for (auto &c : comps) hmax = std::max(hmax, c.h), vmax = std::max(vmax, c.v);
                mcux = (W + 8 * hmax - 1) / (8 * hmax);
                mcuy = (H + 8 * vmax - 1) / (8 * vmax);
                for (auto &c : comps) {
                    c.bw = mcux * c.h;
                    c.bh = mcuy * c.v;
                    c.cw = ((W * c.h + hmax - 1) / hmax + 7) / 8;
                    c.ch = ((H * c.v + vmax - 1) / vmax + 7) / 8;
                    c.coef.assign((size_t)c.bw * (size_t)c.bh * 64, 0);
                }
                frame = true;
            } else if (m >= 0xC3 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
                return fail(err, "unsupported jpeg coding");
            } else if (m == 0xDD) {
                if (L < 2) return fail(err, "bad restart");
                restart = be16(p);
            } else if (m == 0xEE) {
                if (L >= 12 && !memcmp(p, "Adobe", 5)) adobe = p[11];
            } else if (m == 0xDA) {
                if (!frame) return fail(err, "scan before frame");
                if (!scan(p, L, err)) return false;
            }
        }
        if (!frame) return fail(err, "no frame");
        return finish(out);
    }

private:
    const uint8_t *d;
    size_t n, pos = 0;
    uint16_t q[4][64] = {};
    Huff dc[4], ac[4];
    std::vector<Comp> comps;
    int W = 0, H = 0, hmax = 1, vmax = 1, mcux = 0, mcuy = 0, restart = 0, adobe = -1;
    bool progressive = false;
    // bit reader
    uint32_t bits = 0;
    int nbits = 0;
    bool marker = false;
    int eobrun = 0;

    void fill() {
        while (nbits <= 24) {
            uint32_t b = 0;
            if (!marker && pos < n) {
                b = d[pos];
                if (b == 0xFF) {
                    uint8_t next = pos + 1 < n ? d[pos + 1] : 0;
                    if (next == 0) pos += 2;
                    else {
                        marker = true;  // stops here; zeros from now on
                        b = 0;
                    }
                } else pos++;
            }
            bits |= b << (24 - nbits);
            nbits += 8;
        }
    }
    int get(int k) {
        if (k == 0) return 0;
        fill();
        int v = (int)(bits >> (32 - k));
        bits <<= k;
        nbits -= k;
        return v;
    }
    int bit() { return get(1); }
    int extend(int v, int s) { return s == 0 ? 0 : (v < (1 << (s - 1)) ? v - (1 << s) + 1 : v); }
    int decode(const Huff &h) {
        fill();
        int i = h.fast[bits >> 23];
        if (i != 255) {
            int s = h.size[i];
            bits <<= s;
            nbits -= s;
            return h.values[i];
        }
        uint32_t t = bits >> 16;
        int k = 10;
        while (k <= 16 && (int)t >= h.maxcode[k]) k++;
        if (k > 16) return -1;
        int c = (int)(bits >> (32 - k));
        int idx = c + h.delta[k];
        bits <<= k;
        nbits -= k;
        if (idx < 0 || idx > 255) return -1;
        return h.values[idx];
    }
    void reset_bits() {
        bits = 0;
        nbits = 0;
        marker = false;
        eobrun = 0;
        for (auto &c : comps) c.pred = 0;
    }
    bool next_restart() {
        // after the data of an interval comes RSTn
        while (pos < n && !(d[pos] == 0xFF && pos + 1 < n && d[pos + 1] >= 0xD0 && d[pos + 1] <= 0xD7)) pos++;
        if (pos < n) pos += 2;
        reset_bits();
        return true;
    }

    bool block(Comp &c, int16_t *b, int ss, int se, int ah, int al) {
        if (!progressive) {
            const Huff &hd = dc[c.td], &ha = ac[c.ta];
            if (!hd.ok || !ha.ok) return false;
            int t = decode(hd);
            if (t < 0 || t > 16) return false;
            int diff = t ? extend(get(t), t) : 0;
            c.pred += diff;
            b[0] = (int16_t)c.pred;
            for (int k = 1; k < 64;) {
                int rs = decode(ha);
                if (rs < 0) return false;
                int r = rs >> 4, s = rs & 15;
                if (s == 0) {
                    if (r != 15) break;
                    k += 16;
                    continue;
                }
                k += r;
                if (k > 63) return false;
                b[ZZ[k]] = (int16_t)extend(get(s), s);
                k++;
            }
            return true;
        }
        if (ss == 0) {  // DC
            if (ah == 0) {
                const Huff &hd = dc[c.td];
                if (!hd.ok) return false;
                int t = decode(hd);
                if (t < 0 || t > 16) return false;
                c.pred += t ? extend(get(t), t) : 0;
                b[0] = (int16_t)(c.pred * (1 << al));
            } else if (bit()) b[0] = (int16_t)(b[0] | (1 << al));
            return true;
        }
        const Huff &ha = ac[c.ta];
        if (!ha.ok) return false;
        if (ah == 0) {
            if (eobrun > 0) {
                eobrun--;
                return true;
            }
            for (int k = ss; k <= se; k++) {
                int rs = decode(ha);
                if (rs < 0) return false;
                int r = rs >> 4, s = rs & 15;
                if (s) {
                    k += r;
                    if (k > 63) return false;
                    b[ZZ[k]] = (int16_t)(extend(get(s), s) * (1 << al));
                } else {
                    if (r < 15) {
                        eobrun = (1 << r) - 1;
                        if (r) eobrun += get(r);
                        break;
                    }
                    k += 15;
                }
            }
            return true;
        }
        // refinement of AC coefficients
        int p1 = 1 << al, m1 = -1 * (1 << al);
        int k = ss;
        if (eobrun == 0) {
            for (; k <= se; k++) {
                int rs = decode(ha);
                if (rs < 0) return false;
                int r = rs >> 4, s = rs & 15;
                if (s) {
                    s = bit() ? p1 : m1;
                } else if (r != 15) {
                    eobrun = 1 << r;
                    if (r) eobrun += get(r);
                    break;
                }
                do {
                    int16_t *z = &b[ZZ[k]];
                    if (*z != 0) {
                        if (bit() && (*z & p1) == 0) *z = (int16_t)(*z >= 0 ? *z + p1 : *z + m1);
                    } else {
                        if (--r < 0) break;
                    }
                    k++;
                } while (k <= se);
                if (s && k <= 63) b[ZZ[k]] = (int16_t)s;
            }
        }
        if (eobrun > 0) {
            for (; k <= se; k++) {
                int16_t *z = &b[ZZ[k]];
                if (*z != 0 && bit() && (*z & p1) == 0) *z = (int16_t)(*z >= 0 ? *z + p1 : *z + m1);
            }
            eobrun--;
        }
        return true;
    }

    bool scan(const uint8_t *p, size_t L, std::string *err) {
        if (L < 1) return fail(err, "bad scan");
        int ns = p[0];
        if (ns < 1 || ns > 4 || L < 4 + (size_t)ns * 2) return fail(err, "bad scan");
        std::vector<Comp *> sc;
        for (int k = 0; k < ns; k++) {
            int id = p[1 + k * 2];
            Comp *c = nullptr;
            for (auto &x : comps)
                if (x.id == id) c = &x;
            if (!c) return fail(err, "bad scan component");
            c->td = (p[2 + k * 2] >> 4) & 3;
            c->ta = p[2 + k * 2] & 3;
            sc.push_back(c);
        }
        int ss = p[1 + ns * 2], se = p[2 + ns * 2], ah = p[3 + ns * 2] >> 4, al = p[3 + ns * 2] & 15;
        if (progressive) {
            if (ss > se || se > 63 || al > 13 || (ss == 0 && se != 0) || (ss > 0 && ns != 1)) return fail(err, "bad progressive scan");
        } else ss = 0, se = 63, ah = al = 0;
        reset_bits();
        int count = 0;
        if (ns == 1) {
            // one component: its own blocks, one per "MCU"
            Comp &c = *sc[0];
            for (int by = 0; by < c.ch; by++)
                for (int bx = 0; bx < c.cw; bx++) {
                    if (restart && count && count % restart == 0) next_restart();
                    if (!block(c, &c.coef[((size_t)by * (size_t)c.bw + (size_t)bx) * 64], ss, se, ah, al)) return fail(err, "broken scan");
                    count++;
                }
        } else {
            for (int my = 0; my < mcuy; my++)
                for (int mx = 0; mx < mcux; mx++) {
                    if (restart && count && count % restart == 0) next_restart();
                    for (Comp *c : sc)
                        for (int v = 0; v < c->v; v++)
                            for (int h = 0; h < c->h; h++) {
                                size_t bx = (size_t)(mx * c->h + h), by = (size_t)(my * c->v + v);
                                if (!block(*c, &c->coef[(by * (size_t)c->bw + bx) * 64], ss, se, ah, al)) return fail(err, "broken scan");
                            }
                    count++;
                }
        }
        // continue after the data: the reader may have stopped at a marker
        while (pos < n && !(d[pos] == 0xFF && pos + 1 < n && d[pos + 1] != 0 && !(d[pos + 1] >= 0xD0 && d[pos + 1] <= 0xD7))) pos++;
        return true;
    }

    static void idct(const int16_t *in, const uint16_t *qt, uint8_t *out, int stride) {
        static float cosv[8][8];
        static bool ready = false;
        if (!ready) {
            for (int x = 0; x < 8; x++)
                for (int u = 0; u < 8; u++) cosv[x][u] = (u == 0 ? 0.70710678f : 1.f) * std::cos((2 * x + 1) * u * 3.14159265f / 16);
            ready = true;
        }
        float tmp[64], c[64];
        for (int i = 0; i < 64; i++) c[i] = (float)in[i] * (float)qt[i];
        for (int y = 0; y < 8; y++)  // rows
            for (int x = 0; x < 8; x++) {
                float s = 0;
                for (int u = 0; u < 8; u++) s += cosv[x][u] * c[y * 8 + u];
                tmp[y * 8 + x] = s / 2;
            }
        for (int x = 0; x < 8; x++)
            for (int y = 0; y < 8; y++) {
                float s = 0;
                for (int v = 0; v < 8; v++) s += cosv[y][v] * tmp[v * 8 + x];
                int val = (int)std::lround(s / 2 + 128);
                out[y * stride + x] = (uint8_t)std::max(0, std::min(255, val));
            }
    }

    bool finish(Image &out) {
        std::vector<std::vector<uint8_t>> planes;
        for (auto &c : comps) {
            int pw = c.bw * 8;
            std::vector<uint8_t> pl((size_t)pw * (size_t)c.bh * 8);
            for (int by = 0; by < c.bh; by++)
                for (int bx = 0; bx < c.bw; bx++) idct(&c.coef[((size_t)by * (size_t)c.bw + (size_t)bx) * 64], q[c.tq], &pl[((size_t)by * 8 * (size_t)pw) + (size_t)bx * 8], pw);
            planes.push_back(std::move(pl));
            std::vector<int16_t>().swap(c.coef);
        }
        out.w = W;
        out.h = H;
        out.rgba.assign((size_t)W * (size_t)H * 4, 255);
        bool transform = comps.size() == 3 ? adobe != 0 : comps.size() == 4 && adobe == 2;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                int v[4] = {0, 0, 0, 0};
                for (size_t k = 0; k < comps.size(); k++) {
                    const Comp &c = comps[k];
                    size_t stride = (size_t)c.bw * 8;
                    if (c.h == hmax && c.v == vmax) {
                        v[k] = planes[k][(size_t)y * stride + (size_t)x];
                        continue;
                    }
                    // smaller color planes: linear between the centers of their samples
                    float fx = ((float)x + 0.5f) * (float)c.h / (float)hmax - 0.5f, fy = ((float)y + 0.5f) * (float)c.v / (float)vmax - 0.5f;
                    int maxx = (W * c.h + hmax - 1) / hmax - 1, maxy = (H * c.v + vmax - 1) / vmax - 1;
                    fx = std::max(0.f, std::min(fx, (float)maxx));
                    fy = std::max(0.f, std::min(fy, (float)maxy));
                    int x0 = (int)fx, y0 = (int)fy, x1 = std::min(x0 + 1, maxx), y1 = std::min(y0 + 1, maxy);
                    float ax = fx - (float)x0, ay = fy - (float)y0;
                    const uint8_t *pl = planes[k].data();
                    float top = pl[(size_t)y0 * stride + (size_t)x0] * (1 - ax) + pl[(size_t)y0 * stride + (size_t)x1] * ax;
                    float bot = pl[(size_t)y1 * stride + (size_t)x0] * (1 - ax) + pl[(size_t)y1 * stride + (size_t)x1] * ax;
                    v[k] = (int)(top * (1 - ay) + bot * ay + 0.5f);
                }
                uint8_t *o = &out.rgba[((size_t)y * (size_t)W + (size_t)x) * 4];
                auto cl = [](float f) { return (uint8_t)std::max(0.f, std::min(255.f, f + 0.5f)); };
                if (comps.size() == 1) o[0] = o[1] = o[2] = (uint8_t)v[0];
                else {
                    float r = (float)v[0], g = (float)v[1], b = (float)v[2];
                    if (transform) {
                        float Y = (float)v[0], cb = (float)v[1] - 128, cr = (float)v[2] - 128;
                        r = Y + 1.402f * cr;
                        g = Y - 0.344136f * cb - 0.714136f * cr;
                        b = Y + 1.772f * cb;
                    }
                    if (comps.size() == 4) {  // CMYK as Adobe writes it (inverted)
                        float k = (float)v[3] / 255;
                        r = r * k, g = g * k, b = b * k;
                    }
                    o[0] = cl(r), o[1] = cl(g), o[2] = cl(b);
                }
            }
        return true;
    }
};

}  // namespace

bool decode_jpeg(const std::string &s, Image &out, std::string *err) {
    Jpeg j(s);
    return j.run(out, err);
}

// ---------------- GIF ----------------

bool decode_gif(const std::string &s, Image &out, std::string *err) {
    const uint8_t *d = (const uint8_t *)s.data();
    size_t n = s.size();
    if (n < 13 || (memcmp(d, "GIF87a", 6) != 0 && memcmp(d, "GIF89a", 6) != 0)) return fail(err, "not gif");
    int sw = le16(d + 6), sh = le16(d + 8), flags = d[10];
    size_t p = 13;
    std::vector<uint8_t> gct;
    if (flags & 0x80) {
        size_t len = 3u << ((flags & 7) + 1);
        if (p + len > n) return fail(err, "truncated");
        gct.assign(d + p, d + p + len);
        p += len;
    }
    int transparent = -1;
    while (p < n) {
        uint8_t b = d[p++];
        if (b == 0x3B) break;
        if (b == 0x21) {
            if (p >= n) break;
            uint8_t label = d[p++];
            if (label == 0xF9 && p + 5 < n && d[p] == 4) {
                if (d[p + 1] & 1) transparent = d[p + 4];
            }
            while (p < n && d[p]) p += 1 + (size_t)d[p];  // sub-blocks
            p++;
            continue;
        }
        if (b != 0x2C) return fail(err, "bad gif block");
        if (p + 9 > n) return fail(err, "truncated");
        int ix = le16(d + p), iy = le16(d + p + 2), iw = le16(d + p + 4), ih = le16(d + p + 6), f = d[p + 8];
        p += 9;
        if (sw == 0 || sh == 0) sw = ix + iw, sh = iy + ih;
        if (!size_ok(sw, sh) || !size_ok(iw, ih)) return fail(err, "too large");
        std::vector<uint8_t> ct = gct;
        if (f & 0x80) {
            size_t len = 3u << ((f & 7) + 1);
            if (p + len > n) return fail(err, "truncated");
            ct.assign(d + p, d + p + len);
            p += len;
        }
        if (p >= n) return fail(err, "truncated");
        int min = d[p++];
        if (min < 2 || min > 8) return fail(err, "bad lzw");
        std::vector<uint8_t> data;
        while (p < n && d[p]) {
            size_t len = d[p];
            if (p + 1 + len > n) return fail(err, "truncated");
            data.insert(data.end(), d + p + 1, d + p + 1 + len);
            p += 1 + len;
        }
        // LZW
        size_t want = (size_t)iw * (size_t)ih;
        std::vector<uint8_t> idx;
        idx.reserve(want);
        int clear = 1 << min, eoi = clear + 1, size = min + 1, next = eoi + 1, prev = -1;
        std::vector<uint16_t> prefix(4096);
        std::vector<uint8_t> suffix(4096), first(4096), stack;
        for (int i = 0; i < clear; i++) suffix[(size_t)i] = first[(size_t)i] = (uint8_t)i;
        uint32_t acc = 0;
        int nb = 0;
        for (size_t i = 0; i < data.size() && idx.size() < want;) {
            while (nb < size && i < data.size()) {
                acc |= (uint32_t)data[i++] << nb;
                nb += 8;
            }
            if (nb < size) break;
            int code = (int)(acc & ((1u << size) - 1));
            acc >>= size;
            nb -= size;
            if (code == clear) {
                size = min + 1;
                next = eoi + 1;
                prev = -1;
                continue;
            }
            if (code == eoi) break;
            int c = code;
            stack.clear();
            if (code >= next) {
                if (prev < 0 || code > next) return fail(err, "bad lzw");
                stack.push_back(first[(size_t)prev]);
                c = prev;
            }
            while (c >= clear) {
                if (stack.size() > 4096) return fail(err, "bad lzw");
                stack.push_back(suffix[(size_t)c]);
                c = prefix[(size_t)c];
            }
            stack.push_back((uint8_t)c);
            if (prev >= 0 && next < 4096) {
                prefix[(size_t)next] = (uint16_t)prev;
                suffix[(size_t)next] = (uint8_t)c;
                first[(size_t)next] = first[(size_t)prev];
                next++;
                if (next == (1 << size) && size < 12) size++;
            }
            prev = code;
            for (size_t k = stack.size(); k-- > 0 && idx.size() < want;) idx.push_back(stack[k]);
        }
        idx.resize(want, 0);
        out.w = sw;
        out.h = sh;
        out.rgba.assign((size_t)sw * (size_t)sh * 4, 0);
        // rows of interlaced pictures come in four passes
        std::vector<int> rows;
        if (f & 0x40) {
            for (int y = 0; y < ih; y += 8) rows.push_back(y);
            for (int y = 4; y < ih; y += 8) rows.push_back(y);
            for (int y = 2; y < ih; y += 4) rows.push_back(y);
            for (int y = 1; y < ih; y += 2) rows.push_back(y);
        } else
            for (int y = 0; y < ih; y++) rows.push_back(y);
        for (int r = 0; r < ih; r++) {
            int y = rows[(size_t)r] + iy;
            if (y >= sh) continue;
            for (int x = 0; x < iw; x++) {
                if (x + ix >= sw) continue;
                int c = idx[(size_t)r * (size_t)iw + (size_t)x];
                if (c == transparent || (size_t)c * 3 + 2 >= ct.size()) continue;
                uint8_t *o = &out.rgba[((size_t)y * (size_t)sw + (size_t)(x + ix)) * 4];
                o[0] = ct[(size_t)c * 3], o[1] = ct[(size_t)c * 3 + 1], o[2] = ct[(size_t)c * 3 + 2], o[3] = 255;
            }
        }
        return true;  // only the first frame
    }
    return fail(err, "no picture");
}

std::string image_format(const std::string &s) {
    const uint8_t *d = (const uint8_t *)s.data();
    if (s.size() >= 8 && d[0] == 137 && d[1] == 'P' && d[2] == 'N' && d[3] == 'G') return "png";
    if (s.size() >= 3 && d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF) return "jpeg";
    if (s.size() >= 6 && !memcmp(d, "GIF8", 4)) return "gif";
    if (s.size() >= 12 && !memcmp(d, "RIFF", 4) && !memcmp(d + 8, "WEBP", 4)) return "webp";
    std::string head = s.substr(0, 512);
    if (head.find("<svg") != std::string::npos) return "svg";
    return "";
}

bool decode_image(const std::string &s, Image &out, std::string *err) {
    std::string f = image_format(s);
    if (f == "png") return decode_png(s, out, err);
    if (f == "jpeg") return decode_jpeg(s, out, err);
    if (f == "gif") return decode_gif(s, out, err);
    if (f == "webp") return decode_webp(s, out, err);
    if (f == "svg") return decode_svg(s, out, err);
    return fail(err, f.empty() ? "unknown format" : "unsupported format");
}

Image downscale(const Image &in, int mw, int mh) {
    if (in.w <= mw && in.h <= mh) return in;
    double k = std::min((double)mw / in.w, (double)mh / in.h);
    Image o;
    o.w = std::max(1, (int)(in.w * k));
    o.h = std::max(1, (int)(in.h * k));
    o.rgba.assign((size_t)o.w * (size_t)o.h * 4, 0);
    for (int y = 0; y < o.h; y++) {
        int y0 = (int)((long)y * in.h / o.h), y1 = std::max(y0 + 1, (int)((long)(y + 1) * in.h / o.h));
        for (int x = 0; x < o.w; x++) {
            int x0 = (int)((long)x * in.w / o.w), x1 = std::max(x0 + 1, (int)((long)(x + 1) * in.w / o.w));
            uint32_t acc[4] = {0, 0, 0, 0}, cnt = 0;
            for (int yy = y0; yy < y1 && yy < in.h; yy++)
                for (int xx = x0; xx < x1 && xx < in.w; xx++) {
                    const uint8_t *p = &in.rgba[((size_t)yy * (size_t)in.w + (size_t)xx) * 4];
                    acc[0] += (uint32_t)p[0] * p[3], acc[1] += (uint32_t)p[1] * p[3], acc[2] += (uint32_t)p[2] * p[3], acc[3] += p[3];
                    cnt++;
                }
            uint8_t *q = &o.rgba[((size_t)y * (size_t)o.w + (size_t)x) * 4];
            if (acc[3]) {
                q[0] = (uint8_t)(acc[0] / acc[3]), q[1] = (uint8_t)(acc[1] / acc[3]), q[2] = (uint8_t)(acc[2] / acc[3]);
            }
            q[3] = (uint8_t)(cnt ? acc[3] / cnt : 0);
        }
    }
    return o;
}

}  // namespace web
