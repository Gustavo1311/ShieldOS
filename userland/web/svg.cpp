// Véu: a small SVG renderer. Shapes become polygons (curves and arcs flattened) in pixel space, then a scanline
// filler with anti-aliasing (4 rows per pixel, exact coverage along the row) paints them, nonzero or evenodd.
#include "svg.h"

#include "css.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace web {

namespace {

struct M {  // a b c d e f, like the SVG matrix
    double a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;
    M operator*(const M &o) const {  // this after o
        return {a * o.a + c * o.b, b * o.a + d * o.b, a * o.c + c * o.d, b * o.c + d * o.d, a * o.e + c * o.f + e, b * o.e + d * o.f + f};
    }
    void apply(double x, double y, double &ox, double &oy) const { ox = a * x + c * y + e, oy = b * x + d * y + f; }
    double scale() const { return std::sqrt(std::fabs(a * d - b * c)); }
};

struct Pt {
    double x, y;
};
using Poly = std::vector<Pt>;

// ---------- small parsers ----------

bool is_num_start(char c) { return (c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.'; }

// numbers separated by spaces and commas; pos moves past what was read
bool number(const std::string &s, size_t &i, double &v) {
    while (i < s.size() && (isspace((unsigned char)s[i]) || s[i] == ',')) i++;
    if (i >= s.size() || !is_num_start(s[i])) return false;
    size_t j = i;
    if (s[j] == '-' || s[j] == '+') j++;
    bool dot = false, digits = false;
    while (j < s.size() && (isdigit((unsigned char)s[j]) || (s[j] == '.' && !dot))) {
        if (s[j] == '.') dot = true;
        else digits = true;
        j++;
    }
    if (!digits) return false;
    if (j < s.size() && (s[j] == 'e' || s[j] == 'E') && j + 1 < s.size() && (isdigit((unsigned char)s[j + 1]) || ((s[j + 1] == '-' || s[j + 1] == '+') && j + 2 < s.size() && isdigit((unsigned char)s[j + 2])))) {
        j += 2;
        while (j < s.size() && isdigit((unsigned char)s[j])) j++;
    }
    v = strtod(s.substr(i, j - i).c_str(), nullptr);
    if (!std::isfinite(v)) v = 0;
    i = j;
    return true;
}

// a length: px, %, em; % of `whole`
double length(const std::string &s0, double whole = 0, double fallback = 0) {
    std::string s = s0;
    size_t i = 0;
    double v;
    if (!number(s, i, v)) return fallback;
    std::string unit = s.substr(i);
    while (!unit.empty() && isspace((unsigned char)unit.back())) unit.pop_back();
    if (unit == "%") return v * whole / 100;
    if (unit == "em" || unit == "rem") return v * 16;
    if (unit == "pt") return v * 4 / 3;
    if (unit == "in") return v * 96;
    if (unit == "cm") return v * 96 / 2.54;
    if (unit == "mm") return v * 96 / 25.4;
    return v;
}

M transform(const std::string &s) {
    M m;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && (isspace((unsigned char)s[i]) || s[i] == ',')) i++;
        size_t name0 = i;
        while (i < s.size() && isalpha((unsigned char)s[i])) i++;
        std::string name = s.substr(name0, i - name0);
        while (i < s.size() && isspace((unsigned char)s[i])) i++;
        if (name.empty() || i >= s.size() || s[i] != '(') break;
        i++;
        std::vector<double> v;
        double x;
        while (number(s, i, x) && v.size() < 6) v.push_back(x);
        while (i < s.size() && s[i] != ')') i++;
        i++;
        M t;
        auto rad = [](double deg) { return deg * M_PI / 180; };
        if (name == "matrix" && v.size() == 6) t = {v[0], v[1], v[2], v[3], v[4], v[5]};
        else if (name == "translate" && !v.empty()) t.e = v[0], t.f = v.size() > 1 ? v[1] : 0;
        else if (name == "scale" && !v.empty()) t.a = v[0], t.d = v.size() > 1 ? v[1] : v[0];
        else if (name == "rotate" && !v.empty()) {
            double r = rad(v[0]), co = std::cos(r), si = std::sin(r);
            t = {co, si, -si, co, 0, 0};
            if (v.size() >= 3) t = M{1, 0, 0, 1, v[1], v[2]} * t * M{1, 0, 0, 1, -v[1], -v[2]};
        } else if (name == "skewx" && !v.empty()) t.c = std::tan(rad(v[0]));
        else if (name == "skewy" && !v.empty()) t.b = std::tan(rad(v[0]));
        m = m * t;
    }
    return m;
}

std::string lower(std::string s) {
    for (auto &c : s) c = (char)tolower((unsigned char)c);
    return s;
}
std::string trim(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b && isspace((unsigned char)s[a])) a++;
    while (b > a && isspace((unsigned char)s[b - 1])) b--;
    return s.substr(a, b - a);
}

// ---------- geometry ----------

