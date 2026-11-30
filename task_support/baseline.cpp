#include "rtweekend.h"
#include "camera.h"
#include "hittable_list.h"
#include "sphere.h"
#include <cassert>
#include <sstream>

int main() {
    hittable_list world;
    camera camera;
    camera.background = color(1, .25, 0);
    camera.image_width = 2;
    camera.samples_per_pixel = 3;
    std::ostringstream ppm;
    auto* old = std::cout.rdbuf(ppm.rdbuf());
    camera.render(world);
    std::cout.rdbuf(old);
    std::istringstream read(ppm.str());
    std::string type;
    int width = 0, height = 0, intensity = 0, r = 0, g = 0, b = 0;
    read >> type >> width >> height >> intensity;
    assert(type == "P3" && width == 2 && height == 2 && intensity == 255);
    for (int p = 0; p < 4; ++p) {
        assert(read >> r >> g >> b);
        assert(r == 255 && g == 128 && b == 0);
    }
    assert(!(read >> r));
    std::cout << "BASELINE rtweekend pixels=4 spp=3 background=255,128,0\n";
    auto material = std::make_shared<lambertian>(color(.3, .4, .7));
    const sphere moving(point3(0, 0, -3), point3(1, .3, -2.7), .25, material);
    hit_record first{}, second{};
    const point3 origin(0, 0, 0);
    const vec3 direction(0, 0, -1);
    assert(moving.hit(ray(origin, direction, 0.0), interval(.001, 10), first));
    assert(std::fabs(first.t - 2.75) < 1e-12 && first.mat == material);
    assert(!moving.hit(ray(origin, direction, 1.0), interval(.001, 10), second));
    std::cout << "ROLLING_SOURCE moving_sphere hit_t0=2.75 miss_t1=1\n";
}
