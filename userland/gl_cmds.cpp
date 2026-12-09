// sxinfo, sxglgears and sxdemo: programs of Shield GL (sgl.h), the 3D renderer of Shield OS.
// In a window they draw into a "canvas" (a picture the graphical interface shows and touches);
// in the Terminal they draw with colored half blocks; with -o they write a PNG.
#include "ulib.h"
#include "appwin.h"
#include "sgl.h"
#include <cmath>
#include <cstring>
#include <ctime>
#include <vector>

namespace {

const float PI = 3.14159265358979f;

double now_s() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

std::string base64(const std::string &in) {
    static const char *T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((in.size() + 2) / 3 * 4);
    size_t i = 0;
    for (; i + 2 < in.size(); i += 3) {
        uint32_t v = (uint8_t)in[i] << 16 | (uint8_t)in[i + 1] << 8 | (uint8_t)in[i + 2];
        out += T[v >> 18], out += T[v >> 12 & 63], out += T[v >> 6 & 63], out += T[v & 63];
    }
    if (i < in.size()) {
        uint32_t v = (uint8_t)in[i] << 16 | (i + 1 < in.size() ? (uint8_t)in[i + 1] << 8 : 0);
        out += T[v >> 18], out += T[v >> 12 & 63];
        out += i + 1 < in.size() ? T[v >> 6 & 63] : '=';
        out += '=';
    }
    return out;
}

// ---------- the scenes ----------

// a gear with "teeth" teeth: flat front and back, the outside with the teeth and the hole in the middle
void gear(float inner, float outer, float width, int teeth, float depth) {
    float r0 = inner, r1 = outer - depth / 2, r2 = outer + depth / 2, da = 2 * PI / teeth / 4, hw = width / 2;
    sgl::ShadeModel(sgl::FLAT);
    for (int side = 0; side < 2; side++) {  // front (z > 0) and back
        float z = side ? -hw : hw;
        sgl::Normal3f(0, 0, side ? -1 : 1);
        sgl::Begin(sgl::QUAD_STRIP);
        for (int i = 0; i <= teeth; i++) {
            float a = i * 2 * PI / teeth;
            sgl::Vertex3f(r0 * std::cos(a), r0 * std::sin(a), z);
            sgl::Vertex3f(r1 * std::cos(a), r1 * std::sin(a), z);
            if (i < teeth) {
                sgl::Vertex3f(r0 * std::cos(a), r0 * std::sin(a), z);
                sgl::Vertex3f(r1 * std::cos(a + 3 * da), r1 * std::sin(a + 3 * da), z);
            }
        }
        sgl::End();
        sgl::Begin(sgl::QUADS);
        for (int i = 0; i < teeth; i++) {
            float a = i * 2 * PI / teeth;
            sgl::Vertex3f(r1 * std::cos(a), r1 * std::sin(a), z);
            sgl::Vertex3f(r2 * std::cos(a + da), r2 * std::sin(a + da), z);
            sgl::Vertex3f(r2 * std::cos(a + 2 * da), r2 * std::sin(a + 2 * da), z);
            sgl::Vertex3f(r1 * std::cos(a + 3 * da), r1 * std::sin(a + 3 * da), z);
        }
        sgl::End();
    }
    // the outside: each tooth has a rising side, a top, a falling side and a valley
    sgl::Begin(sgl::QUAD_STRIP);
    for (int i = 0; i < teeth; i++) {
        float a = i * 2 * PI / teeth;
        float pts[5][2] = {{r1 * std::cos(a), r1 * std::sin(a)}, {r2 * std::cos(a + da), r2 * std::sin(a + da)},
                           {r2 * std::cos(a + 2 * da), r2 * std::sin(a + 2 * da)}, {r1 * std::cos(a + 3 * da), r1 * std::sin(a + 3 * da)},
                           {r1 * std::cos(a + 4 * da), r1 * std::sin(a + 4 * da)}};
        for (int k = 0; k < 4; k++) {
            float ux = pts[k + 1][0] - pts[k][0], uy = pts[k + 1][1] - pts[k][1], l = std::sqrt(ux * ux + uy * uy);
            if (l > 0) ux /= l, uy /= l;
            sgl::Normal3f(uy, -ux, 0);
            sgl::Vertex3f(pts[k][0], pts[k][1], hw);
            sgl::Vertex3f(pts[k][0], pts[k][1], -hw);
        }
    }
    sgl::Vertex3f(r1, 0, hw);
    sgl::Vertex3f(r1, 0, -hw);
    sgl::End();
    sgl::ShadeModel(sgl::SMOOTH);
    sgl::Begin(sgl::QUAD_STRIP);  // the hole
    for (int i = 0; i <= teeth; i++) {
        float a = i * 2 * PI / teeth;
        sgl::Normal3f(-std::cos(a), -std::sin(a), 0);
        sgl::Vertex3f(r0 * std::cos(a), r0 * std::sin(a), -hw);
        sgl::Vertex3f(r0 * std::cos(a), r0 * std::sin(a), hw);
    }
    sgl::End();
}

void material(float r, float g, float b, float spec = 0, float shin = 0) {
    float c[4] = {r, g, b, 1}, s[4] = {spec, spec, spec, 1};
    sgl::Materialfv(sgl::FRONT, sgl::AMBIENT_AND_DIFFUSE, c);
    sgl::Materialfv(sgl::FRONT, sgl::SPECULAR, s);
    sgl::Materialf(sgl::FRONT, sgl::SHININESS, shin);
}

struct Scene {
    std::string name;
    unsigned gears[3] = {0, 0, 0}, torus = 0, sphere = 0, terrain = 0, cube_tex = 0;
    float angle = 0, rotx = 20, roty = 30;
};

const char *SCENES[] = {"engrenagens", "cubo", "toro", "esfera", "terreno"};
const char *SCENE_LABELS[] = {"Engrenagens", "Cubo", "Toro", "Esfera", "Terreno"};

bool known_scene(const std::string &s) {
    for (auto n : SCENES)
        if (s == n) return true;
    return false;
}

void build(Scene &s) {
    float colors[3][3] = {{0.8f, 0.1f, 0}, {0, 0.8f, 0.2f}, {0.2f, 0.2f, 1}};
    float shape[3][4] = {{1.0f, 4.0f, 1.0f, 20}, {0.5f, 2.0f, 2.0f, 10}, {1.3f, 2.0f, 0.5f, 10}};
    for (int i = 0; i < 3; i++) {
        s.gears[i] = sgl::GenList();
        sgl::NewList(s.gears[i]);
        material(colors[i][0], colors[i][1], colors[i][2]);
        gear(shape[i][0], shape[i][1], shape[i][2], (int)shape[i][3], 0.7f);
        sgl::EndList();
    }
    // torus
    s.torus = sgl::GenList();
    sgl::NewList(s.torus);
    material(0.85f, 0.65f, 0.2f, 0.8f, 40);
    {
        int nu = 36, nv = 18;
        float R = 1.6f, r = 0.6f;
        for (int i = 0; i < nu; i++) {
            sgl::Begin(sgl::QUAD_STRIP);
            for (int j = 0; j <= nv; j++)
                for (int k = 1; k >= 0; k--) {
                    float u = (i + k) * 2 * PI / nu, v = j * 2 * PI / nv;
                    float cx = std::cos(u), sx = std::sin(u), cv = std::cos(v), sv = std::sin(v);
                    sgl::Normal3f(cx * cv, sx * cv, sv);
                    sgl::Vertex3f((R + r * cv) * cx, (R + r * cv) * sx, r * sv);
                }
            sgl::End();
        }
    }
    sgl::EndList();
    // sphere: a planet with bands, colors per vertex
    s.sphere = sgl::GenList();
    sgl::NewList(s.sphere);
    {
        int nl = 20, ng = 32;
        for (int i = 0; i < nl; i++) {
            sgl::Begin(sgl::QUAD_STRIP);
            for (int j = 0; j <= ng; j++)
                for (int k = 0; k < 2; k++) {
                    float lat = PI * (i + k) / nl - PI / 2, lon = 2 * PI * j / ng;
                    float x = std::cos(lat) * std::cos(lon), y = std::sin(lat), z = std::cos(lat) * std::sin(lon);
                    float band = 0.5f + 0.5f * std::sin(lat * 9 + std::sin(lon * 3) * 0.6f);
                    sgl::Color3f(0.25f + 0.6f * band, 0.35f + 0.3f * band, 0.75f - 0.45f * band);
                    sgl::Normal3f(x, y, z);
                    sgl::Vertex3f(2 * x, 2 * y, 2 * z);
                }
            sgl::End();
        }
    }
    sgl::EndList();
    // terrain: a height map with colors by height
    s.terrain = sgl::GenList();
    sgl::NewList(s.terrain);
    {
        const int N = 40;
        auto h = [](float x, float z) {
            return 0.9f * std::sin(x * 0.9f) * std::cos(z * 0.7f) + 0.5f * std::sin(x * 2.1f + z * 1.3f) + 0.25f * std::cos(z * 3.1f - x);
        };
        float step = 12.f / N;
        for (int i = 0; i < N; i++) {
            sgl::Begin(sgl::TRIANGLE_STRIP);
            for (int j = 0; j <= N; j++)
                for (int k = 0; k < 2; k++) {
                    float x = -6 + (i + k) * step, z = -6 + j * step, y = h(x, z);
                    float nx = h(x - 0.05f, z) - h(x + 0.05f, z), nz = h(x, z - 0.05f) - h(x, z + 0.05f), ny = 0.1f;
                    float l = std::sqrt(nx * nx + ny * ny + nz * nz);
                    if (y < -0.6f) sgl::Color3f(0.15f, 0.35f, 0.8f);
                    else if (y < 0.3f) sgl::Color3f(0.25f, 0.65f, 0.25f);
                    else if (y < 0.9f) sgl::Color3f(0.5f, 0.45f, 0.4f);
                    else sgl::Color3f(0.95f, 0.95f, 0.97f);
                    sgl::Normal3f(nx / l, ny / l, nz / l);
                    sgl::Vertex3f(x, std::max(y, -0.6f), z);
                }
            sgl::End();
        }
    }
    sgl::EndList();
    // the texture of the cube: squares with a gradient and the letters S and G
    s.cube_tex = sgl::GenTexture();
    sgl::BindTexture(s.cube_tex);
    std::vector<uint32_t> px(64 * 64);
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < 64; x++) {
            bool sq = ((x / 8) + (y / 8)) % 2;
            uint32_t r = sq ? 240 : 40 + x * 2, g = sq ? 240 : 90 + y, b = sq ? 255 : 200;
            px[y * 64 + x] = r | g << 8 | b << 16 | 0xFF000000u;
        }
    sgl::TexImage2D(64, 64, px.data());
    sgl::TexLinear(true);
    sgl::BindTexture(0);
}