struct PathBuilder {
    std::vector<Poly> polys;
    std::vector<bool> closed;
    const M &m;
    double tol;  // flattening, in user units
    double cx = 0, cy = 0, sx = 0, sy = 0;
    explicit PathBuilder(const M &mm) : m(mm) { tol = 0.25 / std::max(1e-6, mm.scale()); }
    void move(double x, double y) {
        polys.emplace_back();
        closed.push_back(false);
        cx = sx = x, cy = sy = y;
        add(x, y);
    }
    void add(double x, double y) {
        if (polys.empty()) {
            polys.emplace_back();
            closed.push_back(false);
        }
        Pt p;
        m.apply(x, y, p.x, p.y);
        polys.back().push_back(p);
    }
    void line(double x, double y) {
        if (polys.empty()) move(cx, cy);
        add(x, y);
        cx = x, cy = y;
    }
    int steps(double len) const { return std::max(1, std::min(256, (int)std::ceil(std::sqrt(len / tol) * 0.7))); }
    void cubic(double x1, double y1, double x2, double y2, double x, double y) {
        if (polys.empty()) move(cx, cy);
        double len = std::hypot(x1 - cx, y1 - cy) + std::hypot(x2 - x1, y2 - y1) + std::hypot(x - x2, y - y2);
        int n = steps(len) * 2;
        for (int k = 1; k <= n; k++) {
            double t = (double)k / n, u = 1 - t;
            add(u * u * u * cx + 3 * u * u * t * x1 + 3 * u * t * t * x2 + t * t * t * x, u * u * u * cy + 3 * u * u * t * y1 + 3 * u * t * t * y2 + t * t * t * y);
        }
        cx = x, cy = y;
    }
    void quad(double x1, double y1, double x, double y) {
        if (polys.empty()) move(cx, cy);
        double len = std::hypot(x1 - cx, y1 - cy) + std::hypot(x - x1, y - y1);
        int n = steps(len) * 2;
        for (int k = 1; k <= n; k++) {
            double t = (double)k / n, u = 1 - t;
            add(u * u * cx + 2 * u * t * x1 + t * t * x, u * u * cy + 2 * u * t * y1 + t * t * y);
        }
        cx = x, cy = y;
    }
    // the elliptical arc of SVG (F.6 of the spec: endpoint to center)
    void arc(double rx, double ry, double rot, bool large, bool sweep, double x, double y) {
        if (polys.empty()) move(cx, cy);
        if ((x == cx && y == cy)) return;
        rx = std::fabs(rx), ry = std::fabs(ry);
        if (rx == 0 || ry == 0) return line(x, y);
        double phi = rot * M_PI / 180, co = std::cos(phi), si = std::sin(phi);
        double dx = (cx - x) / 2, dy = (cy - y) / 2;
        double x1 = co * dx + si * dy, y1 = -si * dx + co * dy;
        double lam = x1 * x1 / (rx * rx) + y1 * y1 / (ry * ry);
        if (lam > 1) rx *= std::sqrt(lam), ry *= std::sqrt(lam);
        double num = rx * rx * ry * ry - rx * rx * y1 * y1 - ry * ry * x1 * x1, den = rx * rx * y1 * y1 + ry * ry * x1 * x1;
        double coef = den > 0 ? std::sqrt(std::max(0.0, num / den)) : 0;
        if (large == sweep) coef = -coef;
        double cxp = coef * rx * y1 / ry, cyp = -coef * ry * x1 / rx;
        double ccx = co * cxp - si * cyp + (cx + x) / 2, ccy = si * cxp + co * cyp + (cy + y) / 2;
        auto ang = [](double ux, double uy, double vx, double vy) {
            double a = std::atan2(ux * vy - uy * vx, ux * vx + uy * vy);
            return a;
        };
        double t1 = ang(1, 0, (x1 - cxp) / rx, (y1 - cyp) / ry);
        double dt = ang((x1 - cxp) / rx, (y1 - cyp) / ry, (-x1 - cxp) / rx, (-y1 - cyp) / ry);
        if (!sweep && dt > 0) dt -= 2 * M_PI;
        else if (sweep && dt < 0) dt += 2 * M_PI;
        int n = std::max(2, (int)std::ceil(std::fabs(dt) / (2 * M_PI) * steps(2 * M_PI * std::max(rx, ry)) * 4));
        for (int k = 1; k <= n; k++) {
            double t = t1 + dt * k / n;
            double ex = rx * std::cos(t), ey = ry * std::sin(t);
            add(co * ex - si * ey + ccx, si * ex + co * ey + ccy);
        }
        cx = x, cy = y;
    }
    void close() {
        if (!polys.empty()) closed.back() = true;
        cx = sx, cy = sy;
    }
};

