// Véu: WebP decoder written from scratch, like the other ones: the container (RIFF, VP8X, ALPH, the first frame of
// an animation), lossless (VP8L, RFC 9649) and lossy (VP8 key frames, RFC 6386) with its alpha. The tables of the
// two formats come from the text of the RFCs (webp_tables.inc).
#include "image.h"

#include <algorithm>
#include <cstring>

namespace web {

namespace {

#include "webp_tables.inc"

bool fail(std::string *err, const char *why) {
    if (err) *err = why;
    return false;
}

uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
uint32_t le24(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16; }

bool size_ok(long w, long h) { return w > 0 && h > 0 && w <= MAX_IMAGE_SIDE && h <= MAX_IMAGE_SIDE && w * h <= MAX_IMAGE_PIXELS; }

// ======================= lossless (VP8L) =======================

class BitReader {
public:
    BitReader(const uint8_t *d, size_t n) : p(d), end(d + n) {}
    uint32_t bits(int n) {  // least significant bit first
        while (have < n) {
            acc |= (uint64_t)(p < end ? *p++ : (over++, 0)) << have;
            have += 8;
        }
        uint32_t v = (uint32_t)(acc & ((1ull << n) - 1));
        acc >>= n;
        have -= n;
        return v;
    }
    bool broken() const { return over > 8; }  // read well past the end

private:
    const uint8_t *p, *end;
    uint64_t acc = 0;
    int have = 0, over = 0;
};

// a canonical prefix code, read one bit at a time like deflate (the first bit is the top of the code)
struct Prefix {
    std::vector<uint16_t> count, symbol;
    int only = -1;  // a single symbol: it costs no bits
    bool build(const std::vector<int> &len) {
        count.assign(16, 0);
        symbol.clear();
        int used = 0, last = 0;
        for (size_t s = 0; s < len.size(); s++)
            if (len[s] > 0) {
                if (len[s] > 15) return false;
                count[(size_t)len[s]]++;
                used++;
                last = (int)s;
            }
        only = used <= 1 ? (used ? last : 0) : -1;  // no symbol at all: as if it were the symbol 0
        if (only >= 0) return true;
        int left = 1;  // the code must not be over-subscribed
        for (int l = 1; l < 16; l++) {
            left <<= 1;
            left -= count[(size_t)l];
            if (left < 0) return false;
        }
        std::vector<uint16_t> offs(16, 0);
        for (int l = 1; l < 15; l++) offs[(size_t)l + 1] = (uint16_t)(offs[(size_t)l] + count[(size_t)l]);
        symbol.assign((size_t)used, 0);
        for (size_t s = 0; s < len.size(); s++)
            if (len[s] > 0) symbol[offs[(size_t)len[s]]++] = (uint16_t)s;
        return true;
    }
    int read(BitReader &br) const {
        if (only >= 0) return only;
        int code = 0, first = 0, index = 0;
        for (int l = 1; l < 16; l++) {
            code |= (int)br.bits(1);
            int c = count[(size_t)l];
            if (code - c < first) return symbol[(size_t)(index + (code - first))];
            index += c;
            first += c;
            first <<= 1;
            code <<= 1;
        }
        return -1;
    }
};

class Lossless {
public:
    Lossless(const uint8_t *d, size_t n) : br(d, n) {}
    std::string why;

    // the stream with its header (0x2f, the size, alpha, version)
    bool image(Image &out) {
        if (br.bits(8) != 0x2f) return no("VP8L: assinatura");
        int w = (int)br.bits(14) + 1, h = (int)br.bits(14) + 1;
        br.bits(1);  // alpha is used: the pixels say it anyway
        if (br.bits(3) != 0) return no("VP8L: versão");
        if (!size_ok(w, h)) return no("imagem grande demais");
        std::vector<uint32_t> px;
        if (!stream(w, h, true, px)) return false;
        out.w = w, out.h = h;
        out.rgba.resize((size_t)w * h * 4);
        for (size_t i = 0; i < px.size(); i++) {
            uint32_t a = px[i];
            out.rgba[i * 4] = (uint8_t)(a >> 16), out.rgba[i * 4 + 1] = (uint8_t)(a >> 8), out.rgba[i * 4 + 2] = (uint8_t)a, out.rgba[i * 4 + 3] = (uint8_t)(a >> 24);
        }
        return true;
    }

    // the alpha of a lossy picture: a stream without the header, its green is the alpha
    bool green(int w, int h, std::vector<uint8_t> &out) {
        std::vector<uint32_t> px;
        if (!stream(w, h, true, px)) return false;
        out.resize(px.size());
        for (size_t i = 0; i < px.size(); i++) out[i] = (uint8_t)(px[i] >> 8);
        return true;
    }

private:
    BitReader br;
    int depth = 0;

    bool no(const char *w) {
        if (why.empty()) why = w;
        return false;
    }

    struct Transform {
        int type = 0, bits = 0, xsize = 0;  // xsize: the width when it was read (color indexing packs pixels)
        std::vector<uint32_t> data;
    };

    static int div_up(int a, int b) { return (a + b - 1) / b; }

