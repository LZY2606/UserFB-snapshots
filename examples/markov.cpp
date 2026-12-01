// examples/markov.cpp
//
// Required Markov two-phase fog example.
//
// Usage: ./markov <output-directory>
//
// Renders a small staged scene with the real Renderer/Scene pipeline in Markov
// mode and writes:
//   <output-directory>/markov.png  - clamped RGB PNG of the linear render
//   <output-directory>/markov.csv  - per-pixel linear observations and the
//                                    recorded volume/surface phase events
//
// The scene uses only the original Sphere geometry and DIFF/SPEC/EMIT
// materials; the two-phase Markov medium and the point lights are configured
// through Scene::set_markov_medium().  Camera framing follows the same
// convention as src/main.cpp.

#include "src/camera.h"
#include "src/material.h"
#include "src/markov_medium.h"
#include "src/markov_transport.h"
#include "src/objects.h"
#include "src/renderer.h"
#include "src/scene.h"
#include "src/vector.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>

namespace {

bool ensure_directory(const std::string &path) {
    if (path.empty()) return false;
    struct stat st;
    if (::stat(path.c_str(), &st) == 0)
        return S_ISDIR(st.st_mode);
    if (::mkdir(path.c_str(), 0755) == 0)
        return true;
    return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

long file_size(const std::string &path) {
    struct stat st;
    if (::stat(path.c_str(), &st) != 0) return -1;
    return (long)st.st_size;
}

std::string fmt(double x) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.10g", x);
    return std::string(buf);
}

} // namespace