void path_data(const std::string &d, PathBuilder &pb) {
    size_t i = 0;
    char cmd = 0;
    double lcx = 0, lcy = 0;  // the last control point, for S and T
    char last = 0;
    while (i < d.size()) {
        while (i < d.size() && (isspace((unsigned char)d[i]) || d[i] == ',')) i++;
        if (i >= d.size()) break;
        if (isalpha((unsigned char)d[i])) cmd = d[i++];
        else if (!cmd) return;
        bool rel = islower((unsigned char)cmd);
        char C = (char)toupper((unsigned char)cmd);
        double ox = rel ? pb.cx : 0, oy = rel ? pb.cy : 0;
        double v[7];
        auto read = [&](int n) {
            for (int k = 0; k < n; k++)
                if (!number(d, i, v[k])) return false;
            return true;
        };
        auto flag = [&](int k) {  // the flags of A may be written without separators: "a1 1 0 00 1 1"
            while (i < d.size() && (isspace((unsigned char)d[i]) || d[i] == ',')) i++;
            if (i < d.size() && (d[i] == '0' || d[i] == '1')) {
                v[k] = d[i++] - '0';
                return true;
            }
            return false;
        };
        switch (C) {
            case 'M':
                if (!read(2)) return;
                pb.move(ox + v[0], oy + v[1]);
                cmd = rel ? 'l' : 'L';  // more pairs are lines
                break;
            case 'L':
                if (!read(2)) return;
                pb.line(ox + v[0], oy + v[1]);
                break;
            case 'H':
                if (!read(1)) return;
                pb.line(ox + v[0], pb.cy);
                break;
            case 'V':
                if (!read(1)) return;
                pb.line(pb.cx, oy + v[0]);
                break;
            case 'C':
                if (!read(6)) return;
                pb.cubic(ox + v[0], oy + v[1], ox + v[2], oy + v[3], ox + v[4], oy + v[5]);
                lcx = ox + v[2], lcy = oy + v[3];
                break;
            case 'S': {
                if (!read(4)) return;
                double x1 = pb.cx, y1 = pb.cy;
                if (last == 'C' || last == 'S') x1 = 2 * pb.cx - lcx, y1 = 2 * pb.cy - lcy;
                pb.cubic(x1, y1, ox + v[0], oy + v[1], ox + v[2], oy + v[3]);
                lcx = ox + v[0], lcy = oy + v[1];
                break;
            }
            case 'Q':
                if (!read(4)) return;
                pb.quad(ox + v[0], oy + v[1], ox + v[2], oy + v[3]);
                lcx = ox + v[0], lcy = oy + v[1];
                break;
            case 'T': {
                if (!read(2)) return;
                double x1 = pb.cx, y1 = pb.cy;
                if (last == 'Q' || last == 'T') x1 = 2 * pb.cx - lcx, y1 = 2 * pb.cy - lcy;
                pb.quad(x1, y1, ox + v[0], oy + v[1]);
                lcx = x1, lcy = y1;
                break;
            }
            case 'A':
                if (!read(3) || !flag(3) || !flag(4) || !read(0) || !number(d, i, v[5]) || !number(d, i, v[6])) return;
                pb.arc(v[0], v[1], v[2], v[3] != 0, v[4] != 0, ox + v[5], oy + v[6]);
                break;
            case 'Z':
                pb.close();
                break;
            default: return;
        }
        last = C;
        if (C == 'Z') {
            // a new subpath starts where this one did; numbers after Z without a command are an error: stop
            while (i < d.size() && (isspace((unsigned char)d[i]) || d[i] == ',')) i++;
            if (i < d.size() && !isalpha((unsigned char)d[i])) return;
        }
    }
}

// ---------- the filler ----------

struct Edge {
    double x0, y0, x1, y1;
    int dir;
};

class Canvas {
public:
    int w, h;
    std::vector<float> rgba;  // premultiplied, 0..1
    Canvas(int ww, int hh) : w(ww), h(hh), rgba((size_t)ww * hh * 4, 0.f) {}

    // fills the polygons with color (ARGB) times opacity
    void fill(const std::vector<Poly> &polys, bool evenodd, uint32_t argb, double opacity) {
        double alpha = ((argb >> 24) & 0xff) / 255.0 * opacity;
        if (alpha <= 0) return;
        std::vector<Edge> edges;
        double minx = 1e18, maxx = -1e18, miny = 1e18, maxy = -1e18;
        for (const Poly &p : polys) {
            if (p.size() < 2) continue;
            for (size_t k = 0; k < p.size(); k++) {
                const Pt &a = p[k], &b = p[(k + 1) % p.size()];
                minx = std::min(minx, a.x), maxx = std::max(maxx, a.x), miny = std::min(miny, a.y), maxy = std::max(maxy, a.y);
                if (a.y == b.y) continue;
                if (a.y < b.y) edges.push_back({a.x, a.y, b.x, b.y, 1});
                else edges.push_back({b.x, b.y, a.x, a.y, -1});
            }
        }
        if (edges.empty() || edges.size() > 2000000) return;
        int y0 = std::max(0, (int)std::floor(miny)), y1 = std::min(h, (int)std::ceil(maxy));
        int x0 = std::max(0, (int)std::floor(minx)), x1 = std::min(w, (int)std::ceil(maxx) + 1);
        if (y0 >= y1 || x0 >= x1) return;
        std::sort(edges.begin(), edges.end(), [](const Edge &a, const Edge &b) { return a.y0 < b.y0; });
        std::vector<float> cov((size_t)(x1 - x0 + 2));
        std::vector<std::pair<double, int>> xs;
        std::vector<const Edge *> active;
        size_t next = 0;
        const int SUB = 4;
        float r = ((argb >> 16) & 0xff) / 255.f, g = ((argb >> 8) & 0xff) / 255.f, b = (argb & 0xff) / 255.f;
        for (int y = y0; y < y1; y++) {
            std::fill(cov.begin(), cov.end(), 0.f);
            bool any = false;
            for (int s = 0; s < SUB; s++) {
                double sy = y + (s + 0.5) / SUB;
                while (next < edges.size() && edges[next].y0 <= sy) active.push_back(&edges[next++]);
                xs.clear();
                size_t keep = 0;
                for (size_t k = 0; k < active.size(); k++) {
                    const Edge *e = active[k];
                    if (e->y1 <= sy) continue;  // done
                    active[keep++] = e;
                    if (e->y0 > sy) continue;
                    double t = (sy - e->y0) / (e->y1 - e->y0);
                    xs.push_back({e->x0 + t * (e->x1 - e->x0), e->dir});
                }
                active.resize(keep);
                if (xs.size() < 2) continue;
                std::sort(xs.begin(), xs.end());
                int wind = 0;
                for (size_t k = 0; k + 1 < xs.size(); k++) {
                    wind += xs[k].second;
                    bool inside = evenodd ? (k + 1) % 2 == 1 : wind != 0;
                    if (!inside) continue;
                    span(cov, x0, x1, xs[k].first, xs[k + 1].first, 1.f / SUB);
                    any = true;
                }
            }
            if (!any) continue;
            float *row = &rgba[(size_t)y * w * 4];
            for (int x = x0; x < x1; x++) {
                float c = std::min(1.f, cov[(size_t)(x - x0)]) * (float)alpha;
                if (c <= 0) continue;
                float *p = row + x * 4;
                p[0] = r * c + p[0] * (1 - c);
                p[1] = g * c + p[1] * (1 - c);
                p[2] = b * c + p[2] * (1 - c);
                p[3] = c + p[3] * (1 - c);
            }
        }
    }

private:
    static void span(std::vector<float> &cov, int x0, int x1, double a, double b, float weight) {
        a = std::max(a, (double)x0), b = std::min(b, (double)x1);
        if (b <= a) return;
        int ia = (int)std::floor(a), ib = (int)std::floor(b);
        if (ia == ib) {
            cov[(size_t)(ia - x0)] += (float)(b - a) * weight;
            return;
        }
        cov[(size_t)(ia - x0)] += (float)(ia + 1 - a) * weight;
        for (int x = ia + 1; x < ib; x++) cov[(size_t)(x - x0)] += weight;
        if (ib < x1) cov[(size_t)(ib - x0)] += (float)(b - ib) * weight;
    }
};