void cube() {
    static const float n[6][3] = {{0, 0, 1}, {0, 0, -1}, {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}};
    static const float v[6][4][3] = {
        {{-1, -1, 1}, {1, -1, 1}, {1, 1, 1}, {-1, 1, 1}},     {{1, -1, -1}, {-1, -1, -1}, {-1, 1, -1}, {1, 1, -1}},
        {{1, -1, 1}, {1, -1, -1}, {1, 1, -1}, {1, 1, 1}},     {{-1, -1, -1}, {-1, -1, 1}, {-1, 1, 1}, {-1, 1, -1}},
        {{-1, 1, 1}, {1, 1, 1}, {1, 1, -1}, {-1, 1, -1}},     {{-1, -1, -1}, {1, -1, -1}, {1, -1, 1}, {-1, -1, 1}},
    };
    static const float tc[4][2] = {{0, 1}, {1, 1}, {1, 0}, {0, 0}};
    static const float col[6][3] = {{1, 0.5f, 0.5f}, {0.5f, 1, 0.5f}, {0.5f, 0.6f, 1}, {1, 1, 0.5f}, {1, 0.6f, 1}, {0.6f, 1, 1}};
    sgl::Begin(sgl::QUADS);
    for (int f = 0; f < 6; f++) {
        sgl::Normal3f(n[f][0], n[f][1], n[f][2]);
        sgl::Color3f(col[f][0], col[f][1], col[f][2]);
        for (int k = 0; k < 4; k++) {
            sgl::TexCoord2f(tc[k][0] * 2, tc[k][1] * 2);
            sgl::Vertex3f(1.5f * v[f][k][0], 1.5f * v[f][k][1], 1.5f * v[f][k][2]);
        }
    }
    sgl::End();
}