    bool code(int alphabet, Prefix &p) {
        std::vector<int> len((size_t)alphabet, 0);
        if (br.bits(1)) {  // simple: one or two symbols
            int n = (int)br.bits(1) + 1;
            int first8 = (int)br.bits(1);
            int s0 = (int)br.bits(first8 ? 8 : 1);
            if (s0 >= alphabet) return no("VP8L: símbolo");
            len[(size_t)s0] = 1;
            if (n == 2) {
                int s1 = (int)br.bits(8);
                if (s1 >= alphabet) return no("VP8L: símbolo");
                len[(size_t)s1] = 1;
            }
        } else {
            static const int order[19] = {17, 18, 0, 1, 2, 3, 4, 5, 16, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
            std::vector<int> cl(19, 0);
            int n = 4 + (int)br.bits(4);
            for (int i = 0; i < n; i++) cl[(size_t)order[i]] = (int)br.bits(3);
            Prefix clp;
            if (!clp.build(cl)) return no("VP8L: código de tamanhos");
            int max_symbol = alphabet;
            if (br.bits(1)) {
                int nb = 2 + 2 * (int)br.bits(3);
                max_symbol = 2 + (int)br.bits(nb);
                if (max_symbol > alphabet) return no("VP8L: tamanhos demais");
            }
            int prev = 8, s = 0;
            while (s < alphabet) {
                if (max_symbol-- == 0) break;
                int c = clp.read(br);
                if (c < 0) return no("VP8L: código inválido");
                if (c < 16) {
                    len[(size_t)s++] = c;
                    if (c) prev = c;
                    continue;
                }
                int rep = c == 16 ? 3 + (int)br.bits(2) : c == 17 ? 3 + (int)br.bits(3) : 11 + (int)br.bits(7);
                int v = c == 16 ? prev : 0;
                if (s + rep > alphabet) return no("VP8L: repetição");
                while (rep--) len[(size_t)s++] = v;
            }
        }
        if (!p.build(len)) return no("VP8L: código inválido");
        return !br.broken() || no("VP8L: cortado");
    }

    static uint32_t copy_len(int sym, BitReader &br) {
        if (sym < 4) return (uint32_t)sym + 1;
        int extra = (sym - 2) >> 1;
        uint32_t off = (uint32_t)(2 + (sym & 1)) << extra;
        return off + br.bits(extra) + 1;
    }

    // an image of xsize x ysize; level0: the main one, with transforms and meta prefix codes
    bool stream(int xsize, int ysize, bool level0, std::vector<uint32_t> &out) {
        if (++depth > 6) return no("VP8L: fundo demais");
        std::vector<Transform> tx;
        int w = xsize;
        if (level0) {
            int seen = 0;
            while (br.bits(1)) {
                Transform t;
                t.type = (int)br.bits(2);
                if (seen & (1 << t.type)) return no("VP8L: transformação repetida");
                seen |= 1 << t.type;
                t.xsize = w;
                if (t.type == 0 || t.type == 1) {
                    t.bits = (int)br.bits(3) + 2;
                    if (!stream(div_up(w, 1 << t.bits), div_up(ysize, 1 << t.bits), false, t.data)) return false;
                } else if (t.type == 3) {
                    int n = (int)br.bits(8) + 1;
                    if (!stream(n, 1, false, t.data)) return false;
                    for (size_t i = 1; i < t.data.size(); i++) t.data[i] = add(t.data[i], t.data[i - 1]);  // the palette is coded as differences
                    t.bits = n > 16 ? 0 : n > 4 ? 1 : n > 2 ? 2 : 3;
                    w = div_up(w, 1 << t.bits);
                }
                tx.push_back(std::move(t));
            }
        }
        int cache_bits = 0;
        if (br.bits(1)) {
            cache_bits = (int)br.bits(4);
            if (cache_bits < 1 || cache_bits > 11) return no("VP8L: cache de cores");
        }
        int meta_bits = 0, groups = 1;
        std::vector<uint32_t> meta;
        if (level0 && br.bits(1)) {
            meta_bits = (int)br.bits(3) + 2;
            if (!stream(div_up(w, 1 << meta_bits), div_up(ysize, 1 << meta_bits), false, meta)) return false;
            for (auto &m : meta) {
                m = (m >> 8) & 0xffff;
                groups = std::max(groups, (int)m + 1);
            }
            if (groups > 4096) return no("VP8L: grupos demais");
        }
        int cache_size = cache_bits ? 1 << cache_bits : 0;
        std::vector<Prefix> codes((size_t)groups * 5);
        for (int g = 0; g < groups; g++) {
            const int alpha[5] = {256 + 24 + cache_size, 256, 256, 256, 40};
            for (int k = 0; k < 5; k++)
                if (!code(alpha[k], codes[(size_t)g * 5 + k])) return false;
        }
        std::vector<uint32_t> cache((size_t)cache_size, 0);
        size_t total = (size_t)w * ysize;
        out.assign(total, 0);
        size_t pos = 0, cached = 0;
        int mw = meta_bits ? div_up(w, 1 << meta_bits) : 1;
        auto remember = [&]() {
            if (!cache_size) {
                cached = pos;
                return;
            }
            for (; cached < pos; cached++) cache[(0x1e35a7bdu * out[cached]) >> (32 - cache_bits)] = out[cached];
        };
        while (pos < total) {
            int x = (int)(pos % (size_t)w), y = (int)(pos / (size_t)w);
            const Prefix *g = &codes[meta_bits ? (size_t)meta[(size_t)(y >> meta_bits) * mw + (x >> meta_bits)] * 5 : 0];
            int s = g[0].read(br);
            if (s < 0) return no("VP8L: código inválido");
            if (s < 256) {
                int r = g[1].read(br), b = g[2].read(br), a = g[3].read(br);
                if (r < 0 || b < 0 || a < 0) return no("VP8L: código inválido");
                out[pos++] = (uint32_t)a << 24 | (uint32_t)r << 16 | (uint32_t)s << 8 | (uint32_t)b;
            } else if (s < 256 + 24) {
                uint32_t len = copy_len(s - 256, br);
                int ds = g[4].read(br);
                if (ds < 0) return no("VP8L: código inválido");
                uint32_t dc = copy_len(ds, br);
                long dist;
                if (dc > 120) dist = (long)dc - 120;
                else {
                    dist = DIST_MAP[dc - 1][0] + (long)DIST_MAP[dc - 1][1] * w;
                    if (dist < 1) dist = 1;
                }
                if ((size_t)dist > pos || len > total - pos) return no("VP8L: cópia fora da imagem");
                for (uint32_t k = 0; k < len; k++, pos++) out[pos] = out[pos - (size_t)dist];
            } else {
                int i = s - 280;
                if (i >= cache_size) return no("VP8L: cache de cores");
                remember();
                out[pos++] = cache[(size_t)i];
            }
            remember();
            if (br.broken()) return no("VP8L: cortado");
        }
        // the transforms, the last read first
        for (size_t k = tx.size(); k-- > 0;) undo(tx[k], out, ysize);
        depth--;
        return true;
    }

    static uint32_t add(uint32_t a, uint32_t b) {
        return (((a & 0xff00ff00u) + (b & 0xff00ff00u)) & 0xff00ff00u) | (((a & 0x00ff00ffu) + (b & 0x00ff00ffu)) & 0x00ff00ffu);
    }
    static uint32_t avg2(uint32_t a, uint32_t b) { return (((a ^ b) & 0xfefefefeu) >> 1) + (a & b); }
    static int ch(uint32_t v, int s) { return (int)((v >> s) & 0xff); }
    static uint32_t select(uint32_t L, uint32_t T, uint32_t TL) {
        int pl = 0, pt = 0;  // distance of the estimate L + T - TL to L, and to T
        for (int s = 0; s < 32; s += 8) {
            pl += std::abs(ch(T, s) - ch(TL, s));
            pt += std::abs(ch(L, s) - ch(TL, s));
        }
        return pl < pt ? L : T;
    }
    static uint32_t clamp_full(uint32_t a, uint32_t b, uint32_t c) {
        uint32_t r = 0;
        for (int s = 0; s < 32; s += 8) r |= (uint32_t)std::max(0, std::min(255, ch(a, s) + ch(b, s) - ch(c, s))) << s;
        return r;
    }
    static uint32_t clamp_half(uint32_t a, uint32_t b) {
        uint32_t r = 0;
        for (int s = 0; s < 32; s += 8) r |= (uint32_t)std::max(0, std::min(255, ch(a, s) + (ch(a, s) - ch(b, s)) / 2)) << s;
        return r;
    }
    static int delta(int8_t t, int8_t c) { return ((int)t * (int)c) >> 5; }

    void undo(const Transform &t, std::vector<uint32_t> &px, int ysize) {
        int w = t.xsize;
        if (t.type == 0) {  // predictor
            int bw = div_up(w, 1 << t.bits);
            for (int y = 0; y < ysize; y++)
                for (int x = 0; x < w; x++) {
                    size_t i = (size_t)y * w + x;
                    uint32_t pred;
                    if (y == 0) pred = x == 0 ? 0xff000000u : px[i - 1];
                    else if (x == 0) pred = px[i - (size_t)w];
                    else {
                        uint32_t L = px[i - 1], T = px[i - (size_t)w], TL = px[i - (size_t)w - 1], TR = px[i - (size_t)w + 1];
                        int mode = (int)((t.data[(size_t)(y >> t.bits) * bw + (x >> t.bits)] >> 8) & 0xf);
                        switch (mode) {
                            case 0: pred = 0xff000000u; break;
                            case 1: pred = L; break;
                            case 2: pred = T; break;
                            case 3: pred = TR; break;
                            case 4: pred = TL; break;
                            case 5: pred = avg2(avg2(L, TR), T); break;
                            case 6: pred = avg2(L, TL); break;
                            case 7: pred = avg2(L, T); break;
                            case 8: pred = avg2(TL, T); break;
                            case 9: pred = avg2(T, TR); break;
                            case 10: pred = avg2(avg2(L, TL), avg2(T, TR)); break;
                            case 11: pred = select(L, T, TL); break;
                            case 12: pred = clamp_full(L, T, TL); break;
                            case 13: pred = clamp_half(avg2(L, T), TL); break;
                            default: pred = 0xff000000u;
                        }
                    }
                    px[i] = add(px[i], pred);
                }
        } else if (t.type == 1) {  // color: the red and blue follow the green
            int bw = div_up(w, 1 << t.bits);
            for (int y = 0; y < ysize; y++)
                for (int x = 0; x < w; x++) {
                    uint32_t m = t.data[(size_t)(y >> t.bits) * bw + (x >> t.bits)];
                    int8_t g2r = (int8_t)(m & 0xff), g2b = (int8_t)((m >> 8) & 0xff), r2b = (int8_t)((m >> 16) & 0xff);
                    uint32_t &p = px[(size_t)y * w + x];
                    int8_t g = (int8_t)((p >> 8) & 0xff);
                    int r = (int)((p >> 16) & 0xff) + delta(g2r, g);
                    r &= 0xff;
                    int b = (int)(p & 0xff) + delta(g2b, g) + delta(r2b, (int8_t)r);
                    b &= 0xff;
                    p = (p & 0xff00ff00u) | (uint32_t)r << 16 | (uint32_t)b;
                }
        } else if (t.type == 2) {  // the green was taken from the red and the blue
            for (auto &p : px) {
                uint32_t g = (p >> 8) & 0xff;
                p = (p & 0xff00ff00u) | ((((p >> 16) & 0xff) + g) & 0xff) << 16 | (((p & 0xff) + g) & 0xff);
            }
        } else {  // color indexing: indexes of the palette, maybe several in one pixel
            int full = w;  // the width before packing is the one of the next transform out (or the image)
            int packed = div_up(full, 1 << t.bits);
            std::vector<uint32_t> outp((size_t)full * ysize);
            int bpp = 8 >> t.bits, mask = (1 << t.bits) - 1;
            for (int y = 0; y < ysize; y++)
                for (int x = 0; x < full; x++) {
                    uint32_t g = (px[(size_t)y * packed + (x >> t.bits)] >> 8) & 0xff;
                    uint32_t idx = t.bits ? (g >> ((x & mask) * bpp)) & ((1u << bpp) - 1) : g;
                    outp[(size_t)y * full + x] = idx < t.data.size() ? t.data[idx] : 0;
                }
            px.swap(outp);
        }
    }
};

// ======================= lossy (VP8) =======================

class Bool {
public:
    void init(const uint8_t *d, size_t n) {
        p = d, end = d + n;
        value = 0;
        for (int i = 0; i < 2; i++) value = (value << 8) | next();
        range = 255;
        count = 0;
    }
    int get(int prob) {
        uint32_t split = 1 + (((range - 1) * (uint32_t)prob) >> 8);
        uint32_t big = split << 8;
        int bit;
        if (value >= big) {
            bit = 1;
            range -= split;
            value -= big;
        } else {
            bit = 0;
            range = split;
        }
        while (range < 128) {
            value <<= 1;
            range <<= 1;
            if (++count == 8) {
                count = 0;
                value |= next();
            }
        }
        return bit;
    }
    uint32_t lit(int n) {
        uint32_t v = 0;
        while (n--) v = (v << 1) | (uint32_t)get(128);
        return v;
    }
    int signed_lit(int n) {
        int v = (int)lit(n);
        return get(128) ? -v : v;
    }
    int maybe(int n) { return get(128) ? signed_lit(n) : 0; }
    bool over() const { return past > 4; }

private:
    const uint8_t *p = nullptr, *end = nullptr;
    uint32_t value = 0, range = 255;
    int count = 0, past = 0;
    uint32_t next() {
        if (p < end) return *p++;
        past++;
        return 0;
    }
};

enum { DC_PRED, V_PRED, H_PRED, TM_PRED, B_PRED };
enum { B_DC, B_TM, B_VE, B_HE, B_LD, B_RD, B_VR, B_VL, B_HD, B_HU };

const int8_t YMODE_TREE[8] = {-B_PRED, 2, 4, 6, -DC_PRED, -V_PRED, -H_PRED, -TM_PRED};
const uint8_t YMODE_PROB[4] = {145, 156, 163, 128};
const int8_t BMODE_TREE[18] = {-B_DC, 2, -B_TM, 4, -B_VE, 6, 8, 12, -B_HE, 10, -B_RD, -B_VR, -B_LD, 14, -B_VL, 16, -B_HD, -B_HU};
const int8_t UV_TREE[6] = {-DC_PRED, 2, -V_PRED, 4, -H_PRED, -TM_PRED};
const uint8_t UV_PROB[3] = {142, 114, 183};
const int8_t SEG_TREE[6] = {2, 4, -0, -1, -2, -3};
const uint8_t BANDS[17] = {0, 1, 2, 3, 6, 4, 5, 6, 6, 6, 6, 6, 6, 6, 6, 7, 0};
const uint8_t ZIGZAG[16] = {0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15};
const uint8_t CAT3[] = {173, 148, 140, 0}, CAT4[] = {176, 155, 140, 135, 0}, CAT5[] = {180, 157, 141, 134, 130, 0};

int tree(Bool &b, const int8_t *t, const uint8_t *probs) {
    int i = 0;
    while ((i = t[i + b.get(probs[i >> 1])]) > 0) {}
    return -i;
}

uint8_t clip(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

class Lossy {
public:
    std::string why;
    int w = 0, h = 0;
    std::vector<uint8_t> Y, U, V;  // whole macroblocks; strides below
    int ys = 0, uvs = 0;

    bool decode(const uint8_t *d, size_t n) {
        if (n < 10) return no("VP8: curto");
        uint32_t tag = le24(d);
        if (tag & 1) return no("VP8: não é quadro-chave");
        uint32_t first = tag >> 5;
        if (d[3] != 0x9d || d[4] != 0x01 || d[5] != 0x2a) return no("VP8: assinatura");
        w = (d[6] | d[7] << 8) & 0x3fff;
        h = (d[8] | d[9] << 8) & 0x3fff;
        if (!size_ok(w, h)) return no("imagem grande demais");
        d += 10, n -= 10;
        if (first > n) return no("VP8: cortado");
        Bool hb;
        hb.init(d, first);
        if (!header(hb)) return false;
        // the token partitions
        const uint8_t *rest = d + first;
        size_t left = n - first;
        int parts = 1 << log2parts;
        if (left < (size_t)(parts - 1) * 3) return no("VP8: cortado");
        const uint8_t *sizes = rest;
        rest += (parts - 1) * 3;
        left -= (size_t)(parts - 1) * 3;
        tok.resize((size_t)parts);
        for (int i = 0; i < parts; i++) {
            size_t sz = i < parts - 1 ? le24(sizes + i * 3) : left;
            if (sz > left) sz = left;  // a cut file: what there is
            tok[(size_t)i].init(rest, sz);
            rest += sz;
            left -= sz;
        }
        mbw = (w + 15) / 16, mbh = (h + 15) / 16;
        ys = mbw * 16, uvs = mbw * 8;
        Y.assign((size_t)ys * mbh * 16, 0);
        U.assign((size_t)uvs * mbh * 8, 0);
        V.assign((size_t)uvs * mbh * 8, 0);
        top_nz.assign((size_t)mbw * 9, 0);
        top_modes.assign((size_t)mbw * 4, B_DC);
        info.assign((size_t)mbw * mbh, Info());
        for (int my = 0; my < mbh; my++) {
            uint8_t left_nz[9] = {0};
            int left_modes[4] = {B_DC, B_DC, B_DC, B_DC};
            Bool &tb = tok[(size_t)(my & (parts - 1))];
            for (int mx = 0; mx < mbw; mx++) {
                if (!macroblock(hb, tb, mx, my, left_nz, left_modes)) return false;
            }
            if (hb.over()) return no("VP8: cortado");
        }
        filter_frame();
        return true;
    }

private:
    bool no(const char *w0) {
        if (why.empty()) why = w0;
        return false;
    }

    // ---- frame header ----
    bool seg_on = false, seg_map = false, seg_abs = false;
    int seg_q[4] = {0}, seg_lf[4] = {0};
    uint8_t seg_prob[3] = {255, 255, 255};
    int filter_simple = 0, level = 0, sharpness = 0;
    bool lf_delta = false;
    int ref_delta[4] = {0}, mode_delta[4] = {0};
    int log2parts = 0;
    int qi = 0, q_y1dc = 0, q_y2dc = 0, q_y2ac = 0, q_uvdc = 0, q_uvac = 0;
    uint8_t coef[4][8][3][11];
    bool skip_on = false;
    int skip_prob = 0;
    std::vector<Bool> tok;
    int mbw = 0, mbh = 0;
    struct Quant {
        int y1[2], y2[2], uv[2];
    } quant[4];
    std::vector<uint8_t> top_nz;   // per macroblock: 4 Y, 2 U, 2 V, the Y2
    std::vector<int> top_modes;    // the sub-modes of the bottom row of the macroblock above
    struct Info {
        uint8_t limit = 0, ilevel = 0, hev = 0;
        bool inner = false;
    };
    std::vector<Info> info;

    bool header(Bool &b) {
        b.lit(1);  // color space
        b.lit(1);  // clamping (always clamped here)
        seg_on = b.lit(1);
        if (seg_on) {
            seg_map = b.lit(1);
            bool data = b.lit(1);
            if (data) {
                seg_abs = b.lit(1);
                for (int i = 0; i < 4; i++) seg_q[i] = b.maybe(7);
                for (int i = 0; i < 4; i++) seg_lf[i] = b.maybe(6);
            }
            if (seg_map)
                for (int i = 0; i < 3; i++) seg_prob[i] = b.lit(1) ? (uint8_t)b.lit(8) : 255;
        }
        filter_simple = (int)b.lit(1);
        level = (int)b.lit(6);
        sharpness = (int)b.lit(3);
        lf_delta = b.lit(1);
        if (lf_delta && b.lit(1)) {
            for (int i = 0; i < 4; i++)
                if (b.lit(1)) ref_delta[i] = b.signed_lit(6);
            for (int i = 0; i < 4; i++)
                if (b.lit(1)) mode_delta[i] = b.signed_lit(6);
        }
        log2parts = (int)b.lit(2);
        qi = (int)b.lit(7);
        q_y1dc = b.maybe(4);
        q_y2dc = b.maybe(4);
        q_y2ac = b.maybe(4);
        q_uvdc = b.maybe(4);
        q_uvac = b.maybe(4);
        b.lit(1);  // refresh entropy probs: one frame only
        memcpy(coef, DEFAULT_COEFF_PROBS, sizeof coef);
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 8; j++)
                for (int k = 0; k < 3; k++)
                    for (int l = 0; l < 11; l++)
                        if (b.get(COEFF_UPDATE_PROBS[i][j][k][l])) coef[i][j][k][l] = (uint8_t)b.lit(8);
        skip_on = b.lit(1);
        if (skip_on) skip_prob = (int)b.lit(8);
        for (int s = 0; s < 4; s++) {
            int q = qi;
            if (seg_on) q = seg_abs ? seg_q[s] : q + seg_q[s];
            auto cq = [](int v) { return v < 0 ? 0 : v > 127 ? 127 : v; };
            Quant &f = quant[s];
            f.y1[0] = DC_QLOOKUP[cq(q + q_y1dc)];
            f.y1[1] = AC_QLOOKUP[cq(q)];
            f.y2[0] = DC_QLOOKUP[cq(q + q_y2dc)] * 2;
            f.y2[1] = AC_QLOOKUP[cq(q + q_y2ac)] * 155 / 100;
            if (f.y2[1] < 8) f.y2[1] = 8;
            f.uv[0] = DC_QLOOKUP[cq(q + q_uvdc)];
            if (f.uv[0] > 132) f.uv[0] = 132;
            f.uv[1] = AC_QLOOKUP[cq(q + q_uvac)];
        }
        return !b.over() || no("VP8: cabeçalho cortado");
    }

    // ---- coefficients ----
    static int large(Bool &b, const uint8_t *p) {
        int v;
        if (!b.get(p[3])) {
            if (!b.get(p[4])) v = 2;
            else v = 3 + b.get(p[5]);
        } else if (!b.get(p[6])) {
            if (!b.get(p[7])) v = 5 + b.get(159);
            else {
                v = 7 + 2 * b.get(165);
                v += b.get(145);
            }
        } else {
            int b1 = b.get(p[8]);
            int b0 = b.get(p[9 + b1]);
            int cat = 2 * b1 + b0;
            const uint8_t *tab = cat == 0 ? CAT3 : cat == 1 ? CAT4 : cat == 2 ? CAT5 : PCAT6;
            v = 0;
            for (; *tab; ++tab) v += v + b.get(*tab);
            v += 3 + (8 << cat);
        }
        return v;
    }

    // the coefficients of one block from position n; returns where it stopped (like the reference decoders)
    int coeffs(Bool &b, int type, int ctx, const int dq[2], int n, int16_t *out) {
        const uint8_t *p = coef[type][BANDS[n]][ctx];
        for (; n < 16; ++n) {
            if (!b.get(p[0])) return n;  // no more
            while (!b.get(p[1])) {       // zeros
                if (++n == 16) return 16;
                p = coef[type][BANDS[n]][0];
            }
            int v, next;
            if (!b.get(p[2])) v = 1, next = 1;
            else v = large(b, p), next = 2;
            if (b.get(128)) v = -v;
            out[ZIGZAG[n]] = (int16_t)(v * dq[n > 0 ? 1 : 0]);
            p = coef[type][BANDS[n + 1]][next];
        }
        return 16;
    }

    // ---- transforms ----
    static void idct_add(const int16_t *in, uint8_t *dst, int stride) {
        static const int c1 = 20091, s1 = 35468;
        int tmp[16];
        for (int i = 0; i < 4; i++) {  // the columns
            int a = in[i] + in[8 + i], b = in[i] - in[8 + i];
            int t1 = (in[4 + i] * s1) >> 16, t2 = in[12 + i] + ((in[12 + i] * c1) >> 16);
            int c = t1 - t2;
            t1 = in[4 + i] + ((in[4 + i] * c1) >> 16), t2 = (in[12 + i] * s1) >> 16;
            int d = t1 + t2;
            tmp[i] = a + d, tmp[12 + i] = a - d, tmp[4 + i] = b + c, tmp[8 + i] = b - c;
        }
        for (int i = 0; i < 4; i++) {  // the rows
            const int *ip = tmp + i * 4;
            int a = ip[0] + ip[2], b = ip[0] - ip[2];
            int t1 = (ip[1] * s1) >> 16, t2 = ip[3] + ((ip[3] * c1) >> 16);
            int c = t1 - t2;
            t1 = ip[1] + ((ip[1] * c1) >> 16), t2 = (ip[3] * s1) >> 16;
            int d = t1 + t2;
            uint8_t *row = dst + i * stride;
            row[0] = clip(row[0] + ((a + d + 4) >> 3));
            row[3] = clip(row[3] + ((a - d + 4) >> 3));
            row[1] = clip(row[1] + ((b + c + 4) >> 3));
            row[2] = clip(row[2] + ((b - c + 4) >> 3));
        }
    }

    static void iwht(const int16_t *in, int16_t *out16) {  // out: the DC of the 16 Y blocks
        int tmp[16];
        for (int i = 0; i < 4; i++) {
            int a1 = in[i] + in[12 + i], b1 = in[4 + i] + in[8 + i], c1 = in[4 + i] - in[8 + i], d1 = in[i] - in[12 + i];
            tmp[i] = a1 + b1, tmp[4 + i] = c1 + d1, tmp[8 + i] = a1 - b1, tmp[12 + i] = d1 - c1;
        }
        for (int i = 0; i < 4; i++) {
            const int *ip = tmp + i * 4;
            int a1 = ip[0] + ip[3], b1 = ip[1] + ip[2], c1 = ip[1] - ip[2], d1 = ip[0] - ip[3];
            out16[(i * 4 + 0) * 16] = (int16_t)((a1 + b1 + 3) >> 3);
            out16[(i * 4 + 1) * 16] = (int16_t)((c1 + d1 + 3) >> 3);
            out16[(i * 4 + 2) * 16] = (int16_t)((a1 - b1 + 3) >> 3);
            out16[(i * 4 + 3) * 16] = (int16_t)((d1 - c1 + 3) >> 3);
        }
    }

    // ---- prediction ----
    // the edges of a block of n x n at (x, y) of a plane: above (with 4 more on the right for 4x4), left, corner
    struct Edge {
        uint8_t above[20], left[16], corner;
        bool has_above, has_left;
    };

    static void predict_big(int mode, uint8_t *dst, int stride, int n, const Edge &e) {
        int shift = n == 16 ? 4 : 3;
        for (int y = 0; y < n; y++)
            for (int x = 0; x < n; x++) {
                int v;
                switch (mode) {
                    case V_PRED: v = e.above[x]; break;
                    case H_PRED: v = e.left[y]; break;
                    case TM_PRED: v = clip(e.left[y] + e.above[x] - e.corner); break;
                    default: v = 0;
                }
                dst[y * stride + x] = (uint8_t)v;
            }
        if (mode != DC_PRED) return;
        int sum = 0, v;
        if (e.has_above && e.has_left) {
            for (int i = 0; i < n; i++) sum += e.above[i] + e.left[i];
            v = (sum + n) >> (shift + 1);
        } else if (e.has_above) {
            for (int i = 0; i < n; i++) sum += e.above[i];
            v = (sum + n / 2) >> shift;
        } else if (e.has_left) {
            for (int i = 0; i < n; i++) sum += e.left[i];
            v = (sum + n / 2) >> shift;
        } else v = 128;
        for (int y = 0; y < n; y++) memset(dst + y * stride, v, (size_t)n);
    }

    static uint8_t avg3(int x, int y, int z) { return (uint8_t)((x + 2 * y + z + 2) >> 2); }
    static uint8_t avg2(int x, int y) { return (uint8_t)((x + y + 1) >> 1); }

    static void predict_small(int mode, uint8_t *dst, int stride, const uint8_t *A, const uint8_t *L, uint8_t P) {
        uint8_t B[4][4];
        uint8_t E[9] = {L[3], L[2], L[1], L[0], P, A[0], A[1], A[2], A[3]};
        uint8_t Ap[9] = {P, A[0], A[1], A[2], A[3], A[4], A[5], A[6], A[7]};  // Ap[1 + i] = A[i]
        uint8_t Lp[5] = {P, L[0], L[1], L[2], L[3]};
        auto a3 = [&](int i) { return avg3(Ap[i], Ap[i + 1], Ap[i + 2]); };  // avg3p(A + i - 1 + 1)
        auto e3 = [&](int i) { return avg3(E[i - 1], E[i], E[i + 1]); };
        auto e2 = [&](int i) { return avg2(E[i], E[i + 1]); };
        switch (mode) {
            case B_DC: {
                int v = 4;
                for (int i = 0; i < 4; i++) v += A[i] + L[i];
                v >>= 3;
                for (auto &r : B) memset(r, v, 4);
                break;
            }
            case B_TM:
                for (int r = 0; r < 4; r++)
                    for (int c = 0; c < 4; c++) B[r][c] = clip(L[r] + A[c] - P);
                break;
            case B_VE:
                for (int c = 0; c < 4; c++) B[0][c] = B[1][c] = B[2][c] = B[3][c] = a3(c);  // avg3(A[c-1], A[c], A[c+1])
                break;
            case B_HE: {
                for (int r = 0; r < 3; r++) {
                    uint8_t v = avg3(Lp[r], Lp[r + 1], Lp[r + 2]);
                    memset(B[r], v, 4);
                }
                memset(B[3], avg3(L[2], L[3], L[3]), 4);
                break;
            }
            case B_LD:
                B[0][0] = avg3(A[0], A[1], A[2]);
                B[0][1] = B[1][0] = avg3(A[1], A[2], A[3]);
                B[0][2] = B[1][1] = B[2][0] = avg3(A[2], A[3], A[4]);
                B[0][3] = B[1][2] = B[2][1] = B[3][0] = avg3(A[3], A[4], A[5]);
                B[1][3] = B[2][2] = B[3][1] = avg3(A[4], A[5], A[6]);
                B[2][3] = B[3][2] = avg3(A[5], A[6], A[7]);
                B[3][3] = avg3(A[6], A[7], A[7]);
                break;
            case B_RD:
                B[3][0] = e3(1);
                B[3][1] = B[2][0] = e3(2);
                B[3][2] = B[2][1] = B[1][0] = e3(3);
                B[3][3] = B[2][2] = B[1][1] = B[0][0] = e3(4);
                B[2][3] = B[1][2] = B[0][1] = e3(5);
                B[1][3] = B[0][2] = e3(6);
                B[0][3] = e3(7);
                break;
            case B_VR:
                B[3][0] = e3(2);
                B[2][0] = e3(3);
                B[3][1] = B[1][0] = e3(4);
                B[2][1] = B[0][0] = e2(4);
                B[3][2] = B[1][1] = e3(5);
                B[2][2] = B[0][1] = e2(5);
                B[3][3] = B[1][2] = e3(6);
                B[2][3] = B[0][2] = e2(6);
                B[1][3] = e3(7);
                B[0][3] = e2(7);
                break;
            case B_VL:
                B[0][0] = avg2(A[0], A[1]);
                B[1][0] = avg3(A[0], A[1], A[2]);
                B[2][0] = B[0][1] = avg2(A[1], A[2]);
                B[1][1] = B[3][0] = avg3(A[1], A[2], A[3]);
                B[2][1] = B[0][2] = avg2(A[2], A[3]);
                B[3][1] = B[1][2] = avg3(A[2], A[3], A[4]);
                B[2][2] = B[0][3] = avg2(A[3], A[4]);
                B[3][2] = B[1][3] = avg3(A[3], A[4], A[5]);
                B[2][3] = avg3(A[4], A[5], A[6]);
                B[3][3] = avg3(A[5], A[6], A[7]);
                break;
            case B_HD:
                B[3][0] = e2(0);
                B[3][1] = e3(1);
                B[2][0] = B[3][2] = e2(1);
                B[2][1] = B[3][3] = e3(2);
                B[2][2] = B[1][0] = e2(2);
                B[2][3] = B[1][1] = e3(3);
                B[1][2] = B[0][0] = e2(3);
                B[1][3] = B[0][1] = e3(4);
                B[0][2] = e3(5);
                B[0][3] = e3(6);
                break;
            case B_HU:
                B[0][0] = avg2(L[0], L[1]);
                B[0][1] = avg3(L[0], L[1], L[2]);
                B[0][2] = B[1][0] = avg2(L[1], L[2]);
                B[0][3] = B[1][1] = avg3(L[1], L[2], L[3]);
                B[1][2] = B[2][0] = avg2(L[2], L[3]);
                B[1][3] = B[2][1] = avg3(L[2], L[3], L[3]);
                B[2][2] = B[2][3] = B[3][0] = B[3][1] = B[3][2] = B[3][3] = L[3];
                break;
        }
        for (int r = 0; r < 4; r++) memcpy(dst + r * stride, B[r], 4);
    }

    Edge edge(const std::vector<uint8_t> &plane, int stride, int px, int py, int n, int mx, int my) const {
        Edge e;
        e.has_above = my > 0, e.has_left = mx > 0;
        if (my > 0) {
            const uint8_t *row = &plane[(size_t)(py - 1) * stride];
            for (int i = 0; i < n; i++) e.above[i] = row[px + i];
            e.corner = mx > 0 ? row[px - 1] : 129;
        } else {
            memset(e.above, 127, sizeof e.above);
            e.corner = 127;
        }
        if (mx > 0)
            for (int i = 0; i < n; i++) e.left[i] = plane[(size_t)(py + i) * stride + px - 1];
        else memset(e.left, 129, sizeof e.left);
        return e;
    }

    bool macroblock(Bool &hb, Bool &tb, int mx, int my, uint8_t left_nz[9], int left_modes[4]) {
        int seg = 0;
        if (seg_on && seg_map) seg = tree(hb, SEG_TREE, seg_prob);
        bool skip = skip_on && hb.get(skip_prob);
        int ymode = tree(hb, YMODE_TREE, YMODE_PROB);
        int bmodes[16];
        int *above_modes = &top_modes[(size_t)mx * 4];
        if (ymode == B_PRED) {
            for (int i = 0; i < 16; i++) {
                int a = i < 4 ? above_modes[i] : bmodes[i - 4];
                int l = (i & 3) == 0 ? left_modes[i >> 2] : bmodes[i - 1];
                bmodes[i] = tree(hb, BMODE_TREE, KF_BMODE_PROB[a][l]);
            }
        } else {
            int implied = ymode == DC_PRED ? B_DC : ymode == V_PRED ? B_VE : ymode == H_PRED ? B_HE : B_TM;
            for (int &m : bmodes) m = implied;
        }
        for (int i = 0; i < 4; i++) above_modes[i] = bmodes[12 + i], left_modes[i] = bmodes[i * 4 + 3];
        int uvmode = tree(hb, UV_TREE, UV_PROB);

        // the coefficients
        int16_t coeff[25 * 16];
        memset(coeff, 0, sizeof coeff);
        uint8_t *tnz = &top_nz[(size_t)mx * 9];
        bool any = false;
        const Quant &q = quant[seg];
        if (!skip) {
            int first = 0;
            if (ymode != B_PRED) {  // the DC of the 16 Y blocks, apart
                int16_t dc[16] = {0};
                int ctx = tnz[8] + left_nz[8];
                int nz = coeffs(tb, 1, ctx, q.y2, 0, dc);
                tnz[8] = left_nz[8] = nz > 0;
                if (nz > 1) iwht(dc, coeff);
                else {
                    int v = (dc[0] + 3) >> 3;
                    for (int i = 0; i < 16; i++) coeff[i * 16] = (int16_t)v;
                }
                any |= nz > 0;
                first = 1;
            }
            int ytype = first ? 0 : 3;
            for (int y = 0; y < 4; y++)
                for (int x = 0; x < 4; x++) {
                    int ctx = tnz[x] + left_nz[y];
                    int nz = coeffs(tb, ytype, ctx, q.y1, first, coeff + (y * 4 + x) * 16);
                    tnz[x] = left_nz[y] = nz > first;
                    any |= nz > first;
                }
            for (int c = 0; c < 2; c++)  // U, then V
                for (int y = 0; y < 2; y++)
                    for (int x = 0; x < 2; x++) {
                        int ctx = tnz[4 + c * 2 + x] + left_nz[4 + c * 2 + y];
                        int nz = coeffs(tb, 2, ctx, q.uv, 0, coeff + (16 + c * 4 + y * 2 + x) * 16);
                        tnz[4 + c * 2 + x] = left_nz[4 + c * 2 + y] = nz > 0;
                        any |= nz > 0;
                    }
        } else {
            for (int i = 0; i < 8; i++) tnz[i] = left_nz[i] = 0;
            if (ymode != B_PRED) tnz[8] = left_nz[8] = 0;
        }

        // prediction and residue
        int px = mx * 16, py = my * 16;
        uint8_t *ydst = &Y[(size_t)py * ys + px];
        if (ymode == B_PRED) {
            // the 4 pixels above and to the right of the macroblock serve the right column of sub-blocks
            uint8_t tr[4];
            if (my == 0) memset(tr, 127, 4);
            else if (mx == mbw - 1) memset(tr, Y[(size_t)(py - 1) * ys + px + 15], 4);
            else memcpy(tr, &Y[(size_t)(py - 1) * ys + px + 16], 4);
            for (int i = 0; i < 16; i++) {
                int bx = (i & 3) * 4, by = (i >> 2) * 4;
                uint8_t A[8], L[4], P;
                int ax = px + bx, ay = py + by;
                if (ay == 0) memset(A, 127, 8);
                else {
                    for (int k = 0; k < 4; k++) A[k] = Y[(size_t)(ay - 1) * ys + ax + k];
                    if ((i & 3) == 3) memcpy(A + 4, tr, 4);
                    else if (by == 0) {
                        for (int k = 0; k < 4; k++) A[4 + k] = Y[(size_t)(ay - 1) * ys + ax + 4 + k];
                    } else
                        for (int k = 0; k < 4; k++) A[4 + k] = Y[(size_t)(ay - 1) * ys + ax + 4 + k];
                }
                if (ay == 0 && (i & 3) == 3 && my > 0) memcpy(A + 4, tr, 4);
                if (ax == 0) memset(L, 129, 4);
                else
                    for (int k = 0; k < 4; k++) L[k] = Y[(size_t)(ay + k) * ys + ax - 1];
                if (ay == 0) P = 127;
                else if (ax == 0) P = 129;
                else P = Y[(size_t)(ay - 1) * ys + ax - 1];
                uint8_t *dst = ydst + by * ys + bx;
                predict_small(bmodes[i], dst, ys, A, L, P);
                idct_add(coeff + i * 16, dst, ys);
            }
        } else {
            Edge e = edge(Y, ys, px, py, 16, mx, my);
            predict_big(ymode, ydst, ys, 16, e);
            for (int i = 0; i < 16; i++) idct_add(coeff + i * 16, ydst + (i >> 2) * 4 * ys + (i & 3) * 4, ys);
        }
        for (int c = 0; c < 2; c++) {
            std::vector<uint8_t> &pl = c ? V : U;
            int cx = mx * 8, cy = my * 8;
            Edge e = edge(pl, uvs, cx, cy, 8, mx, my);
            uint8_t *dst = &pl[(size_t)cy * uvs + cx];
            predict_big(uvmode, dst, uvs, 8, e);
            for (int i = 0; i < 4; i++) idct_add(coeff + (16 + c * 4 + i) * 16, dst + (i >> 1) * 4 * uvs + (i & 1) * 4, uvs);
        }

        // how strong the loop filter is here
        Info &f = info[(size_t)my * mbw + mx];
        int lv = level;
        if (seg_on) {
            lv = seg_lf[seg];
            if (!seg_abs) lv += level;
        }
        if (lf_delta) {
            lv += ref_delta[0];
            if (ymode == B_PRED) lv += mode_delta[0];
        }
        lv = lv < 0 ? 0 : lv > 63 ? 63 : lv;
        if (lv > 0) {
            int il = lv;
            if (sharpness > 0) {
                il >>= sharpness > 4 ? 2 : 1;
                if (il > 9 - sharpness) il = 9 - sharpness;
            }
            if (il < 1) il = 1;
            f.ilevel = (uint8_t)il;
            f.limit = (uint8_t)(2 * lv + il);
            f.hev = (uint8_t)(lv >= 40 ? 2 : lv >= 15 ? 1 : 0);
        } else f.limit = 0;
        f.inner = ymode == B_PRED || any;
        return true;
    }

    // ---- loop filter, after the whole frame (prediction uses what was not filtered) ----
    static int s8(int v) { return v < -128 ? -128 : v > 127 ? 127 : v; }
    static int u2s(uint8_t v) { return (int)v - 128; }
    static uint8_t s2u(int v) { return (uint8_t)(s8(v) + 128); }

    static int common(bool outer, uint8_t *P1, uint8_t *P0, uint8_t *Q0, uint8_t *Q1) {
        int p1 = u2s(*P1), p0 = u2s(*P0), q0 = u2s(*Q0), q1 = u2s(*Q1);
        int a = s8((outer ? s8(p1 - q1) : 0) + 3 * (q0 - p0));
        int b = s8(a + 3) >> 3;
        a = s8(a + 4) >> 3;
        *Q0 = s2u(q0 - a);
        *P0 = s2u(p0 + b);
        return a;
    }

    // a segment across an edge: p[-4 * step] ... p[3 * step], the edge between p[-step] and p[0]
    static void simple(uint8_t *p, int step, int limit) {
        uint8_t *P1 = p - 2 * step, *P0 = p - step, *Q0 = p, *Q1 = p + step;
        if (std::abs(*P0 - *Q0) * 2 + std::abs(*P1 - *Q1) / 2 <= limit) common(true, P1, P0, Q0, Q1);
    }

    static bool filter_yes(int I, int E, const uint8_t *p, int step) {
        int p3 = p[-4 * step], p2 = p[-3 * step], p1 = p[-2 * step], p0 = p[-step], q0 = p[0], q1 = p[step], q2 = p[2 * step], q3 = p[3 * step];
        return std::abs(p0 - q0) * 2 + std::abs(p1 - q1) / 2 <= E && std::abs(p3 - p2) <= I && std::abs(p2 - p1) <= I && std::abs(p1 - p0) <= I &&
               std::abs(q3 - q2) <= I && std::abs(q2 - q1) <= I && std::abs(q1 - q0) <= I;
    }

    static bool hev(int t, const uint8_t *p, int step) { return std::abs(p[-2 * step] - p[-step]) > t || std::abs(p[step] - p[0]) > t; }

    static void subblock(uint8_t *p, int step, int E, int I, int hv_t) {
        if (!filter_yes(I, E, p, step)) return;
        bool hv = hev(hv_t, p, step);
        int p1 = u2s(p[-2 * step]), q1 = u2s(p[step]);
        int a = (common(hv, p - 2 * step, p - step, p, p + step) + 1) >> 1;
        if (!hv) {
            p[step] = s2u(q1 - a);
            p[-2 * step] = s2u(p1 + a);
        }
    }

    static void mbedge(uint8_t *p, int step, int E, int I, int hv_t) {
        if (!filter_yes(I, E, p, step)) return;
        if (hev(hv_t, p, step)) {
            common(true, p - 2 * step, p - step, p, p + step);
            return;
        }
        int p2 = u2s(p[-3 * step]), p1 = u2s(p[-2 * step]), p0 = u2s(p[-step]), q0 = u2s(p[0]), q1 = u2s(p[step]), q2 = u2s(p[2 * step]);
        int w = s8(s8(p1 - q1) + 3 * (q0 - p0));
        int a = s8((27 * w + 63) >> 7);
        p[0] = s2u(q0 - a), p[-step] = s2u(p0 + a);
        a = s8((18 * w + 63) >> 7);
        p[step] = s2u(q1 - a), p[-2 * step] = s2u(p1 + a);
        a = s8((9 * w + 63) >> 7);
        p[2 * step] = s2u(q2 - a), p[-3 * step] = s2u(p2 + a);
    }

    // n pixels along an edge at p (the first pixel after it); across: the step between the two sides
    template <class F>
    static void along(uint8_t *p, int n, int along_step, int across, F f) {
        for (int i = 0; i < n; i++) f(p + i * along_step, across);
    }

    void filter_frame() {
        for (int my = 0; my < mbh; my++)
            for (int mx = 0; mx < mbw; mx++) {
                const Info &f = info[(size_t)my * mbw + mx];
                if (!f.limit) continue;
                int mbE = f.limit + 4, subE = f.limit, I = f.ilevel, ht = f.hev;
                uint8_t *y = &Y[(size_t)my * 16 * ys + mx * 16];
                if (filter_simple) {
                    if (mx > 0) along(y, 16, ys, 1, [&](uint8_t *p, int s) { simple(p, s, mbE); });
                    if (f.inner)
                        for (int k = 4; k < 16; k += 4) along(y + k, 16, ys, 1, [&](uint8_t *p, int s) { simple(p, s, subE); });
                    if (my > 0) along(y, 16, 1, ys, [&](uint8_t *p, int s) { simple(p, s, mbE); });
                    if (f.inner)
                        for (int k = 4; k < 16; k += 4) along(y + k * ys, 16, 1, ys, [&](uint8_t *p, int s) { simple(p, s, subE); });
                    continue;
                }
                uint8_t *u = &U[(size_t)my * 8 * uvs + mx * 8], *v = &V[(size_t)my * 8 * uvs + mx * 8];
                auto mbf = [&](uint8_t *p, int s) { mbedge(p, s, mbE, I, ht); };
                auto sbf = [&](uint8_t *p, int s) { subblock(p, s, subE, I, ht); };
                if (mx > 0) {
                    along(y, 16, ys, 1, mbf);
                    along(u, 8, uvs, 1, mbf);
                    along(v, 8, uvs, 1, mbf);
                }
                if (f.inner) {
                    for (int k = 4; k < 16; k += 4) along(y + k, 16, ys, 1, sbf);
                    along(u + 4, 8, uvs, 1, sbf);
                    along(v + 4, 8, uvs, 1, sbf);
                }
                if (my > 0) {
                    along(y, 16, 1, ys, mbf);
                    along(u, 8, 1, uvs, mbf);
                    along(v, 8, 1, uvs, mbf);
                }
                if (f.inner) {
                    for (int k = 4; k < 16; k += 4) along(y + k * ys, 16, 1, ys, sbf);
                    along(u + 4 * uvs, 8, 1, uvs, sbf);
                    along(v + 4 * uvs, 8, 1, uvs, sbf);
                }
            }
    }
};

// VP8 to RGBA (BT.601), each chroma sample spread over its 2 x 2 pixels
void to_rgba(const Lossy &d, Image &out) {
    out.w = d.w, out.h = d.h;
    out.rgba.resize((size_t)d.w * d.h * 4);
    for (int y = 0; y < d.h; y++)
        for (int x = 0; x < d.w; x++) {
            int Y = d.Y[(size_t)y * d.ys + x] - 16, U = d.U[(size_t)(y >> 1) * d.uvs + (x >> 1)] - 128, V = d.V[(size_t)(y >> 1) * d.uvs + (x >> 1)] - 128;
            uint8_t *o = &out.rgba[((size_t)y * d.w + x) * 4];
            o[0] = clip((298 * Y + 409 * V + 128) >> 8);
            o[1] = clip((298 * Y - 100 * U - 208 * V + 128) >> 8);
            o[2] = clip((298 * Y + 516 * U + 128) >> 8);
            o[3] = 255;
        }
}

// the ALPH chunk: raw or lossless, then unfiltered
bool alpha(const uint8_t *d, size_t n, Image &img, std::string *err) {
    if (n < 1) return fail(err, "ALPH vazio");
    int comp = d[0] & 3, filt = (d[0] >> 2) & 3;
    int w = img.w, h = img.h;
    std::vector<uint8_t> a;
    if (comp == 0) {
        if (n - 1 < (size_t)w * h) return fail(err, "ALPH cortado");
        a.assign(d + 1, d + 1 + (size_t)w * h);
    } else if (comp == 1) {
        Lossless l(d + 1, n - 1);
        if (!l.green(w, h, a)) return fail(err, "ALPH inválido");
    } else return fail(err, "ALPH: compressão");
    if (filt)
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                size_t i = (size_t)y * w + x;
                int pred;
                if (y == 0 && x == 0) pred = 0;
                else if (y == 0) pred = a[i - 1];
                else if (x == 0) pred = a[i - (size_t)w];
                else if (filt == 1) pred = a[i - 1];
                else if (filt == 2) pred = a[i - (size_t)w];
                else pred = std::max(0, std::min(255, a[i - 1] + a[i - (size_t)w] - a[i - (size_t)w - 1]));
                a[i] = (uint8_t)(a[i] + pred);
            }
    for (size_t i = 0; i < a.size(); i++) img.rgba[i * 4 + 3] = a[i];
    return true;
}

}  // namespace

bool decode_webp(const std::string &s, Image &out, std::string *err) {
    const uint8_t *d = (const uint8_t *)s.data();
    size_t n = s.size();
    if (n < 20 || memcmp(d, "RIFF", 4) != 0 || memcmp(d + 8, "WEBP", 4) != 0) return fail(err, "não é WebP");
    size_t end = std::min(n, (size_t)le32(d + 4) + 8);
    const uint8_t *alph = nullptr;
    size_t alph_n = 0;
    int canvas_w = 0, canvas_h = 0;  // VP8X: the size of the whole picture (an animation draws frames into it)
    for (size_t at = 12; at + 8 <= end;) {
        const uint8_t *c = d + at;
        size_t sz = le32(c + 4);
        if (sz > end - at - 8) sz = end - at - 8;
        const uint8_t *body = c + 8;
        if (memcmp(c, "VP8X", 4) == 0 && sz >= 10) canvas_w = (int)le24(body + 4) + 1, canvas_h = (int)le24(body + 7) + 1;
        if (memcmp(c, "ANMF", 4) == 0 && sz > 16) {  // an animation: its first frame, in its place
            for (size_t k = 16; k + 8 <= sz;) {
                const uint8_t *cc = body + k;
                size_t csz = std::min((size_t)le32(cc + 4), sz - k - 8);
                if (memcmp(cc, "ALPH", 4) == 0) alph = cc + 8, alph_n = csz;
                if (memcmp(cc, "VP8 ", 4) == 0 || memcmp(cc, "VP8L", 4) == 0) {
                    std::string inner = std::string("RIFF") + std::string(4, '\0') + "WEBP";
                    if (alph) inner += std::string((const char *)alph - 8, alph_n + 8 + (alph_n & 1));
                    inner += std::string((const char *)cc, csz + 8);
                    uint32_t total = (uint32_t)inner.size() - 8;
                    for (int b = 0; b < 4; b++) inner[(size_t)4 + b] = (char)(total >> (8 * b));
                    Image frame;
                    if (!decode_webp(inner, frame, err)) return false;
                    int fx = (int)le24(body) * 2, fy = (int)le24(body + 3) * 2;
                    if (!size_ok(canvas_w, canvas_h) || (fx == 0 && fy == 0 && frame.w == canvas_w && frame.h == canvas_h)) {
                        out = std::move(frame);
                        return true;
                    }
                    out.w = canvas_w, out.h = canvas_h;
                    out.rgba.assign((size_t)canvas_w * canvas_h * 4, 0);
                    for (int y = 0; y < frame.h && fy + y < canvas_h; y++)
                        for (int x = 0; x < frame.w && fx + x < canvas_w; x++)
                            memcpy(&out.rgba[((size_t)(fy + y) * canvas_w + fx + x) * 4], &frame.rgba[((size_t)y * frame.w + x) * 4], 4);
                    return true;
                }
                k += 8 + csz + (csz & 1);
            }
            return fail(err, "WebP animado sem quadro");
        }
        if (memcmp(c, "ALPH", 4) == 0) alph = body, alph_n = sz;
        if (memcmp(c, "VP8L", 4) == 0) {
            Lossless l(body, sz);
            if (!l.image(out)) return fail(err, l.why.empty() ? "VP8L inválido" : l.why.c_str());
            return true;
        }
        if (memcmp(c, "VP8 ", 4) == 0) {
            Lossy l;
            if (!l.decode(body, sz)) return fail(err, l.why.empty() ? "VP8 inválido" : l.why.c_str());
            to_rgba(l, out);
            if (alph && !alpha(alph, alph_n, out, err)) {
                for (size_t i = 0; i < out.rgba.size(); i += 4) out.rgba[i + 3] = 255;  // the picture without its alpha is better than none
            }
            return true;
        }
        at += 8 + sz + (sz & 1);
    }
    return fail(err, "WebP sem imagem");
}

}  // namespace web
