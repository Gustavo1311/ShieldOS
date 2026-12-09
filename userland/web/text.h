// Véu: a page as plain text for the Terminal (sxweb -d), with numbered links like lynx -dump.
#pragma once
#include "dom.h"

#include <string>
#include <vector>

namespace web {

struct TextDump {
    std::string text;
    std::vector<Node *> links;  // [1] is links[0]
};

// the document must already have styles (apply_styles)
TextDump dump_text(Document &doc, int width = 78);

}  // namespace web