void render(Scene &s, const std::string &which) {
    int w = sgl::Width(), h = sgl::Height();
    float aspect = (float)h / w;
    sgl::Viewport(0, 0, w, h);
    bool terrain = which == "terreno";
    if (terrain) sgl::ClearColor(0.62f, 0.75f, 0.9f, 1);
    else sgl::ClearColor(0.07f, 0.08f, 0.11f, 1);
    sgl::Clear(sgl::COLOR_BUFFER_BIT | sgl::DEPTH_BUFFER_BIT);
    sgl::Enable(sgl::DEPTH_TEST);
    sgl::Enable(sgl::LIGHTING);
    sgl::Enable(sgl::LIGHT0);
    sgl::Disable(sgl::LIGHT1 | sgl::TEXTURE_2D | sgl::COLOR_MATERIAL | sgl::FOG | sgl::CULL_FACE);
    sgl::MatrixMode(sgl::PROJECTION);
    sgl::LoadIdentity();
    sgl::Frustum(-1, 1, -aspect, aspect, 5, 60);
    sgl::MatrixMode(sgl::MODELVIEW);
    sgl::LoadIdentity();
    float lp[4] = {5, 5, 10, 0}, white[4] = {1, 1, 1, 1};
    sgl::Lightfv(sgl::LIGHT0, sgl::POSITION, lp);
    sgl::Lightfv(sgl::LIGHT0, sgl::DIFFUSE, white);
    sgl::Lightfv(sgl::LIGHT0, sgl::SPECULAR, white);
    sgl::LightModelAmbient(0.2f, 0.2f, 0.2f);
    sgl::Translatef(0, 0, -40);
    if (which == "engrenagens") {
        sgl::Rotatef(s.rotx, 1, 0, 0);
        sgl::Rotatef(s.roty, 0, 1, 0);
        float pos[3][2] = {{-3, -2}, {3.1f, -2}, {-3.1f, 4.2f}};
        float ang[3] = {s.angle, -2 * s.angle - 9, -2 * s.angle - 25};
        for (int i = 0; i < 3; i++) {
            sgl::PushMatrix();
            sgl::Translatef(pos[i][0], pos[i][1], 0);
            sgl::Rotatef(ang[i], 0, 0, 1);
            sgl::CallList(s.gears[i]);
            sgl::PopMatrix();
        }
    } else if (which == "cubo") {
        sgl::Scalef(2.6f, 2.6f, 2.6f);
        sgl::Rotatef(s.rotx + s.angle * 0.7f, 1, 0, 0);
        sgl::Rotatef(s.roty + s.angle, 0, 1, 0);
        sgl::Enable(sgl::COLOR_MATERIAL | sgl::TEXTURE_2D);
        material(1, 1, 1, 0.3f, 20);
        sgl::BindTexture(s.cube_tex);
        cube();
        sgl::BindTexture(0);
    } else if (which == "toro") {
        sgl::Scalef(2.8f, 2.8f, 2.8f);
        sgl::Rotatef(s.rotx + s.angle * 0.5f, 1, 0, 0);
        sgl::Rotatef(s.roty + s.angle, 0, 1, 0);
        float blue[4] = {0.3f, 0.4f, 1, 1}, lp2[4] = {-6, -2, 4, 0};
        sgl::Enable(sgl::LIGHT1);
        sgl::Lightfv(sgl::LIGHT1, sgl::POSITION, lp2);
        sgl::Lightfv(sgl::LIGHT1, sgl::DIFFUSE, blue);
        sgl::CallList(s.torus);
    } else if (which == "esfera") {
        sgl::Scalef(3, 3, 3);
        sgl::Rotatef(s.rotx * 0.5f, 1, 0, 0);
        sgl::Rotatef(23, 0, 0, 1);
        sgl::Rotatef(s.roty + s.angle, 0, 1, 0);
        sgl::Enable(sgl::COLOR_MATERIAL);
        material(1, 1, 1, 0.5f, 30);
        sgl::CallList(s.sphere);
    } else {
        sgl::Enable(sgl::COLOR_MATERIAL | sgl::FOG);
        sgl::Fog(30, 50, 0.62f, 0.75f, 0.9f);
        material(1, 1, 1);
        sgl::Translatef(0, -1.5f, 6);
        sgl::Rotatef(28 + s.rotx * 0.4f, 1, 0, 0);
        sgl::Rotatef(s.roty + s.angle * 0.4f, 0, 1, 0);
        sgl::Scalef(1.5f, 1.5f, 1.5f);
        sgl::CallList(s.terrain);
    }
}

