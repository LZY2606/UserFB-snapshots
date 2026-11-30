// Example: render a scene with a two-phase Markov medium (mixed random
// materials) inside an axis-aligned box, using the real Renderer.
//
// Usage: markov <output_dir>
// Writes <output_dir>/markov.png and <output_dir>/markov.csv.  The CSV
// records linear radiance observations (probe rays, no gamma) and the
// phase/event counters gathered by the Markov transport.

#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "src/camera.h"
#include "src/renderer.h"
#include "src/scene.h"
#include "src/markov_medium.h"
#include "src/markov_transport.h"

int main(int argc, char **argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: markov <output_dir>\n");
        return 2;
    }
    std::string dir = argv[1];

    // Cornell-style sphere room, same construction style as src/main.cpp.
    Scene scene;
    Sphere floorS(Vec(0, 0, -1000), 1000, Material(DIFF, Vec(0.9, 0.9, 0.9)));
    Sphere backS(Vec(0, 1006, 0), 1000, Material(DIFF, Vec(0.9, 0.9, 0.9)));
    Sphere leftS(Vec(-1004, 0, 0), 1000, Material(DIFF, Vec(0.85, 0.4, 0.4)));
    Sphere rightS(Vec(1004, 0, 0), 1000, Material(DIFF, Vec(0.4, 0.4, 0.85)));
    Sphere lampS(Vec(0, 0, 110), 100, Material(EMIT, Vec(1, 1, 1), Vec(2.2, 2.2, 2.2)));
    Sphere ballS(Vec(0, 0, 1), 0.8, Material(DIFF, Vec(0.9, 0.9, 0.9)));
    scene.add(&floorS);
    scene.add(&backS);
    scene.add(&leftS);
    scene.add(&rightS);
    scene.add(&lampS);
    scene.add(&ballS);

    // Two-phase fog: a dense warm forward-scattering phase mixed with a thin
    // cool back-scattering phase.  The conditional phase state is propagated
    // with the Markov kernel, never averaged into a single Beer coefficient.
    std::shared_ptr<MarkovMedium> medium = std::make_shared<MarkovMedium>(
        MediumPhase{ 1.1, Vec(0.95, 0.90, 0.85), 0.45 },
        MediumPhase{ 0.3, Vec(0.65, 0.75, 0.95), -0.25 },
        0.9, 0.55);
    std::vector<MarkovPointLight> lights;
    lights.push_back(MarkovPointLight{ Vec(0.9, -0.9, 3.2), Vec(14, 12, 10) }); // outside the box
    lights.push_back(MarkovPointLight{ Vec(0.0, 0.5, 2.0), Vec(3, 2.5, 2) });   // inside the box
    scene.set_markov_medium(MarkovBox{ Vec(-1.6, -1.6, 0.1), Vec(1.6, 1.6, 2.6) },
                            medium, lights, 8);

    Camera camera(Vec(0, -6, 1.4), Vec(0, 0, 1.1), 160, 120);
    Renderer renderer(&scene, &camera);
    renderer.render(8);

    std::string png_path = dir + "/markov.png";
    renderer.save_image(png_path.c_str());

    // Phase/event counters accumulated during the render.
    MarkovStats render_stats = scene.markov_stats();

    std::string csv_path = dir + "/markov.csv";
    FILE *f = std::fopen(csv_path.c_str(), "w");
    if (!f) {
        std::fprintf(stderr, "cannot write %s\n", csv_path.c_str());
        return 3;
    }
    std::fprintf(f, "kind,label,value\n");
    std::fprintf(f, "phase_event,render_collisions_phase0,%llu\n",
                 (unsigned long long)render_stats.collisions[0]);
    std::fprintf(f, "phase_event,render_collisions_phase1,%llu\n",
                 (unsigned long long)render_stats.collisions[1]);
    std::fprintf(f, "phase_event,render_surface_events,%llu\n",
                 (unsigned long long)render_stats.surfaceEvents);
    std::fprintf(f, "phase_event,render_shadow_queries,%llu\n",
                 (unsigned long long)render_stats.shadowQueries);
    std::fprintf(f, "phase_event,render_posterior_updates,%llu\n",
                 (unsigned long long)render_stats.posteriorUpdates);

    // Linear observations: fixed probe rays through the fog box, averaged
    // over 64 samples each, recorded without any tone mapping.
    scene.reset_markov_stats();
    const int probe_samples = 64;
    Vec eye(0, -6, 1.4);
    for (int i = 0; i < 8; ++i) {
        unsigned short Xi[3] = { (unsigned short)(1 + i),
                                 (unsigned short)(7 + 3 * i),
                                 (unsigned short)(13 + 5 * i) };
        Vec target(-1.2 + 0.34 * i, 0.0, 1.4);
        Vec dir = (target - eye).norm();
        Vec acc;
        for (int s = 0; s < probe_samples; ++s)
            acc = acc + scene.trace_ray(Ray(eye, dir), 0, Xi);
        acc = acc * (1.0 / probe_samples);
        std::fprintf(f, "linear_observation,probe_%d_r,%.9g\n", i, acc.x);
        std::fprintf(f, "linear_observation,probe_%d_g,%.9g\n", i, acc.y);
        std::fprintf(f, "linear_observation,probe_%d_b,%.9g\n", i, acc.z);
    }
    MarkovStats probe_stats = scene.markov_stats();
    std::fprintf(f, "phase_event,probe_collisions_phase0,%llu\n",
                 (unsigned long long)probe_stats.collisions[0]);
    std::fprintf(f, "phase_event,probe_collisions_phase1,%llu\n",
                 (unsigned long long)probe_stats.collisions[1]);
    std::fprintf(f, "phase_event,probe_surface_events,%llu\n",
                 (unsigned long long)probe_stats.surfaceEvents);
    std::fprintf(f, "phase_event,probe_shadow_queries,%llu\n",
                 (unsigned long long)probe_stats.shadowQueries);
    std::fprintf(f, "phase_event,probe_posterior_updates,%llu\n",
                 (unsigned long long)probe_stats.posteriorUpdates);
    std::fclose(f);

    std::printf("wrote %s and %s\n", png_path.c_str(), csv_path.c_str());
    return 0;
}
