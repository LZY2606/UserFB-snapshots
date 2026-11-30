// minpt: A path tracer in 300 lines of C++.
//
// This translation unit keeps the upstream CLI contract. The renderer core is
// shared with the transport tests through src/minpt_core.h, and the path
// tracing loop (with the optional bounded medium) lives in
// src/minpt_transport.cpp, exposed by minpt_transport.h.
#include "minpt_transport.h"
#include <cstdio>
#include <string>
#include <vector>

I main(I argc, C** v) {
    minpt::CliOptions opt;
    std::string err;
    if (!minpt::parse_cli_args(argc, v, opt, err)) {
        std::fprintf(stderr, "%s\n", err.c_str());
        return 2;
    }
    puts(v[1]);
    Scene sc;
    sc.load(opt.scene_path, opt.env_path, opt.env_rotation);
    sc.build();
    Obj camera;
    camera.initE(opt.lens_path, opt.camera_pos, opt.camera_lookat, V(0, 1, 0),
                 opt.vertical_fov, opt.focus_distance, opt.sensor_diagonal,
                 opt.sensor_sensitivity,
                 F(opt.width) / F(opt.height));
    minpt::RenderOptions ro;
    ro.width = opt.width;
    ro.height = opt.height;
    ro.samples = opt.samples;
    ro.max_path_length = opt.max_path_length;
    ro.seed = 0;
    const auto D = minpt::render_scene(sc, camera, ro, opt.medium);
    const I sz = opt.width * opt.height * 3;
    FILE* f = fopen(opt.output_path, "wb");
    fprintf(f, "PF\n%d %d\n-1\n", opt.width, opt.height);
    vector<float> d(sz);
    for (I y = 0; y < opt.height; y++)
        for (I x = 0; x < opt.width; x++)
            for (I i = 0; i < 3; i++)
                d[3 * (y * opt.width + x) + i] =
                    float(D[(opt.height - 1 - y) * opt.width +
                            (opt.width - 1 - x)][i]);
    fwrite(d.data(), 4, d.size(), f);
    fclose(f);
    return 0;
}
