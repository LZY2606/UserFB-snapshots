#define CANVAS_ITY_IMPLEMENTATION
#include "src/canvas_ity.hpp"
#include <cstdio>
int main(){canvas_ity::canvas c(3,1);c.set_color(canvas_ity::fill_style,1,0,0,1);c.set_global_alpha(.5f);c.fill_rectangle(0,0,2,1);c.fill_rectangle(1,0,2,1);unsigned char p[12];c.get_image_data(p,3,1,12,0,0);if(p[3]<127||p[3]>128||p[7]<191||p[7]>192||p[11]<127||p[11]>128)return 2;std::printf("BASELINE canvas alpha=%u,%u,%u overlap=source_over\n",p[3],p[7],p[11]);return 0;}
