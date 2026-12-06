#include "../paired_controller.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <sys/stat.h>
#include <vector>

// Minimal synthetic motion library: two characters with slightly different
// arm skeletons whose wrists share one world contact point while the body
// sways.

static void make_db(database& db, int nframes, int nbones, float bend, float seed)
{
    db.bone_positions.resize(nframes, nbones);
    db.bone_velocities.resize(nframes, nbones);
    db.bone_rotations.resize(nframes, nbones);
    db.bone_angular_velocities.resize(nframes, nbones);
    db.bone_parents.resize(nbones);
    db.range_starts.resize(1);
    db.range_stops.resize(1);
    db.range_starts(0) = 0;
    db.range_stops(0) = nframes;
    db.features.resize(nframes, 4);
    db.features_offset.resize(4);
    db.features_scale.resize(4);

    db.bone_parents(0) = -1;
    for (int i = 1; i < nbones; i++) db.bone_parents(i) = i - 1;

    for (int f = 0; f < nframes; f++)
    {
        float ang = 0.22f * sinf((f + seed) * 0.08f);
        for (int b = 0; b < nbones; b++)
        {
            db.bone_positions(f, b) = vec3();
            db.bone_velocities(f, b) = vec3();
            db.bone_rotations(f, b) = quat();
            db.bone_angular_velocities(f, b) = vec3();
        }
        db.bone_rotations(f, 0) = quat_from_angle_axis(ang * 0.4f, vec3(0, 0, 1));
        db.bone_rotations(f, 1) = quat_from_angle_axis(ang, vec3(0, 0, 1));
        db.bone_positions(f, 1) = vec3(0.20f, 0.60f, 0.0f);
        db.bone_positions(f, 2) = vec3(0.30f, 0.00f, 0.0f);
        db.bone_positions(f, 3) = vec3(0.20f, bend, 0.0f);
        for (int b = 4; b < nbones; b++) db.bone_positions(f, b) = vec3(0.10f, 0.02f * b, 0.0f);
        for (int j = 0; j < 4; j++)
        {
            db.features(f, j) = 0.02f * f + 0.3f * sinf((f + seed) * 0.07f + j) + 0.01f * seed;
            db.features_offset(j) = 0.0f;
            db.features_scale(j) = 1.0f;
        }
    }
    database_build_bounds(db);
}

static void world_pose(const database& db, int frame,
                       std::vector<vec3>& positions, std::vector<quat>& rotations)
{
    int n = db.nbones();
    positions.resize(n);
    rotations.resize(n);
    for (int i = 0; i < n; i++)
    {
        int p = db.bone_parents(i);
        if (p < 0)
        {
            positions[i] = db.bone_positions(frame, i);
            rotations[i] = db.bone_rotations(frame, i);
        }
        else
        {
            positions[i] = quat_mul_vec3(rotations[p], db.bone_positions(frame, i)) + positions[p];
            rotations[i] = quat_mul(rotations[p], db.bone_rotations(frame, i));
        }
    }
}

static vec3 branch_dir(vec3 shoulder, vec3 elbow, vec3 target)
{
    vec3 t = normalize(target - shoulder);
    vec3 e = elbow - shoulder;
    vec3 p = e - t * dot(e, t);
    return normalize(p);
}

