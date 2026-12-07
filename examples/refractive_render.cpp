//==============================================================================================
// examples/refractive_render.cpp
//
// Demonstrates the refractive connection NEE + cosine-continuation balance MIS path
// added to src/TheRestOfYourLife/camera.h and refractive_connector.h/.cc.
//
// The scene is built entirely with the existing TheRestOfYourLife world/BVH/material/
// camera code: a Lambert floor receiver, two tilted dielectric window quads (the same
// patches described to camera.set_refractive_light as refractive_window records) and
// one single-sided constant-emission quad light.  The rendered PPM is written to
// <argv[1]>/refractive.ppm (the output directory is passed by task_support/run.sh).
//
// Build (as task_support/run.sh target does):
//   c++ -std=c++11 -O1 -I. -Isrc -Isrc/TheRestOfYourLife \
//       -include src/TheRestOfYourLife/refractive_connector.h \
//       examples/refractive_render.cpp \
//       src/TheRestOfYourLife/refractive_connector.cc -o example
//==============================================================================================

#include "rtweekend.h"

#include "camera.h"
#include "hittable_list.h"
#include "material.h"
#include "quad.h"
#include "sphere.h"
#include "bvh.h"
#include "refractive_connector.h"

#include <fstream>
#include <iostream>
#include <string>


int main(int argc, char** argv) {
    std::string out_dir = (argc > 1) ? std::string(argv[1]) : std::string(".");
    std::string out_path = out_dir + "/refractive.ppm";

    std::srand(20261208);

    hittable_list world;
    hittable_list lights;

    auto floor_mat = make_shared<lambertian>(color(0.74, 0.72, 0.68));
    auto glass_mat = make_shared<dielectric>(1.5);
    auto frame_mat = make_shared<lambertian>(color(0.12, 0.12, 0.14));
    auto metal_mat = make_shared<metal>(color(0.85, 0.85, 0.88), 0.0);
    auto light_mat = make_shared<diffuse_light>(color(12.0, 12.0, 12.0));

    // ---- Lambert receiver: a bounded floor patch under the refractive chain ----
    // q + a*u + b*v spans x in [-2.2, 2.2] and z in [-1.3, 1.9]; cross(u,v) == +y.
    world.add(make_shared<quad>(
        point3(-2.2, 0, 1.9), vec3(4.4, 0, 0), vec3(0, 0, -3.2), floor_mat));

    // ---- The single-sided constant-emission quad light -----------------------
    // cross(light_u, light_v) == (0,-?,0): the emitting normal points down at the
    // floor / windows (same convention as quad in the Cornell box).
    point3 light_q(-1.4, 3.6, -3.6);
    vec3   light_u(2.8, 0, 0);
    vec3   light_v(0, 0, 2.4);
    auto light_quad = make_shared<quad>(light_q, light_u, light_v, light_mat);
    world.add(light_quad);
    lights.add(light_quad);

    // ---- Two tilted finite dielectric windows -------------------------------
    // Each descriptor is exactly the world quad's q/u/v; eta_before=1 (air on the
    // receiver side) and eta_after=1.5 match the dielectric(1.5) material.  The
    // quad basis is rotated about X so both panes are visibly tilted, and the
    // orientation keeps cross(u,v) on the receiver side so the R->L rays hit the
    // dielectric front face (ri = 1/1.5), matching the connector Snell ratio.
    std::vector<refractive_window> windows;

    auto add_window = [&](const point3& center, double tilt_deg,
                          double width, double height) {
        double th = degrees_to_radians(tilt_deg);
        double c = std::cos(th), s = std::sin(th);
        vec3 u0(width, 0, 0);
        vec3 v0(0, 0, height);                 // cross(u0,v0) = (0,-width*height,0)
        auto rot_x = [&](const vec3& p) {
            return vec3(p.x(),
                        c * p.y() - s * p.z(),
                        s * p.y() + c * p.z());
        };
        vec3 u = rot_x(u0);
        vec3 v = rot_x(v0);
        point3 q = center - 0.5 * u - 0.5 * v;

        refractive_window win;
        win.q = q;
        win.u = u;
        win.v = v;
        win.eta_before = 1.0;
        win.eta_after = 1.5;
        windows.push_back(win);

        world.add(make_shared<quad>(q, u, v, glass_mat));

        // A thin dark frame around the pane (four narrow quads on the same plane,
        // slightly larger than the patch) so the windows read as windows; the frame
        // stays in world and occludes like any other object.
        double fw = 0.12;
        auto frame = make_shared<hittable_list>();
        // Border bars built as quads in the window plane coordinates.
        auto bar = [&](double a0, double b0, double da, double db) {
            point3 bq = q + a0 * u + b0 * v;
            vec3 bu = da * u;
            vec3 bv = db * v;
            frame->add(make_shared<quad>(bq, bu, bv, frame_mat));
        };
        bar(-fw / width, -fw / height, 1.0 + 2 * fw / width, fw / height);   // bottom
        bar(-fw / width, 1.0,              1.0 + 2 * fw / width, fw / height); // top
        bar(-fw / width, 0.0,              fw / width, 1.0);               // left
        bar(1.0, 0.0,                      fw / width, 1.0);               // right
        world.add(frame);
    };

    add_window(point3(0.05, 1.30, -0.90), 18.0, 2.8, 2.1);
    add_window(point3(0.30, 2.45, -1.85), -15.0, 2.6, 2.0);

    // Zero-fuzz metal accent on the receiver (supported specular branch).
    world.add(make_shared<sphere>(point3(-1.4, 0.7, 0.9), 0.7, metal_mat));

    bvh_node scene_bvh(world);

    camera cam;
    cam.aspect_ratio      = 4.0 / 3.0;
    cam.image_width       = 200;
    cam.samples_per_pixel = 64;   // sqrt_spp = 8 stratified samples per axis
    cam.max_depth         = 16;
    cam.background        = color(0.0, 0.0, 0.0);

    cam.vfov     = 52;
    cam.lookfrom = point3(2.7, 1.05, 4.7);
    cam.lookat   = point3(0.0, 1.75, -1.15);
    cam.vup      = vec3(0, 1, 0);
    cam.defocus_angle = 0;

    // Enable the refractive connector NEE + balance-MIS continuation path.
    cam.set_refractive_light(light_q, light_u, light_v, windows);

    std::ofstream out(out_path.c_str(), std::ios::binary);
    if (!out) {
        std::cerr << "refractive_render: cannot open " << out_path << " for writing\n";
        return 1;
    }
    std::streambuf* old_buf = std::cout.rdbuf(out.rdbuf());
    cam.render(scene_bvh, lights);
    std::cout.rdbuf(old_buf);
    out.close();

    std::clog << "\nwrote " << out_path << "\n";
    return 0;
}