// ---------- outputs ----------

int xterm256(uint32_t p) {
    auto q = [](uint32_t v) { return (int)((v * 5 + 127) / 255); };
    return 16 + 36 * q(p & 255) + 6 * q(p >> 8 & 255) + q(p >> 16 & 255);
}

// the picture in the Terminal: each character is two pixels (upper with the letter color, lower with the background)
std::string ansi_frame() {
    int w = sgl::Width(), h = sgl::Height();
    const uint32_t *px = sgl::Pixels();
    std::string out = "\033[H";
    for (int y = 0; y + 1 < h; y += 2) {
        int lf = -1, lb = -1;
        for (int x = 0; x < w; x++) {
            int f = xterm256(px[y * w + x]), b = xterm256(px[(y + 1) * w + x]);
            if (f != lf || b != lb) out += u::fmt("\033[38;5;%d;48;5;%dm", f, b);
            out += "▀";
            lf = f, lb = b;
        }
        out += "\033[0m\n";
    }
    return out;
}

bool save(const std::string &prog, const std::string &path) {
    std::string png = sgl::EncodePNG();
    int r = png.empty() ? -EIO : u::write_file(path, png, false, 0644);
    if (r < 0) {
        u::err("%s: %s: %s\n", prog.c_str(), path.c_str(), u::strerr(r).c_str());
        return false;
    }
    u::out(u::tr("%s: quadro gravado em %s (%dx%d)\n"), prog.c_str(), path.c_str(), sgl::Width(), sgl::Height());
    return true;
}

