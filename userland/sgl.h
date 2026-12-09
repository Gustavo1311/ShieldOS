// Shield GL (sgl): a 3D renderer made from scratch for Shield OS, inspired by Mesa 3D.
//
// The API follows OpenGL 1.x (immediate mode, matrix stacks, fixed-function lighting, display lists),
// with the "sgl" names. Everything runs on the processor ("softpipe"): vertices are transformed and
// lit, triangles are clipped against the near plane, rasterized with edge functions and perspective
// correct interpolation, tested against a 32-bit depth buffer, textured and blended into an RGBA image.
#pragma once
#include <cstdint>
#include <string>

namespace sgl {

// primitives
enum Mode { POINTS, LINES, LINE_STRIP, LINE_LOOP, TRIANGLES, TRIANGLE_STRIP, TRIANGLE_FAN, QUADS, QUAD_STRIP, POLYGON };
// capabilities
enum Cap { DEPTH_TEST = 1, CULL_FACE = 2, LIGHTING = 4, TEXTURE_2D = 8, BLEND = 16, LIGHT0 = 32, LIGHT1 = 64, NORMALIZE = 128, COLOR_MATERIAL = 256, FOG = 512 };
enum Matrix { MODELVIEW, PROJECTION };
enum Buffer { COLOR_BUFFER_BIT = 1, DEPTH_BUFFER_BIT = 2 };
enum Param { POSITION, AMBIENT, DIFFUSE, SPECULAR, EMISSION, SHININESS, AMBIENT_AND_DIFFUSE };
enum Shade { FLAT, SMOOTH };
enum Info { VENDOR, RENDERER, VERSION, EXTENSIONS };
enum Face { BACK, FRONT };

struct Context;

// ---- context: the image being drawn ----
Context *CreateContext(int width, int height);
void DestroyContext(Context *c);
void MakeCurrent(Context *c);
int Width();
int Height();
const uint32_t *Pixels();  // width * height pixels, 0xAABBGGRR (R in the low byte), first row on top
const char *GetString(Info what);
int MaxTextureSize();

// ---- state ----
void Viewport(int x, int y, int w, int h);
void ClearColor(float r, float g, float b, float a);
void Clear(int bits);
void Enable(int cap);
void Disable(int cap);
bool IsEnabled(int cap);
void ShadeModel(int mode);
void CullFace(int face);  // which side is removed (BACK by default); front faces are counter-clockwise
void LineWidth(float w);
void PointSize(float s);
void Fog(float start, float end, float r, float g, float b);  // linear fog, with FOG enabled

// ---- matrices (column-major, like OpenGL) ----
void MatrixMode(int m);
void LoadIdentity();
void PushMatrix();
void PopMatrix();
void LoadMatrixf(const float m[16]);
void MultMatrixf(const float m[16]);
void Translatef(float x, float y, float z);
void Rotatef(float degrees, float x, float y, float z);
void Scalef(float x, float y, float z);
void Frustum(double l, double r, double b, double t, double n, double f);
void Ortho(double l, double r, double b, double t, double n, double f);
void Perspective(double fovy, double aspect, double n, double f);
void LookAt(float ex, float ey, float ez, float cx, float cy, float cz, float ux, float uy, float uz);

// ---- vertices ----
void Begin(int mode);
void End();
void Vertex3f(float x, float y, float z);
inline void Vertex2f(float x, float y) { Vertex3f(x, y, 0); }
void Color4f(float r, float g, float b, float a);
inline void Color3f(float r, float g, float b) { Color4f(r, g, b, 1); }
void Normal3f(float x, float y, float z);
void TexCoord2f(float s, float t);

// ---- lighting: LIGHT0 and LIGHT1; a position with w = 0 is a direction ----
void Lightfv(int light, int pname, const float *v);
void LightModelAmbient(float r, float g, float b);
void Materialfv(int face, int pname, const float *v);
inline void Materialf(int face, int pname, float v) { Materialfv(face, pname, &v); }

// ---- textures: RGBA (0xAABBGGRR), sizes of any width and height up to MaxTextureSize ----
unsigned GenTexture();
void DeleteTexture(unsigned id);
void BindTexture(unsigned id);
void TexImage2D(int w, int h, const uint32_t *rgba);
void TexLinear(bool on);  // bilinear filter (on) or nearest

// ---- display lists: Begin/End, colors, normals and matrices recorded once and drawn many times ----
unsigned GenList();
void NewList(unsigned id);
void EndList();
void CallList(unsigned id);
void DeleteList(unsigned id);

// ---- extras of Shield GL ----
void DrawText(int x, int y, const std::string &text, uint32_t rgba, int scale = 1);  // 5x7 letters, in pixels
uint64_t TrianglesDrawn();  // since the last Clear
std::string EncodePNG();
std::string ToRGB565();  // the image as little-endian RGB565 (for the canvas of a window)

}  // namespace sgl
