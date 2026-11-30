// Example render using the refractive-connection NEE mode: a room whose only light is a quad
// lamp shining through two tilted dielectric windows. The output directory is argv[1]; the
// image is written to <outdir>/refractive.ppm.

#include "rtweekend.h"
#include "refractive_connector.h"
#include "camera.h"
#include "hittable_list.h"
#include "material.h"
#include "quad.h"

#include <fstream>
#include <iostream>
#include <string>
#include <vector>


int main(int argc, char** argv) {
    std::string out_dir = (argc > 1) ? argv[1] : ".";

    auto floor_mat = make_shared<lambertian>(color(0.65, 0.65, 0.65));
    auto wall_mat  = make_shared<lambertian>(color(0.55, 0.55, 0.60));
    auto light_mat = make_shared<diffuse_light>(color(6, 6, 6));

    // Single-sided, constantly emitting quad light, also described to the camera below.
    point3 light_q(-0.75, 2.75, 5.5);
    vec3   light_u(1.5, 0, 0);
    vec3   light_v(0, -1.5, 0);
    auto light_quad = make_shared<quad>(light_q, light_u, light_v, light_mat);

    // Two tilted refractive windows between the room and the light.
    std::vector<refractive_window> windows;
    {
        refractive_window w1, w2;
        vec3 u1(1.7, 0, -0.6), v1(0, 1.8, 0);
        w1.q = point3(0.0, 1.5, 2.5) - 0.5*u1 - 0.5*v1;
        w1.u = u1;
        w1.v = v1;
        w1.eta_before = 1.0;
        w1.eta_after  = 1.5;
        vec3 u2(1.7, 0, 0), v2(0, 1.7, 0.5);
        w2.q = point3(0.2, 1.4, 3.8) - 0.5*u2 - 0.5*v2;
        w2.u = u2;
        w2.v = v2;
        w2.eta_before = 1.5;
        w2.eta_after  = 1.0;
        windows.push_back(w1);
        windows.push_back(w2);
    }

    hittable_list world;
    world.add(make_shared<quad>(point3(-4,0,-2), vec3(8,0,0), vec3(0,0,10), floor_mat));
    world.add(make_shared<quad>(point3(-4,0,6),  vec3(8,0,0), vec3(0,4,0),  wall_mat));
    world.add(light_quad);
    // The matching dielectric windows in the world (outward normals toward the receiver side).
    world.add(make_shared<quad>(windows[0].q + windows[0].v, windows[0].u, -windows[0].v,
                                make_shared<dielectric>(1.5)));
    world.add(make_shared<quad>(windows[1].q + windows[1].v, windows[1].u, -windows[1].v,
                                make_shared<dielectric>(1.0/1.5)));

    hittable_list lights;
    lights.add(light_quad);

    camera cam;
    cam.aspect_ratio      = 16.0 / 9.0;
    cam.image_width       = 192;
    cam.samples_per_pixel = 100;
    cam.max_depth         = 12;
    cam.background        = color(0,0,0);

    cam.vfov     = 50;
    cam.lookfrom = point3(0, 1.5, -2);
    cam.lookat   = point3(0, 1.3, 4);
    cam.vup      = vec3(0,1,0);

    cam.defocus_angle = 0;

    cam.set_refractive_light(light_q, light_u, light_v, windows);

    std::string path = out_dir + "/refractive.ppm";
    std::ofstream file(path.c_str());
    if (!file) {
        std::cerr << "cannot open " << path << " for writing\n";
        return 1;
    }
    std::streambuf* old_out = std::cout.rdbuf(file.rdbuf());
    cam.render(world, lights);
    std::cout.rdbuf(old_out);

    std::clog << "wrote " << path << "\n";
    return 0;
}