int main(int argc, char** argv)
{
    std::string outdir = (argc > 1) ? argv[1] : ".";
    std::string svg_path = outdir + "/paired.svg";

    const int N = 512;
    database db_a, db_b;
    make_db(db_a, N, 6, 0.08f, 0.0f);
    make_db(db_b, N, 5, 0.10f, 2.5f);

    paired_controller controller;
    bool ok = paired_controller_init(
        controller, db_a, db_b,
        1, 2, 3,
        1, 2, 3,
        vec3(-0.25f, 0.0f, 0.0f), quat(),
        vec3(0.25f, 0.0f, 0.0f), quat(),
        0.2f, 0.05f, 1.0f / 60.0f, 0.2f);
    if (!ok) { fprintf(stderr, "init failed\n"); return 1; }

    array1d<float> qa(db_a.nfeatures());
    array1d<float> qb(db_b.nfeatures());

    std::vector<vec3> pa, pb;
    std::vector<quat> ra, rb;
    world_pose(db_a, 0, pa, ra);
    world_pose(db_b, 0, pb, rb);
    vec3 point = (pa[3] + pb[3]) * 0.5f;
    for (size_t i = 0; i < pa.size(); i++) pa[i] = pa[i] + (point - pa[3]);
    for (size_t i = 0; i < pb.size(); i++) pb[i] = pb[i] + (point - pb[3]);
    vec3 bend_a = branch_dir(pa[1], pa[2], point);
    vec3 bend_b = branch_dir(pb[1], pb[2], point);
    array1d<vec3> gpa((int)pa.size()), gpb((int)pb.size());
    array1d<quat> gra((int)ra.size()), grb((int)rb.size());
    for (int i = 0; i < (int)pa.size(); i++) gpa(i) = pa[i];
    for (int i = 0; i < (int)ra.size(); i++) gra(i) = ra[i];
    for (int i = 0; i < (int)pb.size(); i++) gpb(i) = pb[i];
    for (int i = 0; i < (int)rb.size(); i++) grb(i) = rb[i];

    if (!paired_activate_contact(controller, point, bend_a, bend_b, gpa, gra, gpb, grb))
    {
        fprintf(stderr, "contact activation rejected\n");
        return 1;
    }

    // Simple rigid vertex skin.
    auto build_skin = [](character& skin, const database& db, const std::vector<vec3>& offsets) {
        int nb = db.nbones();
        skin.positions.resize(nb);
        skin.normals.resize(nb);
        skin.texcoords.resize(nb);
        skin.triangles.resize(0);
        skin.bone_weights.resize(nb, 1);
        skin.bone_indices.resize(nb, 1);
        skin.bone_rest_positions.resize(nb);
        skin.bone_rest_rotations.resize(nb);
        for (int b = 0; b < nb; b++)
        {
            skin.bone_rest_positions(b) = offsets[b];
            skin.bone_rest_rotations(b) = quat();
            skin.positions(b) = offsets[b];
            skin.normals(b) = vec3(0, 1, 0);
            skin.texcoords(b) = vec2();
            skin.bone_weights(b, 0) = 1.0f;
            skin.bone_indices(b, 0) = (unsigned short)b;
        }
    };
    std::vector<vec3> offsets_a(db_a.nbones()), offsets_b(db_b.nbones());
    for (int b = 0; b < db_a.nbones(); b++) offsets_a[b] = db_a.bone_positions(0, b);
    for (int b = 0; b < db_b.nbones(); b++) offsets_b[b] = db_b.bone_positions(0, b);
    character skin_a, skin_b;
    build_skin(skin_a, db_a, offsets_a);
    build_skin(skin_b, db_b, offsets_b);

    const int FRAMES = 24;
    float max_hand_distance = 0.0f;

    const float W = 160.0f, H = 240.0f;
    FILE* svg = fopen(svg_path.c_str(), "w");
    if (!svg) { fprintf(stderr, "cannot write %s\n", svg_path.c_str()); return 1; }
    fprintf(svg, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n");
    fprintf(svg, "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"%.1f\" height=\"%.1f\">\n", W * FRAMES, H);
    fprintf(svg, "<rect width=\"100%%\" height=\"100%%\" fill=\"#f6f6f6\"/>\n");

    for (int f = 0; f < FRAMES; f++)
    {
        for (int j = 0; j < db_a.nfeatures(); j++) qa(j) = db_a.features((160 + f * 11) % N, j);
        for (int j = 0; j < db_b.nfeatures(); j++) qb(j) = db_b.features((160 + f * 11) % N, j);
        paired_set_query(controller, 0, qa);
        paired_set_query(controller, 1, qb);

        paired_search_result r = paired_search(controller);
        if (r.status == PAIRED_OK)
        {
            if (!paired_commit(controller, r)) break;
        }

        float da = paired_contact_error(controller, 0);
        float db = paired_contact_error(controller, 1);
        if (da > max_hand_distance) max_hand_distance = da;
        if (db > max_hand_distance) max_hand_distance = db;

        array1d<vec3> ga(db_a.nbones()), gb(db_b.nbones());
        array1d<quat> qga(db_a.nbones()), qgb(db_b.nbones());
        array1d<vec3> va(db_a.nbones()), vb(db_b.nbones());
        paired_output_vertices(controller, 0, skin_a, ga, qga, va);
        paired_output_vertices(controller, 1, skin_b, gb, qgb, vb);

        auto project = [&](vec3 p) -> vec2 {
            return vec2((p.x - p.y * 0.5f + 0.6f) * 120.0f + 20.0f, (-p.z + 1.0f) * 120.0f);
        };
        float xoff = f * W;
        fprintf(svg, "<g transform=\"translate(%.1f,0)\">\n", xoff);
        for (int i = 1; i < db_a.nbones(); i++)
        {
            vec2 a = project(ga(i - 1));
            vec2 b = project(ga(i));
            fprintf(svg, "<line x1=\"%.2f\" y1=\"%.2f\" x2=\"%.2f\" y2=\"%.2f\" stroke=\"#2b6ca3\" stroke-width=\"2\"/>\n",
                    a.x, a.y, b.x + 12.0f, b.y);
            vec2 c = project(va(i));
            fprintf(svg, "<circle cx=\"%.2f\" cy=\"%.2f\" r=\"1.8\" fill=\"#7fb3d5\"/>\n", c.x + 12.0f, c.y);
        }
        for (int i = 1; i < db_b.nbones(); i++)
        {
            vec2 a = project(gb(i - 1));
            vec2 b = project(gb(i));
            fprintf(svg, "<line x1=\"%.2f\" y1=\"%.2f\" x2=\"%.2f\" y2=\"%.2f\" stroke=\"#a33b2b\" stroke-width=\"2\"/>\n",
                    a.x, a.y, b.x - 12.0f, b.y);
            vec2 c = project(vb(i));
            fprintf(svg, "<circle cx=\"%.2f\" cy=\"%.2f\" r=\"1.8\" fill=\"#e0a59a\"/>\n", c.x - 12.0f, c.y);
        }
        vec2 contact = project(point);
        fprintf(svg, "<circle cx=\"%.2f\" cy=\"%.2f\" r=\"2.6\" fill=\"#222\"/>\n", contact.x, contact.y);
        fprintf(svg, "</g>\n");
    }
    fclose(svg);

    printf("PAIRED_EXAMPLE frames=%d max_hand_distance=%.9f svg=%s\n",
           FRAMES, max_hand_distance, svg_path.c_str());
    return 0;
}
