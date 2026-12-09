// Shield GL (sgl): the software pipeline. See sgl.h.
#include "sgl.h"
#include <zlib.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <map>
#include <vector>

namespace sgl {

namespace {

const float PI = 3.14159265358979f;

struct M4 {
    float m[16];
};

M4 identity() {
    M4 r{};
    r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1;
    return r;
}

M4 mul(const M4 &a, const M4 &b) {
    M4 r;
    for (int c = 0; c < 4; c++)
        for (int w = 0; w < 4; w++) {
            float s = 0;
            for (int k = 0; k < 4; k++) s += a.m[k * 4 + w] * b.m[c * 4 + k];
            r.m[c * 4 + w] = s;
        }
    return r;
}

void apply(const M4 &a, const float v[4], float o[4]) {
    for (int i = 0; i < 4; i++) o[i] = a.m[i] * v[0] + a.m[4 + i] * v[1] + a.m[8 + i] * v[2] + a.m[12 + i] * v[3];
}

struct Light {
    bool on = false;
    float pos[4] = {0, 0, 1, 0};  // in eye space (transformed when given)
    float amb[4] = {0, 0, 0, 1}, dif[4] = {1, 1, 1, 1}, spe[4] = {1, 1, 1, 1};
};

struct Material {
    float amb[4] = {0.2f, 0.2f, 0.2f, 1}, dif[4] = {0.8f, 0.8f, 0.8f, 1}, spe[4] = {0, 0, 0, 1}, emi[4] = {0, 0, 0, 1};
    float shin = 0;
};

struct Texture {
    int w = 0, h = 0;
    std::vector<uint32_t> px;
    bool linear = true;
};

// a vertex after transformation and lighting
struct Vert {
    float c[4];      // clip space
    float col[4];    // lit color
    float st[2];
    float fog;       // 1 = no fog
};

// a vertex on the screen: attributes divided by w, for perspective correct interpolation
struct SVert {
    float x, y, z, iw;
    float a[7];  // r g b a s t fog, times iw
};

enum Op { O_BEGIN, O_END, O_VERTEX, O_COLOR, O_NORMAL, O_TEX, O_MATERIAL, O_TRANSLATE, O_ROTATE, O_SCALE, O_PUSH, O_POP, O_SHADE, O_BIND };
struct Rec {
    int op, p;
    float v[4];
};

}  // namespace

struct Context {
    int w, h;
    std::vector<uint32_t> color;
    std::vector<float> depth;
    int vx = 0, vy = 0, vw, vh;
    float clear[4] = {0, 0, 0, 0};
    int caps = 0, shade = SMOOTH, cull = BACK;
    float line = 1, point = 1;
    float fog_start = 0, fog_end = 1, fogc[3] = {0, 0, 0};
    int mode = MODELVIEW;
    std::vector<M4> stack[2];
    // current attributes
    float col[4] = {1, 1, 1, 1}, nor[3] = {0, 0, 1}, st[2] = {0, 0};
    Light lights[2];
    float global_amb[4] = {0.2f, 0.2f, 0.2f, 1};
    Material mat;
    std::map<unsigned, Texture> tex;
    unsigned bound = 0, next_tex = 1;
    std::map<unsigned, std::vector<Rec>> lists;
    unsigned next_list = 1, recording = 0;
    // primitive being built
    int prim = -1;
    std::vector<Vert> verts;
    uint64_t tris = 0;
    Context(int W, int H) : w(W), h(H), color((size_t)W * H), depth((size_t)W * H, 1.f), vw(W), vh(H) {
        stack[0].push_back(identity());
        stack[1].push_back(identity());
        lights[0].dif[0] = lights[0].dif[1] = lights[0].dif[2] = 1;
        lights[1].dif[0] = lights[1].dif[1] = lights[1].dif[2] = 0;
        lights[1].spe[0] = lights[1].spe[1] = lights[1].spe[2] = 0;
    }
};

namespace {

Context *C = nullptr;

M4 &top() { return C->stack[C->mode].back(); }

bool rec(int op, float a = 0, float b = 0, float c = 0, float d = 0, int p = 0) {
    if (!C->recording) return false;
    C->lists[C->recording].push_back({op, p, {a, b, c, d}});
    return true;
}

uint32_t pack(float r, float g, float b, float a) {
    auto q = [](float v) { return (uint32_t)(std::min(1.f, std::max(0.f, v)) * 255.f + 0.5f); };
    return q(r) | q(g) << 8 | q(b) << 16 | q(a) << 24;
}

// ---------- lighting (in eye space) ----------

void lit(const float eye[4], const float n[3], const float base[4], float out[4]) {
    const Material &m = C->mat;
    bool cm = C->caps & COLOR_MATERIAL;
    const float *amb = cm ? base : m.amb, *dif = cm ? base : m.dif;
    for (int i = 0; i < 3; i++) out[i] = m.emi[i] + C->global_amb[i] * amb[i];
    out[3] = dif[3];
    for (int k = 0; k < 2; k++) {
        const Light &L = C->lights[k];
        if (!(C->caps & (LIGHT0 << k))) continue;
        float l[3];
        if (L.pos[3] == 0) l[0] = L.pos[0], l[1] = L.pos[1], l[2] = L.pos[2];
        else
            for (int i = 0; i < 3; i++) l[i] = L.pos[i] / L.pos[3] - eye[i];
        float ll = std::sqrt(l[0] * l[0] + l[1] * l[1] + l[2] * l[2]);
        if (ll > 0) l[0] /= ll, l[1] /= ll, l[2] /= ll;
        float d = n[0] * l[0] + n[1] * l[1] + n[2] * l[2];
        for (int i = 0; i < 3; i++) out[i] += L.amb[i] * amb[i];
        if (d <= 0) continue;
        for (int i = 0; i < 3; i++) out[i] += d * L.dif[i] * dif[i];
        if (m.shin > 0 || m.spe[0] + m.spe[1] + m.spe[2] > 0) {
            float hv[3] = {l[0], l[1], l[2] + 1};  // viewer far away, looking down -z
            float hl = std::sqrt(hv[0] * hv[0] + hv[1] * hv[1] + hv[2] * hv[2]);
            float s = hl > 0 ? (n[0] * hv[0] + n[1] * hv[1] + n[2] * hv[2]) / hl : 0;
            if (s > 0) {
                s = std::pow(s, std::max(1.f, m.shin));
                for (int i = 0; i < 3; i++) out[i] += s * L.spe[i] * m.spe[i];
            }
        }
    }
}

// ---------- rasterization ----------

void plot(int x, int y, float z, const float a[4]) {
    size_t i = (size_t)y * C->w + x;
    if ((C->caps & DEPTH_TEST)) {
        if (z >= C->depth[i]) return;
        C->depth[i] = z;
    }
    float r = a[0], g = a[1], b = a[2], al = a[3];
    if ((C->caps & BLEND) && al < 1) {
        uint32_t d = C->color[i];
        r = r * al + (d & 255) / 255.f * (1 - al);
        g = g * al + (d >> 8 & 255) / 255.f * (1 - al);
        b = b * al + (d >> 16 & 255) / 255.f * (1 - al);
        al = std::max(al, (d >> 24) / 255.f);
    }
    C->color[i] = pack(r, g, b, al);
}

void texel(const Texture &t, float s, float u, float out[4]) {
    float x = s * t.w - 0.5f, y = u * t.h - 0.5f;
    auto at = [&](int i, int j, float o[4]) {
        i %= t.w, j %= t.h;
        if (i < 0) i += t.w;
        if (j < 0) j += t.h;
        uint32_t p = t.px[(size_t)j * t.w + i];
        o[0] = (p & 255) / 255.f, o[1] = (p >> 8 & 255) / 255.f, o[2] = (p >> 16 & 255) / 255.f, o[3] = (p >> 24) / 255.f;
    };
    if (!t.linear) {
        at((int)std::floor(x + 0.5f), (int)std::floor(y + 0.5f), out);
        return;
    }
    int x0 = (int)std::floor(x), y0 = (int)std::floor(y);
    float fx = x - x0, fy = y - y0, a[4], b[4], c[4], d[4];
    at(x0, y0, a), at(x0 + 1, y0, b), at(x0, y0 + 1, c), at(x0 + 1, y0 + 1, d);
    for (int k = 0; k < 4; k++) out[k] = (a[k] * (1 - fx) + b[k] * fx) * (1 - fy) + (c[k] * (1 - fx) + d[k] * fx) * fy;
}

// final color of a fragment from its interpolated attributes
void shade_frag(const float at[7], float out[4]) {
    for (int k = 0; k < 4; k++) out[k] = at[k];
    if ((C->caps & TEXTURE_2D) && C->bound) {
        auto it = C->tex.find(C->bound);
        if (it != C->tex.end() && it->second.w) {
            float t[4];
            texel(it->second, at[4], at[5], t);
            for (int k = 0; k < 4; k++) out[k] *= t[k];
        }
    }
    if (C->caps & FOG) {
        float f = std::min(1.f, std::max(0.f, at[6]));
        for (int k = 0; k < 3; k++) out[k] = out[k] * f + C->fogc[k] * (1 - f);
    }
}

SVert to_screen(const Vert &v) {
    SVert s;
    float iw = 1.f / v.c[3];
    s.x = C->vx + (v.c[0] * iw + 1) * 0.5f * C->vw;
    s.y = (C->h - C->vy - C->vh) + (1 - v.c[1] * iw) * 0.5f * C->vh;  // row 0 is the top
    s.z = (v.c[2] * iw + 1) * 0.5f;
    s.iw = iw;
    float a[7] = {v.col[0], v.col[1], v.col[2], v.col[3], v.st[0], v.st[1], v.fog};
    for (int k = 0; k < 7; k++) s.a[k] = a[k] * iw;
    return s;
}

void raster(SVert a, SVert b, SVert c, const float *flat) {
    float area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
    if (area == 0 || !std::isfinite(area)) return;
    // counter-clockwise in OpenGL (y up) is clockwise here (y down): negative area is the front
    bool front = area < 0;
    if ((C->caps & CULL_FACE) && front == (C->cull == FRONT)) return;
    if (area < 0) {
        std::swap(b, c);
        area = -area;
    }
    int x0 = std::max({0, C->vx, (int)std::floor(std::min({a.x, b.x, c.x}))});
    int x1 = std::min({C->w - 1, C->vx + C->vw - 1, (int)std::ceil(std::max({a.x, b.x, c.x}))});
    int ytop = C->h - C->vy - C->vh;
    int y0 = std::max({0, ytop, (int)std::floor(std::min({a.y, b.y, c.y}))});
    int y1 = std::min({C->h - 1, ytop + C->vh - 1, (int)std::ceil(std::max({a.y, b.y, c.y}))});
    if (x0 > x1 || y0 > y1) return;
    C->tris++;
    // edge functions: e(p) = (q1 - q0) x (p - q0); top-left rule through a small bias on the other edges
    auto bias = [](const SVert &p, const SVert &q) {
        float dx = q.x - p.x, dy = q.y - p.y;
        return (dy < 0 || (dy == 0 && dx > 0)) ? 0.f : -1e-6f;
    };
    const SVert *V[3] = {&a, &b, &c};
    float A[3], B[3], Cc[3], bi[3];
    for (int k = 0; k < 3; k++) {
        const SVert &p = *V[(k + 1) % 3], &q = *V[(k + 2) % 3];
        A[k] = -(q.y - p.y);  // weight of vertex k: edge opposite to it
        B[k] = q.x - p.x;
        Cc[k] = (q.y - p.y) * p.x - (q.x - p.x) * p.y;
        bi[k] = bias(p, q);
    }
    // the weights grow toward the inside: flip the signs if needed so that inside is positive
    float s = A[0] * a.x + B[0] * a.y + Cc[0] < 0 ? -1.f : 1.f;
    for (int k = 0; k < 3; k++) A[k] *= s, B[k] *= s, Cc[k] *= s;
    float inv = 1.f / (A[0] * a.x + B[0] * a.y + Cc[0]);
    for (int y = y0; y <= y1; y++) {
        float py = y + 0.5f;
        float w[3];
        for (int k = 0; k < 3; k++) w[k] = A[k] * (x0 + 0.5f) + B[k] * py + Cc[k];
        for (int x = x0; x <= x1; x++, w[0] += A[0], w[1] += A[1], w[2] += A[2]) {
            if (w[0] + bi[0] < 0 || w[1] + bi[1] < 0 || w[2] + bi[2] < 0) continue;
            float l0 = w[0] * inv, l1 = w[1] * inv, l2 = w[2] * inv;
            float z = l0 * a.z + l1 * b.z + l2 * c.z;
            if (z < 0 || z > 1) continue;
            size_t i = (size_t)y * C->w + x;
            if ((C->caps & DEPTH_TEST) && z >= C->depth[i]) continue;
            float iw = l0 * a.iw + l1 * b.iw + l2 * c.iw, at[7], out[4];
            for (int k = 0; k < 7; k++) at[k] = (l0 * a.a[k] + l1 * b.a[k] + l2 * c.a[k]) / iw;
            if (flat)
                for (int k = 0; k < 4; k++) at[k] = flat[k];
            shade_frag(at, out);
            plot(x, y, z, out);
        }
    }
}

// clips a triangle against the near plane (z > -w) and draws it
void triangle(const Vert &a, const Vert &b, const Vert &c) {
    const float *flat = C->shade == FLAT ? c.col : nullptr;
    float flatc[4];
    if (flat) memcpy(flatc, flat, sizeof flatc), flat = flatc;
    Vert in[3] = {a, b, c}, out[4];
    int n = 0;
    auto dist = [](const Vert &v) { return v.c[2] + v.c[3] - 1e-5f; };
    for (int i = 0; i < 3; i++) {
        const Vert &p = in[i], &q = in[(i + 1) % 3];
        float dp = dist(p), dq = dist(q);
        if (dp >= 0) out[n++] = p;
        if ((dp >= 0) != (dq >= 0)) {
            float t = dp / (dp - dq);
            Vert m;
            for (int k = 0; k < 4; k++) m.c[k] = p.c[k] + (q.c[k] - p.c[k]) * t, m.col[k] = p.col[k] + (q.col[k] - p.col[k]) * t;
            for (int k = 0; k < 2; k++) m.st[k] = p.st[k] + (q.st[k] - p.st[k]) * t;
            m.fog = p.fog + (q.fog - p.fog) * t;
            out[n++] = m;
        }
    }
    if (n < 3) return;
    SVert s[4];
    for (int i = 0; i < n; i++) {
        if (out[i].c[3] <= 0) return;
        s[i] = to_screen(out[i]);
    }
    for (int i = 1; i + 1 < n; i++) raster(s[0], s[i], s[i + 1], flat);
}

void line(const Vert &a, const Vert &b) {
    if (a.c[2] + a.c[3] < 0 || b.c[2] + b.c[3] < 0 || a.c[3] <= 0 || b.c[3] <= 0) return;  // behind: not drawn
    SVert p = to_screen(a), q = to_screen(b);
    float dx = q.x - p.x, dy = q.y - p.y;
    int steps = (int)std::max(std::fabs(dx), std::fabs(dy)) + 1;
    int half = std::max(0, (int)(C->line / 2));
    for (int i = 0; i <= steps; i++) {
        float t = (float)i / steps, x = p.x + dx * t, y = p.y + dy * t, z = p.z + (q.z - p.z) * t;
        float iw = p.iw + (q.iw - p.iw) * t, at[7], out[4];
        for (int k = 0; k < 7; k++) at[k] = (p.a[k] + (q.a[k] - p.a[k]) * t) / iw;
        shade_frag(at, out);
        for (int oy = -half; oy <= half; oy++)
            for (int ox = -half; ox <= half; ox++) {
                int px = (int)x + ox, py = (int)y + oy;
                if (px >= 0 && py >= 0 && px < C->w && py < C->h && z >= 0 && z <= 1) plot(px, py, z, out);
            }
    }
}

void point(const Vert &v) {
    if (v.c[3] <= 0 || v.c[2] + v.c[3] < 0) return;
    SVert p = to_screen(v);
    float at[7], out[4];
    for (int k = 0; k < 7; k++) at[k] = p.a[k] / p.iw;
    shade_frag(at, out);
    int r = std::max(0, (int)(C->point / 2));
    for (int oy = -r; oy <= r; oy++)
        for (int ox = -r; ox <= r; ox++) {
            int px = (int)p.x + ox, py = (int)p.y + oy;
            if (px >= 0 && py >= 0 && px < C->w && py < C->h) plot(px, py, p.z, out);
        }
}

void flush_prim() {
    auto &v = C->verts;
    size_t n = v.size();
    switch (C->prim) {
        case POINTS:
            for (auto &x : v) point(x);
            break;
        case LINES:
            for (size_t i = 0; i + 1 < n; i += 2) line(v[i], v[i + 1]);
            break;
        case LINE_STRIP:
        case LINE_LOOP:
            for (size_t i = 0; i + 1 < n; i++) line(v[i], v[i + 1]);
            if (C->prim == LINE_LOOP && n > 2) line(v[n - 1], v[0]);
            break;
        case TRIANGLES:
            for (size_t i = 0; i + 2 < n; i += 3) triangle(v[i], v[i + 1], v[i + 2]);
            break;
        case TRIANGLE_STRIP:
            for (size_t i = 0; i + 2 < n; i++)
                if (i % 2 == 0) triangle(v[i], v[i + 1], v[i + 2]);
                else triangle(v[i + 1], v[i], v[i + 2]);
            break;
        case TRIANGLE_FAN:
        case POLYGON:
            for (size_t i = 1; i + 1 < n; i++) triangle(v[0], v[i], v[i + 1]);
            break;
        case QUADS:
            for (size_t i = 0; i + 3 < n; i += 4) {
                triangle(v[i], v[i + 1], v[i + 2]);
                triangle(v[i], v[i + 2], v[i + 3]);
            }
            break;
        case QUAD_STRIP:
            for (size_t i = 0; i + 3 < n; i += 2) {
                triangle(v[i], v[i + 1], v[i + 3]);
                triangle(v[i], v[i + 3], v[i + 2]);
            }
            break;
    }
    v.clear();
}

const unsigned char FONT[][7] = {
    {0, 0, 0, 0, 0, 0, 0}, {4, 4, 4, 4, 4, 0, 4}, {10, 10, 0, 0, 0, 0, 0}, {10, 31, 10, 10, 31, 10, 0},
    {4, 15, 20, 14, 5, 30, 4}, {24, 25, 2, 4, 8, 19, 3}, {12, 18, 20, 8, 21, 18, 13}, {4, 4, 0, 0, 0, 0, 0},
    {2, 4, 8, 8, 8, 4, 2}, {8, 4, 2, 2, 2, 4, 8}, {0, 4, 21, 14, 21, 4, 0}, {0, 4, 4, 31, 4, 4, 0},
    {0, 0, 0, 0, 12, 4, 8}, {0, 0, 0, 31, 0, 0, 0}, {0, 0, 0, 0, 0, 12, 12}, {0, 1, 2, 4, 8, 16, 0},
    {14, 17, 19, 21, 25, 17, 14}, {4, 12, 4, 4, 4, 4, 14}, {14, 17, 1, 2, 4, 8, 31}, {31, 2, 4, 2, 1, 17, 14},
    {2, 6, 10, 18, 31, 2, 2}, {31, 16, 30, 1, 1, 17, 14}, {6, 8, 16, 30, 17, 17, 14}, {31, 1, 2, 4, 8, 8, 8},
    {14, 17, 17, 14, 17, 17, 14}, {14, 17, 17, 15, 1, 2, 12}, {0, 12, 12, 0, 12, 12, 0}, {0, 12, 12, 0, 12, 4, 8},
    {2, 4, 8, 16, 8, 4, 2}, {0, 0, 31, 0, 31, 0, 0}, {8, 4, 2, 1, 2, 4, 8}, {14, 17, 1, 2, 4, 0, 4},
    {14, 17, 1, 13, 21, 21, 14}, {14, 17, 17, 17, 31, 17, 17}, {30, 17, 17, 30, 17, 17, 30}, {14, 17, 16, 16, 16, 17, 14},
    {28, 18, 17, 17, 17, 18, 28}, {31, 16, 16, 30, 16, 16, 31}, {31, 16, 16, 30, 16, 16, 16}, {14, 17, 16, 23, 17, 17, 15},
    {17, 17, 17, 31, 17, 17, 17}, {14, 4, 4, 4, 4, 4, 14}, {7, 2, 2, 2, 2, 18, 12}, {17, 18, 20, 24, 20, 18, 17},
    {16, 16, 16, 16, 16, 16, 31}, {17, 27, 21, 21, 17, 17, 17}, {17, 17, 25, 21, 19, 17, 17}, {14, 17, 17, 17, 17, 17, 14},
    {30, 17, 17, 30, 16, 16, 16}, {14, 17, 17, 17, 21, 18, 13}, {30, 17, 17, 30, 20, 18, 17}, {15, 16, 16, 14, 1, 1, 30},
    {31, 4, 4, 4, 4, 4, 4}, {17, 17, 17, 17, 17, 17, 14}, {17, 17, 17, 17, 17, 10, 4}, {17, 17, 17, 21, 21, 21, 10},
    {17, 17, 10, 4, 10, 17, 17}, {17, 17, 17, 10, 4, 4, 4}, {31, 1, 2, 4, 8, 16, 31},
};

}  // namespace

// ---------- context ----------

Context *CreateContext(int width, int height) {
    if (width <= 0 || height <= 0 || width > 4096 || height > 4096) return nullptr;
    return new Context(width, height);
}
void DestroyContext(Context *c) {
    if (C == c) C = nullptr;
    delete c;
}
void MakeCurrent(Context *c) { C = c; }
int Width() { return C->w; }
int Height() { return C->h; }
const uint32_t *Pixels() { return C->color.data(); }
int MaxTextureSize() { return 2048; }

const char *GetString(Info what) {
    switch (what) {
        case VENDOR: return "Shield OS";
        case RENDERER: return "sgl softpipe (processador, sem GPU)";
        case VERSION: return "1.5 Shield GL";
        case EXTENSIONS: return "SGL_display_list SGL_texture_bilinear SGL_blend_alpha SGL_fog_linear SGL_text_5x7 SGL_png_output";
    }
    return "";
}

// ---------- state ----------

void Viewport(int x, int y, int w, int h) { C->vx = x, C->vy = y, C->vw = std::max(1, w), C->vh = std::max(1, h); }
void ClearColor(float r, float g, float b, float a) { C->clear[0] = r, C->clear[1] = g, C->clear[2] = b, C->clear[3] = a; }
void Clear(int bits) {
    if (bits & COLOR_BUFFER_BIT) std::fill(C->color.begin(), C->color.end(), pack(C->clear[0], C->clear[1], C->clear[2], C->clear[3]));
    if (bits & DEPTH_BUFFER_BIT) std::fill(C->depth.begin(), C->depth.end(), 1.f);
    C->tris = 0;
}
void Enable(int cap) { C->caps |= cap; }
void Disable(int cap) { C->caps &= ~cap; }
bool IsEnabled(int cap) { return (C->caps & cap) != 0; }
void ShadeModel(int mode) {
    if (!rec(O_SHADE, (float)mode)) C->shade = mode;
}
void CullFace(int face) { C->cull = face; }
void LineWidth(float w) { C->line = std::max(1.f, w); }
void PointSize(float s) { C->point = std::max(1.f, s); }
void Fog(float start, float end, float r, float g, float b) {
    C->fog_start = start, C->fog_end = end <= start ? start + 1 : end;
    C->fogc[0] = r, C->fogc[1] = g, C->fogc[2] = b;
}

// ---------- matrices ----------

void MatrixMode(int m) { C->mode = m == PROJECTION ? 1 : 0; }
void LoadIdentity() { top() = identity(); }
void PushMatrix() {
    if (rec(O_PUSH)) return;
    if (C->stack[C->mode].size() < 32) C->stack[C->mode].push_back(top());
}
void PopMatrix() {
    if (rec(O_POP)) return;
    if (C->stack[C->mode].size() > 1) C->stack[C->mode].pop_back();
}
void LoadMatrixf(const float m[16]) { memcpy(top().m, m, sizeof(float) * 16); }
void MultMatrixf(const float m[16]) {
    M4 b;
    memcpy(b.m, m, sizeof b.m);
    top() = mul(top(), b);
}
void Translatef(float x, float y, float z) {
    if (rec(O_TRANSLATE, x, y, z)) return;
    M4 t = identity();
    t.m[12] = x, t.m[13] = y, t.m[14] = z;
    top() = mul(top(), t);
}
void Rotatef(float deg, float x, float y, float z) {
    if (rec(O_ROTATE, deg, x, y, z)) return;
    float l = std::sqrt(x * x + y * y + z * z);
    if (l == 0) return;
    x /= l, y /= l, z /= l;
    float a = deg * PI / 180, c = std::cos(a), s = std::sin(a), k = 1 - c;
    M4 r = identity();
    r.m[0] = x * x * k + c, r.m[4] = x * y * k - z * s, r.m[8] = x * z * k + y * s;
    r.m[1] = y * x * k + z * s, r.m[5] = y * y * k + c, r.m[9] = y * z * k - x * s;
    r.m[2] = x * z * k - y * s, r.m[6] = y * z * k + x * s, r.m[10] = z * z * k + c;
    top() = mul(top(), r);
}
void Scalef(float x, float y, float z) {
    if (rec(O_SCALE, x, y, z)) return;
    M4 t = identity();
    t.m[0] = x, t.m[5] = y, t.m[10] = z;
    top() = mul(top(), t);
}
void Frustum(double l, double r, double b, double t, double n, double f) {
    M4 m{};
    m.m[0] = (float)(2 * n / (r - l));
    m.m[5] = (float)(2 * n / (t - b));
    m.m[8] = (float)((r + l) / (r - l));
    m.m[9] = (float)((t + b) / (t - b));
    m.m[10] = (float)(-(f + n) / (f - n));
    m.m[11] = -1;
    m.m[14] = (float)(-2 * f * n / (f - n));
    top() = mul(top(), m);
}
void Ortho(double l, double r, double b, double t, double n, double f) {
    M4 m = identity();
    m.m[0] = (float)(2 / (r - l));
    m.m[5] = (float)(2 / (t - b));
    m.m[10] = (float)(-2 / (f - n));
    m.m[12] = (float)(-(r + l) / (r - l));
    m.m[13] = (float)(-(t + b) / (t - b));
    m.m[14] = (float)(-(f + n) / (f - n));
    top() = mul(top(), m);
}
void Perspective(double fovy, double aspect, double n, double f) {
    double t = n * std::tan(fovy * PI / 360);
    Frustum(-t * aspect, t * aspect, -t, t, n, f);
}
void LookAt(float ex, float ey, float ez, float cx, float cy, float cz, float ux, float uy, float uz) {
    float f[3] = {cx - ex, cy - ey, cz - ez};
    float fl = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    for (float &v : f) v /= fl;
    float s[3] = {f[1] * uz - f[2] * uy, f[2] * ux - f[0] * uz, f[0] * uy - f[1] * ux};
    float sl = std::sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
    for (float &v : s) v /= sl;
    float u[3] = {s[1] * f[2] - s[2] * f[1], s[2] * f[0] - s[0] * f[2], s[0] * f[1] - s[1] * f[0]};
    M4 m = identity();
    m.m[0] = s[0], m.m[4] = s[1], m.m[8] = s[2];
    m.m[1] = u[0], m.m[5] = u[1], m.m[9] = u[2];
    m.m[2] = -f[0], m.m[6] = -f[1], m.m[10] = -f[2];
    top() = mul(top(), m);
    Translatef(-ex, -ey, -ez);
}

// ---------- vertices ----------

void Begin(int mode) {
    if (rec(O_BEGIN, 0, 0, 0, 0, mode)) return;
    C->prim = mode;
    C->verts.clear();
}
void End() {
    if (rec(O_END)) return;
    flush_prim();
    C->prim = -1;
}
void Color4f(float r, float g, float b, float a) {
    if (rec(O_COLOR, r, g, b, a)) return;
    C->col[0] = r, C->col[1] = g, C->col[2] = b, C->col[3] = a;
}
void Normal3f(float x, float y, float z) {
    if (rec(O_NORMAL, x, y, z)) return;
    C->nor[0] = x, C->nor[1] = y, C->nor[2] = z;
}
void TexCoord2f(float s, float t) {
    if (rec(O_TEX, s, t)) return;
    C->st[0] = s, C->st[1] = t;
}
void Vertex3f(float x, float y, float z) {
    if (rec(O_VERTEX, x, y, z)) return;
    if (C->prim < 0) return;
    const M4 &mv = C->stack[0].back(), &pr = C->stack[1].back();
    float obj[4] = {x, y, z, 1}, eye[4];
    apply(mv, obj, eye);
    Vert v;
    apply(pr, eye, v.c);
    if (C->caps & LIGHTING) {
        float n[3];
        for (int i = 0; i < 3; i++) n[i] = mv.m[i] * C->nor[0] + mv.m[4 + i] * C->nor[1] + mv.m[8 + i] * C->nor[2];
        float l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (l > 0) n[0] /= l, n[1] /= l, n[2] /= l;
        lit(eye, n, C->col, v.col);
    } else memcpy(v.col, C->col, sizeof v.col);
    v.st[0] = C->st[0], v.st[1] = C->st[1];
    v.fog = (C->fog_end - -eye[2]) / (C->fog_end - C->fog_start);
    C->verts.push_back(v);
    if (C->verts.size() > 65536) {  // a primitive that never ends: draw what came
        int keep = C->prim;
        flush_prim();
        C->prim = keep;
    }
}

// ---------- lighting ----------

void Lightfv(int light, int pname, const float *v) {
    int k = light == LIGHT1 ? 1 : 0;
    Light &L = C->lights[k];
    switch (pname) {
        case POSITION: apply(C->stack[0].back(), v, L.pos); break;  // kept in eye space, like OpenGL
        case AMBIENT: memcpy(L.amb, v, sizeof L.amb); break;
        case DIFFUSE: memcpy(L.dif, v, sizeof L.dif); break;
        case SPECULAR: memcpy(L.spe, v, sizeof L.spe); break;
    }
}
void LightModelAmbient(float r, float g, float b) { C->global_amb[0] = r, C->global_amb[1] = g, C->global_amb[2] = b; }
void Materialfv(int face, int pname, const float *v) {
    (void)face;
    if (C->recording) {
        float a[4] = {v[0], pname == SHININESS ? 0 : v[1], pname == SHININESS ? 0 : v[2], pname == SHININESS ? 0 : v[3]};
        rec(O_MATERIAL, a[0], a[1], a[2], a[3], pname);
        return;
    }
    Material &m = C->mat;
    switch (pname) {
        case AMBIENT: memcpy(m.amb, v, sizeof m.amb); break;
        case DIFFUSE: memcpy(m.dif, v, sizeof m.dif); break;
        case AMBIENT_AND_DIFFUSE: memcpy(m.amb, v, sizeof m.amb), memcpy(m.dif, v, sizeof m.dif); break;
        case SPECULAR: memcpy(m.spe, v, sizeof m.spe); break;
        case EMISSION: memcpy(m.emi, v, sizeof m.emi); break;
        case SHININESS: m.shin = std::min(128.f, std::max(0.f, v[0])); break;
    }
}

// ---------- textures ----------

unsigned GenTexture() {
    unsigned id = C->next_tex++;
    C->tex[id];
    return id;
}
void DeleteTexture(unsigned id) {
    C->tex.erase(id);
    if (C->bound == id) C->bound = 0;
}
void BindTexture(unsigned id) {
    if (rec(O_BIND, 0, 0, 0, 0, (int)id)) return;
    C->bound = id;
}
void TexImage2D(int w, int h, const uint32_t *rgba) {
    if (!C->bound || w <= 0 || h <= 0 || w > MaxTextureSize() || h > MaxTextureSize()) return;
    Texture &t = C->tex[C->bound];
    t.w = w, t.h = h;
    t.px.assign(rgba, rgba + (size_t)w * h);
}
void TexLinear(bool on) {
    if (C->bound) C->tex[C->bound].linear = on;
}

// ---------- display lists ----------

unsigned GenList() {
    unsigned id = C->next_list++;
    C->lists[id];
    return id;
}
void NewList(unsigned id) {
    C->lists[id].clear();
    C->recording = id;
}
void EndList() { C->recording = 0; }
void DeleteList(unsigned id) { C->lists.erase(id); }
void CallList(unsigned id) {
    if (C->recording) return;  // lists inside lists are not recorded
    auto it = C->lists.find(id);
    if (it == C->lists.end()) return;
    for (const Rec &r : it->second) {
        const float *v = r.v;
        switch (r.op) {
            case O_BEGIN: Begin(r.p); break;
            case O_END: End(); break;
            case O_VERTEX: Vertex3f(v[0], v[1], v[2]); break;
            case O_COLOR: Color4f(v[0], v[1], v[2], v[3]); break;
            case O_NORMAL: Normal3f(v[0], v[1], v[2]); break;
            case O_TEX: TexCoord2f(v[0], v[1]); break;
            case O_MATERIAL: Materialfv(FRONT, r.p, v); break;
            case O_TRANSLATE: Translatef(v[0], v[1], v[2]); break;
            case O_ROTATE: Rotatef(v[0], v[1], v[2], v[3]); break;
            case O_SCALE: Scalef(v[0], v[1], v[2]); break;
            case O_PUSH: PushMatrix(); break;
            case O_POP: PopMatrix(); break;
            case O_SHADE: ShadeModel((int)v[0]); break;
            case O_BIND: BindTexture((unsigned)r.p); break;
        }
    }
}

// ---------- extras ----------

void DrawText(int x, int y, const std::string &text, uint32_t rgba, int scale) {
    scale = std::max(1, scale);
    for (unsigned char ch : text) {
        if (ch >= 'a' && ch <= 'z') ch -= 32;
        if (ch >= 32 && ch <= 'Z') {
            const unsigned char *g = FONT[ch - 32];
            for (int r = 0; r < 7; r++)
                for (int col = 0; col < 5; col++)
                    if (g[r] & (16 >> col))
                        for (int dy = 0; dy < scale; dy++)
                            for (int dx = 0; dx < scale; dx++) {
                                int px = x + col * scale + dx, py = y + r * scale + dy;
                                if (px >= 0 && py >= 0 && px < C->w && py < C->h) C->color[(size_t)py * C->w + px] = rgba;
                            }
        }
        x += 6 * scale;
    }
}

uint64_t TrianglesDrawn() { return C->tris; }

std::string EncodePNG() {
    auto be32 = [](std::string &s, uint32_t v) {
        for (int i = 3; i >= 0; i--) s += (char)(v >> (i * 8));
    };
    auto chunk = [&](std::string &out, const char *type, const std::string &data) {
        be32(out, (uint32_t)data.size());
        std::string body = std::string(type, 4) + data;
        out += body;
        be32(out, (uint32_t)crc32(0, (const Bytef *)body.data(), (uInt)body.size()));
    };
    std::string raw;
    raw.reserve((size_t)(C->w * 3 + 1) * C->h);
    for (int y = 0; y < C->h; y++) {
        raw += '\0';  // no filter
        for (int x = 0; x < C->w; x++) {
            uint32_t p = C->color[(size_t)y * C->w + x];
            raw += (char)(p & 255), raw += (char)(p >> 8 & 255), raw += (char)(p >> 16 & 255);
        }
    }
    uLongf len = compressBound((uLong)raw.size());
    std::string z(len, '\0');
    if (compress2((Bytef *)&z[0], &len, (const Bytef *)raw.data(), (uLong)raw.size(), 6) != Z_OK) return "";
    z.resize(len);
    std::string out = "\x89PNG\r\n\x1a\n", ihdr;
    be32(ihdr, (uint32_t)C->w);
    be32(ihdr, (uint32_t)C->h);
    ihdr += std::string("\x08\x02\x00\x00\x00", 5);  // 8 bits, RGB
    chunk(out, "IHDR", ihdr);
    chunk(out, "IDAT", z);
    chunk(out, "IEND", "");
    return out;
}

std::string ToRGB565() {
    std::string out((size_t)C->w * C->h * 2, '\0');
    for (size_t i = 0; i < C->color.size(); i++) {
        uint32_t p = C->color[i];
        uint16_t v = (uint16_t)(((p & 0xF8) << 8) | ((p >> 8 & 0xFC) << 3) | ((p >> 16 & 0xF8) >> 3));
        out[i * 2] = (char)(v & 255);
        out[i * 2 + 1] = (char)(v >> 8);
    }
    return out;
}

}  // namespace sgl