int main(int argc, char **argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s <output-directory>\n", argv[0]);
        return 2;
    }
    std::string outDir = argv[1];
    if (!ensure_directory(outDir)) {
        std::fprintf(stderr, "markov example: cannot create output directory %s\n",
                     outDir.c_str());
        return 3;
    }

    const std::string pngPath = outDir + "/markov.png";
    const std::string csvPath = outDir + "/markov.csv";

    // ---- Scene: original geometry/materials, no separate scene graph ----
    Scene scene;

    // A large sphere acts as the floor (its upper cap sits near z = -1.3).
    scene.add(new Sphere(Vec(0.0, 0.0, -6.5), 5.2,
                         Material(DIFF, Vec(0.72, 0.70, 0.66))));
    // Back wall, same giant-sphere convention as src/main.cpp.
    scene.add(new Sphere(Vec(0.0, 5.5, 1.5), 5.5,
                         Material(DIFF, Vec(0.60, 0.64, 0.70))));

    // Hero warm diffuse ball resting on the floor.
    scene.add(new Sphere(Vec(0.0, 0.0, -0.45), 0.85,
                         Material(DIFF, Vec(0.95, 0.72, 0.50))));
    // Rough specular ball using the original SPEC rule.
    scene.add(new Sphere(Vec(-1.7, 0.2, -0.75), 0.55,
                         Material(SPEC, Vec(0.70, 0.82, 0.95))));
    // Cool green diffuse ball.
    scene.add(new Sphere(Vec(1.7, -0.3, -0.80), 0.50,
                         Material(DIFF, Vec(0.55, 0.80, 0.60))));
    // Small dark blocker near the front (shadow interest).
    scene.add(new Sphere(Vec(-0.6, -1.0, -1.00), 0.30,
                         Material(DIFF, Vec(0.25, 0.25, 0.28))));
    // Visible original EMIT orb resting on the floor (also a real occluder).
    scene.add(new Sphere(Vec(1.5, 0.9, -0.98), 0.32,
                         Material(EMIT, Vec(0.0, 0.0, 0.0), Vec(6.0, 3.2, 1.4))));

    // ---- Two strongly contrasted Markov phases ----
    // Phase 0: denser cool-blue forward-scattering material.
    MediumPhase phase0;
    phase0.sigma = 0.28;
    phase0.albedo = Vec(0.40, 0.60, 0.95);
    phase0.g = 0.50;
    // Phase 1: thin warm-amber mildly backward-scattering material.
    MediumPhase phase1;
    phase1.sigma = 0.05;
    phase1.albedo = Vec(0.95, 0.75, 0.40);
    phase1.g = -0.20;

    std::shared_ptr<MarkovMedium> medium =
        std::make_shared<MarkovMedium>(phase0, phase1, 0.25, 0.35);

    MarkovBox box;
    box.lo = Vec(-3.6, -3.6, -1.6);
    box.hi = Vec(3.6, 3.6, 3.4);

    // Point lights sit above/outside the box: their shadow rays cross the
    // invisible box boundary and the kernel's S is propagated over the
    // in-box segment (current posterior for inside events, pi at entry).
    // Keeping them clear of the medium avoids point-singularity fireflies.
    std::vector<MarkovPointLight> lights;
    MarkovPointLight key;
    key.position = Vec(-2.5, -2.0, 5.2);
    key.intensity = 130.0;
    lights.push_back(key);
    MarkovPointLight fill;
    fill.position = Vec(2.8, 2.2, 4.6);
    fill.intensity = 90.0;
    lights.push_back(fill);

    const unsigned maxEvents = 5;
    scene.set_markov_medium(box, medium, lights, maxEvents);

    MarkovRecorder recorder;
    scene.set_markov_recorder(&recorder);

    // ---- Real Renderer pass (serial markov branch inside Renderer) ----
    const int W = 96, H = 72, SAMPLES = 16;
    Camera camera(Vec(0.0, -6.4, 2.1), Vec(0.0, 0.2, 0.55), W, H);
    Renderer renderer(&scene, &camera);
    renderer.render(SAMPLES);
    renderer.save_image(pngPath.c_str());

    // ---- CSV: linear observations + phase event log ----
    std::ofstream csv(csvPath.c_str(), std::ios::out | std::ios::trunc);
    if (!csv.is_open()) {
        std::fprintf(stderr, "markov example: cannot open %s for writing\n",
                     csvPath.c_str());
        return 4;
    }
    csv << "# markov two-phase fog example\n";
    csv << "# linear pixel observations (averaged samples, before PNG clamp)\n";
    csv << "obs,x,y,r,g,b\n";
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            Vec c = renderer.get_pixel(x, y);
            csv << "obs," << x << ',' << y << ','
                << fmt(c.x) << ',' << fmt(c.y) << ',' << fmt(c.z) << '\n';
        }
    }
    csv << "# transport events recorded during the Renderer run\n";
    csv << "event,ray_id,type,phase,distance,px,py,pz,"
           "qleg0,qleg1,qevent0,qevent1\n";
    for (size_t i = 0; i < recorder.records.size(); ++i) {
        const MarkovEventRecord &r = recorder.records[i];
        const char *type = r.kind == 0 ? "volume" : "surface";
        csv << "event," << r.rayId << ',' << type << ',' << r.phase << ','
            << fmt(r.distance) << ','
            << fmt(r.position.x) << ',' << fmt(r.position.y) << ','
            << fmt(r.position.z) << ','
            << fmt(r.legQ[0]) << ',' << fmt(r.legQ[1]) << ','
            << fmt(r.eventQ[0]) << ',' << fmt(r.eventQ[1]) << '\n';
    }
    csv.flush();
    csv.close();
    if (!csv.good()) {
        std::fprintf(stderr, "markov example: csv write failed\n");
        return 5;
    }

    // ---- Artifact verification (the support script also checks non-empty) ----
    long pngSize = file_size(pngPath);
    long csvSize = file_size(csvPath);
    const MarkovStats &st = scene.markov_stats();
    std::printf("MARKOV_EXAMPLE png=%s bytes=%ld csv=%s bytes=%ld events=%zu\n",
                pngPath.c_str(), pngSize, csvPath.c_str(), csvSize,
                recorder.records.size());
    std::printf("MARKOV_EXAMPLE stats collisions=[%llu,%llu] surface=%llu "
                "shadow=%llu posterior=%llu\n",
                (unsigned long long)st.collisions[0],
                (unsigned long long)st.collisions[1],
                (unsigned long long)st.surfaceEvents,
                (unsigned long long)st.shadowQueries,
                (unsigned long long)st.posteriorUpdates);
    if (pngSize <= 0 || csvSize <= 0) {
        std::fprintf(stderr, "markov example: missing or empty output\n");
        return 6;
    }
    std::puts("EXAMPLE_COMPLETE");
    return 0;
}