// a window of the graphical interface: canvas, buttons of the scenes (sxdemo) and the frame rate
int window_loop(int64_t win, const std::string &prog, std::string which, bool chooser) {
    const int W = 320, H = 240;
    sgl::Context *ctx = sgl::CreateContext(W, H);
    sgl::MakeCurrent(ctx);
    Scene s;
    build(s);
    bool paused = false, spinning = true, dirty = true;  // stopped and unchanged: no new frames (the screen can rest)
    int ack = 0, frames = 0;
    double last = now_s(), fps_at = last;
    std::string fps = "";
    std::string title = chooser ? u::tr("Demos 3D") : u::tr("Engrenagens");
    for (;;) {
        std::string e;
        int r;
        while ((r = appwin::next(win, paused || (!spinning && !dirty) ? 500 : 1, e)) > 0) {
            dirty = true;
            auto f = u::split(e, '\0', false);
            f.resize(4);
            ack = atoi(f[0].c_str());
            std::string id = f[2].substr(f[2].find(':') + 1);
            if (f[1] == "back") r = -1;
            else if (f[1] == "pause") paused = true;
            else if (f[1] == "resume") paused = false;
            else if (f[1] == "drag") {
                float dx = 0, dy = 0;
                sscanf(f[3].c_str(), "%f %f", &dx, &dy);
                s.roty += dx * 0.6f;
                s.rotx += dy * 0.6f;
            } else if (f[1] == "tap" && id == "1") spinning = !spinning;  // the canvas: stops and goes on
            else if (f[1] == "tap") {
                int k = atoi(id.c_str()) - 10;
                if (k >= 0 && k < 5) which = SCENES[k];
            }
            if (r < 0) break;
        }
        if (r < 0) break;
        if (paused || (!spinning && !dirty)) {
            last = now_s();
            continue;
        }
        dirty = false;
        double t = now_s();
        if (spinning) s.angle += (float)(t - last) * 70;  // degrees per second
        last = t;
        render(s, which);
        frames++;
        if (t - fps_at >= 1) {
            fps = u::fmt("%.1f FPS", frames / (t - fps_at));
            frames = 0;
            fps_at = t;
        }
        sgl::DrawText(4, 4, fps, 0xFFFFFFFF);
        std::string o;
        auto add = [&](const std::string &x) {
            o += x;
            o += '\0';
        };
        auto el = [&](const char *type, int id, const std::string &text, const std::string &extra) {
            add(type), add(std::to_string(id)), add(text), add(extra);
        };
        add(std::to_string(ack));
        add(title);
        add("1");
        add("");
        el("canvas", 1, u::fmt("%dx%d", W, H), base64(sgl::ToRGB565()));
        if (chooser) {
            el("row", -1, "", "");
            for (int k = 0; k < 3; k++) el("button", 10 + k, u::tr(SCENE_LABELS[k]), "");
            el("end", -1, "", "");
            el("row", -1, "", "");
            for (int k = 3; k < 5; k++) el("button", 10 + k, u::tr(SCENE_LABELS[k]), "");
            el("end", -1, "", "");
        }
        el("text", 2, u::fmt(u::tr("%s  ·  %llu triângulos  ·  sgl softpipe. Arraste para girar, toque para pausar."), fps.empty() ? "..." : fps.c_str(),
                             (unsigned long long)sgl::TrianglesDrawn()), "");
        appwin::post(win, o);
        double spent = now_s() - t;
        if (spent < 0.04) sys_sleep_ms((int)((0.04 - spent) * 1000));  // up to 25 frames per second
    }
    sgl::DestroyContext(ctx);
    appwin::finish(win);
    (void)prog;
    return 0;
}