// the outline of a stroke: one polygon per segment, join and cap, all turned the same way so nonzero joins them
void stroke_polys(const Poly &p, bool closed, double hw, const std::string &cap, const std::string &join, double miter, std::vector<Poly> &out) {
    Poly pts;
    for (const Pt &q : p)
        if (pts.empty() || std::hypot(q.x - pts.back().x, q.y - pts.back().y) > 1e-9) pts.push_back(q);
    if (closed && pts.size() > 1 && std::hypot(pts[0].x - pts.back().x, pts[0].y - pts.back().y) < 1e-9) pts.pop_back();
    auto orient = [&](Poly q) {
        double area = 0;
        for (size_t k = 0; k < q.size(); k++) area += q[k].x * q[(k + 1) % q.size()].y - q[(k + 1) % q.size()].x * q[k].y;
        if (area < 0) std::reverse(q.begin(), q.end());
        if (q.size() >= 3) out.push_back(std::move(q));
    };
    auto disc = [&](Pt c) {
        Poly q;
        int n = std::max(8, std::min(64, (int)(hw * 4)));
        for (int k = 0; k < n; k++) q.push_back({c.x + hw * std::cos(2 * M_PI * k / n), c.y + hw * std::sin(2 * M_PI * k / n)});
        orient(q);
    };
    if (pts.size() == 1) {
        if (cap == "round") disc(pts[0]);
        else if (cap == "square") orient({{pts[0].x - hw, pts[0].y - hw}, {pts[0].x + hw, pts[0].y - hw}, {pts[0].x + hw, pts[0].y + hw}, {pts[0].x - hw, pts[0].y + hw}});
        return;
    }
    size_t n = pts.size(), segs = closed ? n : n - 1;
    for (size_t k = 0; k < segs; k++) {
        Pt a = pts[k], b = pts[(k + 1) % n];
        double dx = b.x - a.x, dy = b.y - a.y, len = std::hypot(dx, dy);
        double nx = -dy / len * hw, ny = dx / len * hw;
        double ex = 0, ey = 0;
        if (!closed && cap == "square") ex = dx / len * hw, ey = dy / len * hw;
        double sax = k == 0 ? ex : 0, say = k == 0 ? ey : 0, sbx = k == segs - 1 ? ex : 0, sby = k == segs - 1 ? ey : 0;
        orient({{a.x + nx - sax, a.y + ny - say}, {b.x + nx + sbx, b.y + ny + sby}, {b.x - nx + sbx, b.y - ny + sby}, {a.x - nx - sax, a.y - ny - say}});
    }
    // joins
    for (size_t k = closed ? 0 : 1; k < (closed ? n : n - 1); k++) {
        Pt prev = pts[(k + n - 1) % n], c = pts[k], next = pts[(k + 1) % n];
        if (join == "round") {
            disc(c);
            continue;
        }
        double d1x = c.x - prev.x, d1y = c.y - prev.y, d2x = next.x - c.x, d2y = next.y - c.y;
        double l1 = std::hypot(d1x, d1y), l2 = std::hypot(d2x, d2y);
        d1x /= l1, d1y /= l1, d2x /= l2, d2y /= l2;
        double cross = d1x * d2y - d1y * d2x;
        if (std::fabs(cross) < 1e-9) continue;
        double s = cross > 0 ? -1 : 1;  // the outer side
        Pt o1 = {c.x - d1y * hw * s, c.y + d1x * hw * s}, o2 = {c.x - d2y * hw * s, c.y + d2x * hw * s};
        double cosang = d1x * d2x + d1y * d2y;
        double ml = 1 / std::sqrt(std::max(1e-9, (1 + cosang) / 2));  // miter length / stroke width
        if (join != "bevel" && ml <= miter) {
            double bx = o1.x + o2.x - 2 * c.x, by = o1.y + o2.y - 2 * c.y, bl = std::hypot(bx, by);
            if (bl > 1e-9) {
                Pt tip = {c.x + bx / bl * hw * ml, c.y + by / bl * hw * ml};
                orient({c, o1, tip, o2});
                continue;
            }
        }
        orient({c, o1, o2});
    }
    if (!closed && cap == "round") {
        disc(pts.front());
        disc(pts.back());
    }
}

