// Véu: a small SVG renderer (logos and icons): paths, basic shapes, groups, <use>, transforms, fill and stroke,
// the <style> of the drawing by class. No text, filters, masks or clip paths; a gradient paints with a color of it.
#pragma once
#include "dom.h"
#include "image.h"

#include <functional>
#include <string>

namespace web {

// the size the drawing asks for (width/height, or its viewBox), in CSS pixels; 0 when it does not say
void svg_size(const Node *svg, float &w, float &h);

// draws the <svg> element into w x h pixels (transparent where nothing is drawn); by_id finds the targets of
// <use href="#id"> and of url(#gradient) (the document of the drawing when null)
bool render_svg(const Node *svg, int w, int h, Image &out, uint32_t current_color = 0xFF000000,
                const std::function<const Node *(const std::string &)> &by_id = nullptr);

// an .svg file: drawn at its own size times scale (at most MAX_IMAGE_SIDE); natural_w/h say its CSS size
bool decode_svg(const std::string &data, Image &out, std::string *err = nullptr, float scale = 2.5f);

}  // namespace web