// sxglgears and sxdemo share everything: the scene, the window, the Terminal and PNG
int gl_main(const char *prog, int argc, char **argv, const std::string &def, bool chooser) {
    if (argc == 2 && argv[1][0] >= '0' && argv[1][0] <= '9') {  // opened as an app: argv[1] is the window
        int64_t win = strtoll(argv[1], nullptr, 10);
        if (appwin::attach(win)) return window_loop(win, prog, def, chooser);
    }
    u::Args a(argc, argv, "osf");
    std::string which = def, out = a.val('o');
    if (!a.pos.empty()) which = a.pos[0];
    if (!known_scene(which)) {
        u::err(u::tr("%s: cena desconhecida: %s (use: engrenagens, cubo, toro, esfera, terreno)\n"), prog, which.c_str());
        return 2;
    }
    if (a.has('h')) {
        u::out(u::tr("uso: %s [cena] [-t] [-o arquivo.png] [-s LxA] [-f quadros] [-i]\n"
                     "  sem opcoes no Terminal: desenha com caracteres coloridos (Ctrl+C para sair)\n"
                     "  -o  grava um quadro em PNG     -s  tamanho (padrao 320x240)\n"
                     "  -f  numero de quadros          -i  mostra o renderizador\n"
                     "  cenas: engrenagens, cubo, toro, esfera, terreno\n"),
               prog);
        return 0;
    }
    int W = 320, H = 240, frames = atoi(a.val('f', "0").c_str());
    int wsz[2] = {0, 0};
    bool tty = sys_ioctl(1, K_IOC_WINSZ, wsz) == 0 && wsz[0] > 0;
    bool term = out.empty() && (a.has('t') || tty);
    if (a.has('s') && sscanf(a.val('s').c_str(), "%dx%d", &W, &H) != 2) {
        u::err(u::tr("%s: tamanho invalido (exemplo: 640x480)\n"), prog);
        return 2;
    }
    if (term && !a.has('s')) {
        W = std::min(160, std::max(20, wsz[0] > 0 ? wsz[0] : 80));
        H = std::max(10, ((wsz[1] > 0 ? wsz[1] : 24) - 2) * 2);
    }
    if (W < 8 || H < 8 || W > 2048 || H > 2048) {
        u::err(u::tr("%s: tamanho invalido (exemplo: 640x480)\n"), prog);
        return 2;
    }
    sgl::Context *ctx = sgl::CreateContext(W, H);
    sgl::MakeCurrent(ctx);
    if (a.has('i')) u::out("GL_RENDERER = %s\nGL_VERSION = %s\nGL_VENDOR = %s\n", sgl::GetString(sgl::RENDERER), sgl::GetString(sgl::VERSION), sgl::GetString(sgl::VENDOR));
    Scene s;
    build(s);
    int status = 0;
    if (!out.empty()) {
        if (frames <= 0) frames = 1;
        for (int i = 0; i < frames; i++, s.angle += 2) render(s, which);
        status = save(prog, out) ? 0 : 1;
    } else if (term) {
        u::write_str(1, "\033[2J\033[?25l");
        double start = now_s(), report = start;
        int n = 0, count = 0;
        while (frames <= 0 || n < frames) {
            double t = now_s();
            s.angle = (float)(t - start) * 70;
            render(s, which);
            u::write_str(1, ansi_frame());
            n++, count++;
            if (t - report >= 5) {
                u::out(u::tr("%d quadros em %.1f segundos = %.3f FPS\n"), count, t - report, count / (t - report));
                count = 0;
                report = t;
            }
            if (frames <= 0) sys_sleep_ms(30);
        }
        u::write_str(1, "\033[0m\033[?25h");
    } else {  // no Terminal and no file: measures the speed, like sxglgears without a screen
        double start = now_s();
        int n = frames > 0 ? frames : 60;
        for (int i = 0; i < n; i++, s.angle += 5) render(s, which);
        double t = now_s() - start;
        u::out(u::tr("%d quadros em %.1f segundos = %.3f FPS\n"), n, t, n / (t > 0 ? t : 1e-9));
    }
    sgl::DestroyContext(ctx);
    return status;
}

}  // namespace