// ---------- the drawing ----------

struct Paint {
    bool none = false;
    uint32_t argb = 0xFF000000;
};

struct State {
    M m;
    Paint fill, stroke;
    double opacity = 1, fill_op = 1, stroke_op = 1, sw = 1, miter = 4;
    bool evenodd = false;
    std::string cap = "butt", join = "miter";
    uint32_t color = 0xFF000000;
    bool hidden = false;
};

class Renderer {
public:
    Renderer(Canvas &c, const std::function<const Node *(const std::string &)> &find) : cv(c), by_id(find) {}
    double vw = 300, vh = 150;  // the viewport, for percentages

    void sheet(const Node *svg) {  // <style> inside the drawing: rules by class, id and element
        walk_styles(svg);
    }

    void draw(const Node *n, State st, int depth = 0) {
        if (depth > 40 || ++count > 20000) return;
        if (n->type != NodeType::Element) return;
        const std::string &t = n->tag;
        if (t == "defs" || t == "clippath" || t == "mask" || t == "lineargradient" || t == "radialgradient" || t == "pattern" || t == "style" ||
            t == "title" || t == "desc" || t == "metadata" || t == "text" || t == "symbol" || t == "marker" || t == "filter" || t == "script" ||
            t == "foreignobject" || t == "image")
            return;
        props(n, st);
        if (st.hidden) return;
        if (t == "svg" && depth > 0) {  // a drawing inside the drawing: its place, size and viewBox
            double x = length(n->get("x"), vw), y = length(n->get("y"), vh);
            double w = length(n->get("width"), vw, vw), h = length(n->get("height"), vh, vh);
            st.m = st.m * M{1, 0, 0, 1, x, y} * viewbox(n, w, h);
        }
        if (t == "g" || t == "svg" || t == "a" || t == "switch") {
            for (const Node *k : n->kids) draw(k, st, depth + 1);
            return;
        }
        if (t == "use") {
            std::string href = n->has("href") ? n->get("href") : n->get("xlink:href");
            if (href.size() < 2 || href[0] != '#' || !by_id) return;
            const Node *target = by_id(href.substr(1));
            if (!target || target == n) return;
            st.m = st.m * M{1, 0, 0, 1, length(n->get("x"), vw), length(n->get("y"), vh)};
            if (target->tag == "symbol") {
                double w = length(n->get("width"), vw, 0), h = length(n->get("height"), vh, 0);
                if (w <= 0 || h <= 0) w = vw, h = vh;
                st.m = st.m * viewbox(target, w, h);
                props(target, st);
                for (const Node *k : target->kids) draw(k, st, depth + 1);
            } else draw(target, st, depth + 1);
            return;
        }
        PathBuilder pb(st.m);
        bool line_only = false;
        if (t == "path") path_data(n->get("d"), pb);
        else if (t == "rect") {
            double x = length(n->get("x"), vw), y = length(n->get("y"), vh), w = length(n->get("width"), vw), h = length(n->get("height"), vh);
            if (w <= 0 || h <= 0) return;
            double rx = length(n->get("rx"), vw, -1), ry = length(n->get("ry"), vh, -1);
            if (rx < 0) rx = ry;
            if (ry < 0) ry = rx;
            rx = std::max(0.0, std::min(rx, w / 2)), ry = std::max(0.0, std::min(ry, h / 2));
            if (rx <= 0 || ry <= 0) {
                pb.move(x, y), pb.line(x + w, y), pb.line(x + w, y + h), pb.line(x, y + h), pb.close();
            } else {
                pb.move(x + rx, y);
                pb.line(x + w - rx, y);
                pb.arc(rx, ry, 0, false, true, x + w, y + ry);
                pb.line(x + w, y + h - ry);
                pb.arc(rx, ry, 0, false, true, x + w - rx, y + h);
                pb.line(x + rx, y + h);
                pb.arc(rx, ry, 0, false, true, x, y + h - ry);
                pb.line(x, y + ry);
                pb.arc(rx, ry, 0, false, true, x + rx, y);
                pb.close();
            }
        } else if (t == "circle" || t == "ellipse") {
            double cx = length(n->get("cx"), vw), cy = length(n->get("cy"), vh);
            double rx, ry;
            if (t == "circle") rx = ry = length(n->get("r"), std::hypot(vw, vh) / std::sqrt(2.0));
            else rx = length(n->get("rx"), vw), ry = length(n->get("ry"), vh);
            if (rx <= 0 || ry <= 0) return;
            pb.move(cx + rx, cy);
            pb.arc(rx, ry, 0, false, true, cx - rx, cy);
            pb.arc(rx, ry, 0, false, true, cx + rx, cy);
            pb.close();
        } else if (t == "line") {
            pb.move(length(n->get("x1"), vw), length(n->get("y1"), vh));
            pb.line(length(n->get("x2"), vw), length(n->get("y2"), vh));
            line_only = true;
        } else if (t == "polyline" || t == "polygon") {
            std::string s = n->get("points");
            size_t i = 0;
            double x, y;
            bool first = true;
            while (number(s, i, x) && number(s, i, y)) {
                if (first) pb.move(x, y), first = false;
                else pb.line(x, y);
            }
            if (t == "polygon") pb.close();
        } else return;
        if (!line_only && !st.fill.none) cv.fill(pb.polys, st.evenodd, st.fill.argb, st.opacity * st.fill_op);
        if (!st.stroke.none && st.sw > 0) {
            double hw = st.sw * st.m.scale() / 2;
            if (hw < 0.35) hw = 0.35;  // hairlines stay visible
            std::vector<Poly> outline;
            for (size_t k = 0; k < pb.polys.size(); k++) stroke_polys(pb.polys[k], pb.closed[k], hw, st.cap, st.join, st.miter, outline);
            cv.fill(outline, false, st.stroke.argb, st.opacity * st.stroke_op);
        }
    }

