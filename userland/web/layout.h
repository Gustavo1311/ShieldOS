// Véu: layout. Turns the styled document into a list of things to draw (rectangles, text, images and form
// fields) with absolute positions in CSS pixels, plus the areas that react to taps.
#pragma once
#include "css.h"

#include <functional>
#include <string>
#include <vector>

namespace web {

// widths of the characters, measured by the screen that draws them (or estimated when it has not said yet)
struct Metrics {
    static constexpr uint32_t FIRST = 0x20, LAST = 0x24F;
    // [family][bold][code point - FIRST], width at 100 px
    float w[3][2][LAST - FIRST + 1];
    bool measured = false;
    Metrics();
    float width(uint32_t cp, Family f, bool bold, float size) const;
    float width(const std::string &utf8, Family f, bool bold, float size) const;
    // "family bold w0 w1 ..." lines, as the window sends them
    bool load(const std::string &text);
};

struct Op {
    enum Kind : uint8_t { Rect, Text, Image, Field } kind = Rect;
    float x = 0, y = 0, w = 0, h = 0;  // Text: x and baseline y; w is the measured width
    uint32_t color = 0;
    float radius = 0;  // Rect: rounded corners
    float size = 0;
    uint8_t flags = 0;  // 1 bold, 2 italic, 4 underline, 8 line-through
    Family family = Family::Sans;
    std::string text;   // Text; Field: label|value|options
    int id = -1;        // Image: image id; Field: field id
    std::string kind2;  // Field: text, password, search, email, number, url, tel, textarea, select
};

struct Hit {
    float x, y, w, h;
    Node *node;  // a, button, input, select, textarea, label, summary, img, iframe
};

struct ImageInfo {
    bool loaded = false;
    int width = 0, height = 0;  // natural size when loaded
    int id = -1;
};

struct LayoutResult;

struct LayoutConfig {
    float width = 400;   // viewport, CSS pixels
    float height = 800;  // the screen's height: where fixed boxes at the bottom go on a short page
    const Metrics *metrics = nullptr;
    std::function<ImageInfo(Node *)> image;  // what the browser knows about an <img>
    // the background-image of a box w x h (CSS pixels, the padding box): the browser paints it to that size
    std::function<ImageInfo(Node *, float, float)> background;
    std::string image_label = "Image", frame_label = "Blocked: %s";  // %s is the tag (iframe, video...)
    std::function<const LayoutResult *(Node *)> frame;              // the page loaded in an <iframe> (null: blocked)
    std::function<bool(Node *)> frame_coming;                       // its page is still to load: frame_wait, not blocked
    std::string frame_wait = "Loading...";
};

struct LayoutResult {
    std::vector<Op> ops;
    std::vector<Hit> hits;
    std::vector<Node *> fields;  // Field op id -> element
    float width = 0, height = 0;
    bool truncated = false;
};

LayoutResult layout(Document &doc, const LayoutConfig &cfg);

// ----- helpers shared with the text dump -----
bool is_atomic(const Node *n);
std::string apply_transform(const std::string &s, Transform t);
std::string list_marker(ListStyle ls, int index);

}  // namespace web
