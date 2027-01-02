// Véu: CSS. Parser, selectors, cascade and the computed style of each element.
#pragma once
#include "dom.h"

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace web {

enum class Display : uint8_t { Inline, Block, InlineBlock, ListItem, None, Table, TableRow, TableCell, TableGroup, TableCaption, TableColumn };
enum class Family : uint8_t { Sans, Serif, Mono };
enum class Align : uint8_t { Left, Right, Center, Justify };
enum class Space : uint8_t { Normal, Pre, NoWrap, PreWrap, PreLine };
enum class ListStyle : uint8_t { Disc, Circle, Square, Decimal, LowerAlpha, UpperAlpha, LowerRoman, UpperRoman, None };
enum class VAlign : uint8_t { Baseline, Top, Middle, Bottom, Sub, Super };
enum class Transform : uint8_t { None, Upper, Lower, Capitalize };
enum class Position : uint8_t { Static, Relative, Absolute, Fixed };  // sticky is laid out as static

// px + percent of the containing block; auto when "automatic"
struct Length {
    float px = 0, pct = 0;
    bool autom = false;
    static Length Auto() {
        Length l;
        l.autom = true;
        return l;
    }
    static Length Px(float v) {
        Length l;
        l.px = v;
        return l;
    }
    float of(float base) const { return autom ? 0 : px + pct * base / 100; }
    bool zero() const { return !autom && px == 0 && pct == 0; }
};

struct ComputedStyle {
    // inherited
    uint32_t color = 0xFF000000;
    float font_size = 16, line_height = -1;  // line_height < 0: "normal", 1.25 of the font size
    float line_factor = 0;                    // > 0: unitless multiplier, inherited as a factor
    bool bold = false, italic = false, hidden = false;
    bool invisible = false;  // opacity 0 here or on an ancestor (nothing undoes it): takes its room and its taps, draws nothing
    Family family = Family::Sans;
    Align align = Align::Left;
    Space white = Space::Normal;
    ListStyle list = ListStyle::Disc;
    Transform transform = Transform::None;
    std::shared_ptr<std::map<std::string, std::string>> vars;  // custom properties (--x)
    // not inherited
    Display display = Display::Inline;
    uint32_t background = 0;  // ARGB, 0 = transparent
    bool underline = false, strike = false;
    Length margin[4], padding[4];  // top right bottom left
    float border[4] = {0, 0, 0, 0};
    uint32_t border_color[4] = {0, 0, 0, 0};
    bool border_on[4] = {false, false, false, false};
    bool border_set = false;
    bool center_items = false;
    bool faded = false;
    bool border_box = false;  // box-sizing: border-box (a height given counts its padding)  // opacity 0 on this element (see invisible)  // a flex container with align-items: center (its content in the middle of its height)  // a border property was given (fields then draw the one of the page, or none)
    Length width = Length::Auto(), height = Length::Auto(), max_width = Length::Auto(), min_height = Length::Auto(), min_width = Length::Auto();
    VAlign valign = VAlign::Baseline;
    bool center_block = false;  // <center> and align=center
    bool positioned_away = false;
    // position: absolute and fixed leave the flow (see layout.cpp); top right bottom left, auto when not given
    Position position = Position::Static;
    Length inset[4] = {Length::Auto(), Length::Auto(), Length::Auto(), Length::Auto()};
    int z = 0;         // z-index: below the content of its containing block when negative
    Length shift[2];   // transform: translate (x, y), percent of its own box
    bool floated = false;
    Length radius;  // border-radius: one value for every corner
    // background-image: the address as written (the browser resolves it), where it goes, its size and repeat
    std::string bg_image;
    Length bg_pos[2];                                // x, y: px + % of (box - picture)
    uint8_t bg_size = 0;                             // 0 auto, 1 cover, 2 contain, 3 the lengths below
    Length bg_w = Length::Auto(), bg_h = Length::Auto();
    bool bg_rx = true, bg_ry = true;                 // repeat across, down

    float line() const;  // line height in px
};

struct Selector {
    // one compound selector: tag#id.class[attr]:pseudo, then the combinator to the one before it
    struct Attr {
        std::string name, value;
        char op = 0;  // 0 exists, '=' '~' '^' '$' '*' '|'
    };
    struct Part {
        std::string tag, id;
        std::vector<std::string> classes;
        std::vector<Attr> attrs;
        std::vector<std::string> pseudo;  // link, first-child, last-child, root, empty, checked, disabled
        std::vector<std::shared_ptr<Selector>> nots;
        std::vector<std::pair<int, int>> nth;  // a, b of :nth-child
        bool never = false;                     // :hover, ::before and others that never match here
        char comb = 0;                          // ' ' '>' '+' '~' to the previous part, 0 for the first
    };
    std::vector<Part> parts;  // left to right
    uint32_t specificity = 0;
};

struct Decl {
    std::string prop, value;
    bool important = false;
};

struct Rule {
    std::vector<std::shared_ptr<Selector>> selectors;
    std::vector<Decl> decls;
    size_t order = 0;
};

struct Sheet {
    std::vector<Rule> rules;
};

struct MediaEnv {
    float width = 400, height = 800;
};

// @media rules that do not apply are dropped while parsing
Sheet parse_css(const std::string &css, const MediaEnv &env, std::vector<std::string> *imports = nullptr);
std::vector<Decl> parse_decls(const std::string &block);
std::shared_ptr<Selector> parse_selector(const std::string &s);
bool matches(const Selector &s, const Node *n);
bool parse_color(const std::string &v, uint32_t &out, uint32_t current = 0xFF000000);

const Sheet &default_sheet();

// the cascade: computes the style of every element of the document
void apply_styles(Document &doc, const std::vector<const Sheet *> &sheets, const MediaEnv &env);

}  // namespace web