    // the user space of a viewport of w x h (viewBox and preserveAspectRatio)
    static M viewbox(const Node *n, double w, double h) {
        std::string vb = n->get("viewbox");
        size_t i = 0;
        double v[4];
        for (double &x : v)
            if (!number(vb, i, x)) return M{};
        if (v[2] <= 0 || v[3] <= 0) return M{};
        std::string par = lower(n->get("preserveaspectratio"));
        double sx = w / v[2], sy = h / v[3];
        if (par.find("none") != std::string::npos) return M{sx, 0, 0, sy, -v[0] * sx, -v[1] * sy};
        double s = par.find("slice") != std::string::npos ? std::max(sx, sy) : std::min(sx, sy);
        double ax = 0.5, ay = 0.5;
        if (par.find("xmin") != std::string::npos) ax = 0;
        if (par.find("xmax") != std::string::npos) ax = 1;
        if (par.find("ymin") != std::string::npos) ay = 0;
        if (par.find("ymax") != std::string::npos) ay = 1;
        double tx = (w - v[2] * s) * ax - v[0] * s, ty = (h - v[3] * s) * ay - v[1] * s;
        return M{s, 0, 0, s, tx, ty};
    }

private:
    Canvas &cv;
    const std::function<const Node *(const std::string &)> &by_id;
    int count = 0;
    struct Rule {
        std::string sel;  // ".c", "#i", "tag" (each of a list apart)
        std::vector<std::pair<std::string, std::string>> decls;
    };
    std::vector<Rule> rules;

    static std::vector<std::pair<std::string, std::string>> decls(const std::string &s) {
        std::vector<std::pair<std::string, std::string>> out;
        size_t i = 0;
        while (i < s.size()) {
            size_t semi = s.find(';', i);
            if (semi == std::string::npos) semi = s.size();
            std::string d = s.substr(i, semi - i);
            size_t colon = d.find(':');
            if (colon != std::string::npos) {
                std::string v = trim(d.substr(colon + 1));
                size_t imp = v.find("!important");
                if (imp != std::string::npos) v = trim(v.substr(0, imp));
                out.push_back({lower(trim(d.substr(0, colon))), v});
            }
            i = semi + 1;
        }
        return out;
    }

    void walk_styles(const Node *n) {
        if (n->type != NodeType::Element) return;
        if (n->tag == "style") {
            std::string css = n->text_content();
            for (const char *junk : {"<![CDATA[", "]]>"})
                for (size_t p; (p = css.find(junk)) != std::string::npos;) css.erase(p, strlen(junk));
            for (size_t p; (p = css.find("/*")) != std::string::npos;) {
                size_t e = css.find("*/", p + 2);
                css.erase(p, e == std::string::npos ? std::string::npos : e + 2 - p);
            }
            size_t i = 0;
            while (i < css.size() && rules.size() < 2000) {
                size_t open = css.find('{', i);
                if (open == std::string::npos) break;
                size_t close = css.find('}', open);
                if (close == std::string::npos) break;
                std::string sels = css.substr(i, open - i);
                if (sels.find('@') != std::string::npos) {  // @media and the like: skip the block
                    int depth = 0;
                    size_t k = open;
                    for (; k < css.size(); k++) {
                        if (css[k] == '{') depth++;
                        else if (css[k] == '}' && --depth == 0) break;
                    }
                    i = k + 1;
                    continue;
                }
                auto ds = decls(css.substr(open + 1, close - open - 1));
                size_t a = 0;
                while (a <= sels.size()) {
                    size_t comma = sels.find(',', a);
                    if (comma == std::string::npos) comma = sels.size();
                    std::string sel = trim(sels.substr(a, comma - a));
                    size_t sp = sel.find_last_of(" >");  // only the last part counts (an approximation)
                    if (sp != std::string::npos) sel = sel.substr(sp + 1);
                    if (!sel.empty()) rules.push_back({sel, ds});
                    a = comma + 1;
                }
                i = close + 1;
            }
            return;
        }
        for (const Node *k : n->kids) walk_styles(k);
    }

    bool matches(const std::string &sel, const Node *n) const {
        // tag, .class, #id and their combination (path.a.b)
        size_t i = 0;
        std::string tag;
        while (i < sel.size() && sel[i] != '.' && sel[i] != '#' && sel[i] != ':' && sel[i] != '[') tag += sel[i++];
        if (!tag.empty() && tag != "*" && lower(tag) != n->tag) return false;
        while (i < sel.size()) {
            char kind = sel[i++];
            std::string name;
            while (i < sel.size() && sel[i] != '.' && sel[i] != '#' && sel[i] != ':' && sel[i] != '[') name += sel[i++];
            if (kind == '.' && !n->has_class(name)) return false;
            if (kind == '#' && n->get("id") != name) return false;
            if (kind == ':' || kind == '[') return false;  // hover and attributes: not here
        }
        return true;
    }

