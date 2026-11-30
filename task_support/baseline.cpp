#include <cassert>
#include <iostream>
#define CANVAS_ITY_IMPLEMENTATION
#include "canvas_ity.hpp"

int main() {
    canvas_ity::canvas canvas(6, 2);
    canvas.set_color(canvas_ity::fill_style, 1, 0, 0, 0.5f);
    canvas.fill_rectangle(0, 0, 3, 2);
    canvas.fill_rectangle(2, 0, 3, 2);
    unsigned char pixels[6 * 2 * 4] = {};
    canvas.get_image_data(pixels, 6, 2, 24, 0, 0);
    assert(pixels[0] == 255 && pixels[3] == 127 &&
           pixels[11] == 191 && pixels[19] == 127 && pixels[23] == 0);
    std::cout << "BASELINE canvas_ity alpha=" << int(pixels[3]) << ','
              << int(pixels[11]) << ',' << int(pixels[19]) << ',' << int(pixels[23]) << '\n';
}