int cmd_sxglgears(int argc, char **argv) { return gl_main("sxglgears", argc, argv, "engrenagens", false); }
int cmd_sxdemo(int argc, char **argv) { return gl_main("sxdemo", argc, argv, "engrenagens", true); }

int cmd_sxinfo(int argc, char **argv) {
    u::Args a(argc, argv);
    sgl::Context *ctx = sgl::CreateContext(1, 1);
    sgl::MakeCurrent(ctx);
    u::out("%s", u::tr("nome da tela: interface grafica do Shield OS\n"));
    u::out("%s", u::tr("renderizacao direta: Sim (no processador, sem GPU)\n"));
    u::out("OpenGL vendor string: %s\n", sgl::GetString(sgl::VENDOR));
    u::out("OpenGL renderer string: %s\n", sgl::GetString(sgl::RENDERER));
    u::out("OpenGL version string: %s\n", sgl::GetString(sgl::VERSION));
    if (!a.has('B')) {
        u::out("OpenGL extensions:\n");
        for (auto &e : u::split_ws(sgl::GetString(sgl::EXTENSIONS))) u::out("    %s\n", e.c_str());
        u::out("%s", u::tr("Limites:\n"));
        u::out(u::tr("    tamanho maximo de textura: %d\n"), sgl::MaxTextureSize());
        u::out("%s", u::tr("    pilha de matrizes: 32    luzes: 2    profundidade: 32 bits (float)\n"));
        u::out("%s", u::tr("    primitivas: pontos, linhas, triangulos, faixas, leques, quads, poligonos\n"));
    }
    sgl::DestroyContext(ctx);
    return 0;
}