    Paint paint(const std::string &v0, const State &st, bool &set) {
        Paint p;
        std::string v = lower(trim(v0));
        set = true;
        if (v.empty() || v == "inherit") {
            set = false;
            return p;
        }
        if (v == "none" || v == "transparent") {
            p.none = true;
            return p;
        }
        if (v == "currentcolor") {
            p.argb = st.color;
            return p;
        }
        if (v.compare(0, 4, "url(") == 0) {
            size_t h = v0.find('#'), e = v0.find(')');
            const Node *g = h != std::string::npos && e != std::string::npos && e > h && by_id ? by_id(trim(v0.substr(h + 1, e - h - 1))) : nullptr;
            uint32_t c;
            if (g && gradient_color(g, c, 0)) {
                p.argb = c;
                return p;
            }
            std::string after = trim(v.substr(e == std::string::npos ? v.size() : e + 1));  // url(#x) fallback
            if (!after.empty() && parse_color(after, p.argb, st.color)) return p;
            if (!g || (g->tag != "lineargradient" && g->tag != "radialgradient")) {
                p.none = true;
                return p;
            }
            p.argb = 0xFF808080;
            return p;
        }
        if (!parse_color(v, p.argb, st.color)) set = false;
        return p;
    }

    // a gradient paints with the mix of its stops (its href gives stops it lacks)
    bool gradient_color(const Node *g, uint32_t &out, int depth) {
        if (depth > 4) return false;
        if (g->tag == "solidcolor") {
            uint32_t c;
            if (parse_color(g->get("solid-color"), c)) return out = c, true;
            return false;
        }
        double r = 0, gg = 0, b = 0, a = 0;
        int n = 0;
        for (const Node *k : g->kids) {
            if (k->type != NodeType::Element || k->tag != "stop") continue;
            std::string col = k->get("stop-color"), op = k->get("stop-opacity");
            for (auto &d : decls(k->get("style"))) {
                if (d.first == "stop-color") col = d.second;
                if (d.first == "stop-opacity") op = d.second;
            }
            uint32_t c = 0xFF000000;
            if (!col.empty()) parse_color(col, c);
            double o = op.empty() ? 1 : std::max(0.0, std::min(1.0, atof(op.c_str())));
            double ca = ((c >> 24) & 0xff) / 255.0 * o;
            r += ((c >> 16) & 0xff) * ca, gg += ((c >> 8) & 0xff) * ca, b += (c & 0xff) * ca, a += ca;
            n++;
        }
        if (!n) {
            std::string href = g->has("href") ? g->get("href") : g->get("xlink:href");
            if (href.size() > 1 && href[0] == '#' && by_id) {
                const Node *base = by_id(href.substr(1));
                if (base && base != g) return gradient_color(base, out, depth + 1);
            }
            return false;
        }
        if (a <= 0) return out = 0, true;
        auto c8 = [](double v) { return (uint32_t)std::max(0.0, std::min(255.0, std::round(v))); };
        out = c8(a / n * 255) << 24 | c8(r / a) << 16 | c8(gg / a) << 8 | c8(b / a);
        return true;
    }

    void prop(const std::string &k, const std::string &v, State &st) {
        bool set;
        if (k == "fill") {
            Paint p = paint(v, st, set);
            if (set) st.fill = p;
        } else if (k == "stroke") {
            Paint p = paint(v, st, set);
            if (set) st.stroke = p;
        } else if (k == "color") {
            uint32_t c;
            if (lower(trim(v)) != "inherit" && parse_color(v, c, st.color)) st.color = c;
        } else if (k == "opacity") st.opacity *= std::max(0.0, std::min(1.0, opacity(v)));
        else if (k == "fill-opacity") st.fill_op = std::max(0.0, std::min(1.0, opacity(v)));
        else if (k == "stroke-opacity") st.stroke_op = std::max(0.0, std::min(1.0, opacity(v)));
        else if (k == "stroke-width") st.sw = std::max(0.0, length(v, std::hypot(vw, vh) / std::sqrt(2.0), st.sw));
        else if (k == "stroke-linecap") st.cap = lower(trim(v));
        else if (k == "stroke-linejoin") st.join = lower(trim(v));
        else if (k == "stroke-miterlimit") st.miter = std::max(1.0, atof(v.c_str()));
        else if (k == "fill-rule") st.evenodd = lower(trim(v)) == "evenodd";
        else if (k == "display") {
            if (lower(trim(v)) == "none") st.hidden = true;
        } else if (k == "visibility") {
            std::string l = lower(trim(v));
            if (l == "hidden" || l == "collapse") st.hidden = true;
        }
    }
    static double opacity(const std::string &v) {
        std::string s = trim(v);
        double x = atof(s.c_str());
        return !s.empty() && s.back() == '%' ? x / 100 : x;
    }

    // presentation attributes, then the rules of <style>, then style="": later wins
    void props(const Node *n, State &st) {
        static const char *names[] = {"color", "fill", "stroke", "opacity", "fill-opacity", "stroke-opacity", "stroke-width", "stroke-linecap",
                                      "stroke-linejoin", "stroke-miterlimit", "fill-rule", "display", "visibility"};
        // color first: currentColor in the others uses it
        std::vector<std::pair<std::string, std::string>> all;
        for (auto nm : names)
            if (n->has(nm)) all.push_back({nm, n->get(nm)});
        for (const Rule &r : rules)
            if (matches(r.sel, n))
                for (auto &d : r.decls) all.push_back(d);
        for (auto &d : decls(n->get("style"))) all.push_back(d);
        for (auto &d : all)
            if (d.first == "color") prop(d.first, d.second, st);
        for (auto &d : all)
            if (d.first != "color") prop(d.first, d.second, st);
        if (n->has("transform")) st.m = st.m * transform(n->get("transform"));
    }
};

const Node *find_id(const Node *n, const std::string &id, int depth = 0) {
    if (depth > 200) return nullptr;
    if (n->type == NodeType::Element && n->get("id") == id) return n;
    for (const Node *k : n->kids)
        if (const Node *f = find_id(k, id, depth + 1)) return f;
    return nullptr;
}

const Node *find_svg(const Node *n, int depth = 0) {
    if (depth > 64) return nullptr;
    if (n->is("svg")) return n;
    for (const Node *k : n->kids)
        if (const Node *f = find_svg(k, depth + 1)) return f;
    return nullptr;
}

}  // namespace

void svg_size(const Node *svg, float &w, float &h) {
    w = h = 0;
    double vb[4];
    std::string s = svg->get("viewbox");
    size_t i = 0;
    bool has_vb = true;
    for (double &x : vb)
        if (!number(s, i, x)) has_vb = false;
    if (has_vb && (vb[2] <= 0 || vb[3] <= 0)) has_vb = false;
    std::string ws = svg->get("width"), hs = svg->get("height");
    bool wp = ws.find('%') != std::string::npos, hp = hs.find('%') != std::string::npos;
    double W = wp ? 0 : length(ws), H = hp ? 0 : length(hs);
    if (W > 0 && H > 0) {
        w = (float)W, h = (float)H;
        return;
    }
    if (has_vb) {
        if (W > 0) w = (float)W, h = (float)(W * vb[3] / vb[2]);
        else if (H > 0) h = (float)H, w = (float)(H * vb[2] / vb[3]);
        else w = (float)vb[2], h = (float)vb[3];
        return;
    }
    w = (float)W, h = (float)H;
}

bool render_svg(const Node *svg, int w, int h, Image &out, uint32_t current_color, const std::function<const Node *(const std::string &)> &by_id) {
    if (!svg || w <= 0 || h <= 0 || w > MAX_IMAGE_SIDE || h > MAX_IMAGE_SIDE || (long)w * h > MAX_IMAGE_PIXELS) return false;
    const Node *top = svg;
    while (top->parent) top = top->parent;
    std::function<const Node *(const std::string &)> find = by_id;
    if (!find) find = [top](const std::string &id) { return find_id(top, id); };
    Canvas cv(w, h);
    Renderer r(cv, find);
    float nw, nh;
    svg_size(svg, nw, nh);
    if (nw <= 0 || nh <= 0) nw = (float)w, nh = (float)h;
    // user units: the viewBox, or the CSS size of the drawing stretched to the pixels
    double vb[4];
    std::string s = svg->get("viewbox");
    size_t i = 0;
    bool has_vb = true;
    for (double &x : vb)
        if (!number(s, i, x)) has_vb = false;
    r.vw = has_vb && vb[2] > 0 ? vb[2] : nw, r.vh = has_vb && vb[3] > 0 ? vb[3] : nh;
    State st;
    st.color = current_color;
    st.fill.argb = 0xFF000000;
    st.stroke.none = true;
    st.m = has_vb ? Renderer::viewbox(svg, w, h) : M{w / (double)nw, 0, 0, h / (double)nh, 0, 0};
    r.sheet(svg);
    r.draw(svg, st);
    out.w = w, out.h = h;
    out.rgba.resize((size_t)w * h * 4);
    for (size_t k = 0; k < (size_t)w * h; k++) {
        float a = cv.rgba[k * 4 + 3];
        for (int c = 0; c < 3; c++) out.rgba[k * 4 + c] = a > 0 ? (uint8_t)std::lround(std::min(1.f, cv.rgba[k * 4 + c] / a) * 255) : 0;
        out.rgba[k * 4 + 3] = (uint8_t)std::lround(std::min(1.f, a) * 255);
    }
    return true;
}

bool decode_svg(const std::string &data, Image &out, std::string *err, float scale) {
    auto doc = parse_html(data);
    const Node *svg = doc ? find_svg(doc->root) : nullptr;
    if (!svg) {
        if (err) *err = "SVG sem <svg>";
        return false;
    }
    float w, h;
    svg_size(svg, w, h);
    if (w <= 0 || h <= 0) w = 300, h = 150;
    if (w > 4096 || h > 4096) {  // what is drawn is at most 4096 pixels wide, the size it says stays
        float k = 4096 / std::max(w, h);
        w *= k, h *= k;
    }
    float s = scale;
    if (w * s > 2048 || h * s > 2048) s = std::max(1.f, 2048 / std::max(w, h));
    int pw = std::max(1, (int)std::lround(w * s)), ph = std::max(1, (int)std::lround(h * s));
    if (!render_svg(svg, pw, ph, out)) {
        if (err) *err = "SVG grande demais";
        return false;
    }
    out.density = (float)pw / w;
    return true;
}

}  // namespace web
