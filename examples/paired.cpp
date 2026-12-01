// examples/paired.cpp — self-contained paired motion-matching demo.
//
// Generates two small procedural motion libraries (two different skeletons),
// builds skinned outline meshes, runs the joint paired search + synchronous
// commit for a sequence of handshake frames, and writes a multi-frame SVG
// showing the two skeletons and their skinned outlines.  It also prints the
// maximum distance between the two published hands.
//
// Build (see task_support/run.sh):
//   c++ -std=c++17 -O2 -I. paired_controller.cpp examples/paired.cpp -o example
//   ./example [output_directory]

#include <cstdlib>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <array>
#include <filesystem>

#include "paired_controller.h"

using namespace paired;

namespace {

const vec3 kContact(0.0f, 1.0f, 0.0f);
const vec3 kBendA(0.0f, 0.0f, 1.0f);
const vec3 kBendB(0.0f, 0.0f, -1.0f);
const vec3 kRootA(-0.55f, 0.0f, 0.0f);
const vec3 kRootB(0.55f, 0.0f, 0.0f);
const quat kRootBRot = quat_from_angle_axis(PIf, vec3(0.0f, 1.0f, 0.0f));
const vec3 kGoodCanonical(0.55f, 1.0f, 0.0f);

struct Topo
{
    int nbones;
    ArmChain arm;
    float l1, l2;
};

Topo topo_a() { return Topo{5, ArmChain{2, 3, 4}, 0.34f, 0.30f}; }
Topo topo_b() { return Topo{7, ArmChain{3, 4, 5}, 0.42f, 0.36f}; }

void init_db(database& db, int nf, const Topo& t)
{
    db.bone_positions.resize(nf, t.nbones);
    db.bone_rotations.resize(nf, t.nbones);
    db.bone_velocities.resize(nf, t.nbones);
    db.bone_angular_velocities.resize(nf, t.nbones);
    db.bone_positions.set(vec3());
    db.bone_rotations.set(quat());
    db.bone_velocities.set(vec3());
    db.bone_angular_velocities.set(vec3());
    db.bone_parents.resize(t.nbones);
    for (int b = 0; b < t.nbones; ++b) db.bone_parents(b) = -1;

    if (t.nbones == 5)
    {
        db.bone_parents(1) = 0;
        db.bone_parents(2) = 1;
        db.bone_parents(3) = 2;
        db.bone_parents(4) = 3;
        for (int f = 0; f < nf; ++f)
        {
            db.bone_positions(f, 1) = vec3(0, 1.00f, 0);
            db.bone_positions(f, 2) = vec3(0, 0.20f, 0);
            db.bone_positions(f, 3) = vec3(0, -t.l1, 0);
            db.bone_positions(f, 4) = vec3(0, -t.l2, 0);
        }
    }
    else
    {
        db.bone_parents(1) = 0;
        db.bone_parents(2) = 1;
        db.bone_parents(3) = 2;
        db.bone_parents(4) = 3;
        db.bone_parents(5) = 4;
        db.bone_parents(6) = 2;
        for (int f = 0; f < nf; ++f)
        {
            db.bone_positions(f, 1) = vec3(0, 0.90f, 0);
            db.bone_positions(f, 2) = vec3(0, 0.15f, 0);
            db.bone_positions(f, 3) = vec3(0, 0.15f, 0);
            db.bone_positions(f, 4) = vec3(0, -t.l1, 0);
            db.bone_positions(f, 5) = vec3(0, -t.l2, 0);
            db.bone_positions(f, 6) = vec3(0, 0.12f, 0);
        }
    }
}

// Solve one frame's arm to a canonical target with the shared IK so the
// generated library contains reachable handshake poses.
void author_arm(database& db, int f, const Topo& t, vec3 target, vec3 bend, const Config& cfg)
{
    Player p;
    p.nbones = t.nbones;
    p.pos = db.bone_positions(f);
    p.rot = db.bone_rotations(f);
    p.vel = db.bone_velocities(f);
    p.angvel = db.bone_angular_velocities(f);
    p.off_pos.resize(t.nbones); p.off_pos.zero();
    p.off_vel.resize(t.nbones); p.off_vel.zero();
    p.off_angvel.resize(t.nbones); p.off_angvel.zero();
    p.off_rot.resize(t.nbones); p.off_rot.set(quat());
    ArmStepInfo info;
    paired_lock_wrist(p, db, t.arm, target, bend, cfg, info);
    for (int b = 0; b < t.nbones; ++b) db.bone_rotations(f, b) = p.rot(b);
}

// Build a capsule-like skinned outline: one quad (two triangles) per bone
// segment, each vertex weighted to that segment's child bone.  Rest transforms
// are the bind-pose (frame 0) global FK.
void build_outline_skin(character& skin, const database& db, const Topo& t)
{
    array1d<vec3> gp(db.nbones());
    array1d<quat> gr(db.nbones());
    forward_kinematics_full(gp, gr, db.bone_positions(0), db.bone_rotations(0), db.bone_parents);
    skin.bone_rest_positions = gp;
    skin.bone_rest_rotations = gr;

    std::vector<vec3> verts;
    std::vector<unsigned short> tris;
    std::vector<unsigned short> vbone;
    std::vector<float> vweight;

    for (int i = 1; i < t.nbones; ++i)
    {
        int par = db.bone_parents(i);
        vec3 p0 = gp(par);
        vec3 p1 = gp(i);
        vec3 seg = p1 - p0;
        float sl = length(seg);
        if (sl < 1e-5f) continue;
        vec3 dir = seg / sl;
        vec3 hint = std::fabs(dot(dir, vec3(0, 0, 1))) > 0.9f ? vec3(1, 0, 0) : vec3(0, 0, 1);
        vec3 side = normalize(cross(dir, hint));
        float radius = (i == t.arm.shoulder || db.bone_parents(i) == t.arm.shoulder) ? 0.10f : 0.065f;

        unsigned short b = (unsigned short)i;
        int base = (int)verts.size();
        verts.push_back(p0 + side * radius);
        verts.push_back(p0 - side * radius);
        verts.push_back(p1 + side * radius);
        verts.push_back(p1 - side * radius);
        for (int k = 0; k < 4; ++k) { vbone.push_back(b); vweight.push_back(1.0f); }
        tris.push_back((unsigned short)(base + 0));
        tris.push_back((unsigned short)(base + 1));
        tris.push_back((unsigned short)(base + 2));
        tris.push_back((unsigned short)(base + 2));
        tris.push_back((unsigned short)(base + 1));
        tris.push_back((unsigned short)(base + 3));
    }

    int V = (int)verts.size();
    skin.positions.resize(V);
    skin.triangles.resize((int)tris.size());
    skin.bone_weights.resize(V, 1);
    skin.bone_indices.resize(V, 1);
    for (int v = 0; v < V; ++v)
    {
        skin.positions(v) = verts[v];
        skin.bone_weights(v, 0) = vweight[v];
        skin.bone_indices(v, 0) = vbone[v];
    }
    for (size_t k = 0; k < tris.size(); ++k) skin.triangles((int)k) = tris[k];
}

struct Snap
{
    int ia, ib;
    float sep;
    FrameOutput out;
};

// Tiny SVG writer with an oblique orthographic projection (x + 0.55 z).
struct SvgCanvas
{
    std::ostringstream os;
    int PW = 340, PH = 280, COLS = 4;
    float scale = 150.0f;

    vec2 proj(const FrameOutput&, const vec3& p, int px, int py) const
    {
        float sx = px + PW / 2.0f + (p.x + 0.55f * p.z) * scale;
        float sy = py + PH / 2.0f + 12.0f - (p.y - 0.85f) * scale;
        return vec2(sx, sy);
    }
    std::string f(float x) const { char b[32]; std::snprintf(b, sizeof b, "%.1f", x); return b; }

    void write(const std::string& path, const std::vector<Snap>& snaps,
               const database& dA, const database& dB)
    {
        int rows = (int)((snaps.size() + COLS - 1) / COLS);
        int W = COLS * (PW + 10) + 20;
        int H = 56 + rows * (PH + 10) + 20;
        os << "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"" << W << "\" height=\"" << H
           << "\" viewBox=\"0 0 " << W << " " << H << "\" font-family=\"Helvetica, Arial, sans-serif\">\n";
        os << "<rect width=\"100%\" height=\"100%\" fill=\"#f7f8fa\"/>\n";
        os << "<text x=\"20\" y=\"26\" font-size=\"18\" font-weight=\"bold\" fill=\"#1a202c\">"
              "Paired Motion Matching — synchronized handshake (joint retrieval + paired player)</text>\n";
        os << "<text x=\"20\" y=\"46\" font-size=\"12\" fill=\"#4a5568\">"
              "Blue = character A (5 bones, root at x=-0.55)   Orange = character B (7 bones, root at x=+0.55, yaw 180°)   "
              "Red = fixed shared contact</text>\n";

        for (size_t k = 0; k < snaps.size(); ++k)
        {
            const Snap& s = snaps[k];
            int col = (int)k % COLS;
            int row = (int)k / COLS;
            int px = 20 + col * (PW + 10);
            int py = 56 + row * (PH + 10);

            os << "<g>\n";
            os << "<rect x=\"" << px << "\" y=\"" << py << "\" width=\"" << PW << "\" height=\"" << PH
               << "\" rx=\"8\" fill=\"#ffffff\" stroke=\"#cbd5e0\"/>\n";

            // ground line y=0
            vec2 g0 = proj(s.out, vec3(-1.0f, 0.0f, 0.0f), px, py);
            vec2 g1 = proj(s.out, vec3(1.0f, 0.0f, 0.0f), px, py);
            os << "<line x1=\"" << f(g0.x) << "\" y1=\"" << f(g0.y) << "\" x2=\"" << f(g1.x)
               << "\" y2=\"" << f(g1.y) << "\" stroke=\"#e2e8f0\" stroke-width=\"1\"/>\n";

            // skinned outlines (triangles)
            draw_skin(s.out.skin_a, skinA_tris, px, py, "#2b6cb0", 0.16f);
            draw_skin(s.out.skin_b, skinB_tris, px, py, "#c05621", 0.16f);

            // skeletons
            draw_skeleton(s.out.global_pos_a, dA.bone_parents, px, py, "#2b6cb0");
            draw_skeleton(s.out.global_pos_b, dB.bone_parents, px, py, "#c05621");

            // shared contact marker
            vec2 c = proj(s.out, kContact, px, py);
            os << "<circle cx=\"" << f(c.x) << "\" cy=\"" << f(c.y) << "\" r=\"5\" fill=\"#e53e3e\" stroke=\"#ffffff\" stroke-width=\"1.5\"/>\n";

            os << "<text x=\"" << (px + 10) << "\" y=\"" << (py + 18) << "\" font-size=\"12\" font-weight=\"bold\" fill=\"#1a202c\">"
               << "frame " << k << "  pair (" << s.ia << "," << s.ib << ")</text>\n";
            char buf[128];
            std::snprintf(buf, sizeof buf, "hand distance %.2e", s.sep);
            os << "<text x=\"" << (px + 10) << "\" y=\"" << (py + PH - 10) << "\" font-size=\"11\" fill=\"#4a5568\">"
               << buf << "</text>\n";
            os << "</g>\n";
        }
        os << "</svg>\n";

        std::ofstream f(path, std::ios::binary);
        f << os.str();
    }

    std::vector<unsigned short> skinA_tris, skinB_tris;

    void draw_skin(const array1d<vec3>& verts, const std::vector<unsigned short>& tris,
                   int px, int py, const char* color, float alpha)
    {
        if (verts.size == 0 || tris.empty()) return;
        // alpha as SVG fill-opacity
        os << "<g fill=\"" << color << "\" fill-opacity=\"" << alpha
           << "\" stroke=\"" << color << "\" stroke-opacity=\"0.55\" stroke-width=\"0.6\">\n";
        for (size_t t = 0; t + 2 < tris.size(); t += 3)
        {
            if (tris[t] >= verts.size || tris[t + 1] >= verts.size || tris[t + 2] >= verts.size) continue;
            vec2 p0 = proj(FrameOutput(), verts(tris[t]), px, py);
            vec2 p1 = proj(FrameOutput(), verts(tris[t + 1]), px, py);
            vec2 p2 = proj(FrameOutput(), verts(tris[t + 2]), px, py);
            os << "<polygon points=\"" << f(p0.x) << "," << f(p0.y) << " "
               << f(p1.x) << "," << f(p1.y) << " " << f(p2.x) << "," << f(p2.y) << "\"/>\n";
        }
        os << "</g>\n";
    }

    void draw_skeleton(const array1d<vec3>& gp, const array1d<int>& parents,
                       int px, int py, const char* color)
    {
        os << "<g stroke=\"" << color << "\" stroke-width=\"3\" stroke-linecap=\"round\" fill=\"none\">\n";
        for (int i = 1; i < gp.size; ++i)
        {
            int p = parents(i);
            if (p < 0 || p >= gp.size) continue;
            vec2 a = proj(FrameOutput(), gp(p), px, py);
            vec2 b = proj(FrameOutput(), gp(i), px, py);
            os << "<line x1=\"" << f(a.x) << "\" y1=\"" << f(a.y) << "\" x2=\"" << f(b.x)
               << "\" y2=\"" << f(b.y) << "\"/>\n";
        }
        os << "</g>\n";
        os << "<g fill=\"" << color << "\">";
        for (int i = 0; i < gp.size; ++i)
        {
            vec2 p = proj(FrameOutput(), gp(i), px, py);
            os << "<circle cx=\"" << f(p.x) << "\" cy=\"" << f(p.y) << "\" r=\"2.6\"/>";
        }
        os << "</g>\n";
    }
};

} // namespace

int main(int argc, char** argv)
{
    std::string dir = (argc > 1) ? argv[1] : ".";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);

    Config cfg;
    cfg.dt = 1.0f / 60.0f;
    cfg.halflife = 0.1f;
    cfg.lambda = 1.0f;
    cfg.mu = 1.0f;

    Topo tA = topo_a(), tB = topo_b();
    const int nf = 24;
    database dA, dB;
    init_db(dA, nf, tA);
    init_db(dB, nf, tB);

    // Frame 0 is the exact contact pose; later frames add a small slow
    // handshake motion and spine sway (the shared contact stays fixed).
    // Libraries are authored in canonical space with the +z branch for both
    // skeletons; character B's world root yaw mirrors it to the world -z bend.
    author_arm(dA, 0, tA, kGoodCanonical, kBendA, cfg);
    author_arm(dB, 0, tB, kGoodCanonical, kBendA, cfg);
    for (int f = 1; f < nf; ++f)
    {
        float ph = float(f) * 0.5f;
        vec3 tgt = kGoodCanonical + vec3(0.02f * std::sinf(ph),
                                          0.01f * std::cosf(ph * 1.3f),
                                          0.02f * std::cosf(ph));
        author_arm(dA, f, tA, tgt, kBendA, cfg);
        author_arm(dB, f, tB, tgt, kBendA, cfg);
        quat sway = quat_from_angle_axis(0.06f * std::sinf(ph * 0.7f), vec3(0, 0, 1));
        dA.bone_rotations(f, 1) = sway;
        dB.bone_rotations(f, 1) = sway;
    }
    dA.range_starts.resize(1); dA.range_stops.resize(1);
    dA.range_starts(0) = 0; dA.range_stops(0) = nf;
    dB.range_starts = dA.range_starts; dB.range_stops = dA.range_stops;

    // Features: canonical wrist position (3) + phase (1), identity offset/scale.
    const int D = 4;
    dA.features.resize(nf, D); dA.features_offset.resize(D); dA.features_scale.resize(D);
    dB.features.resize(nf, D); dB.features_offset.resize(D); dB.features_scale.resize(D);
    for (int k = 0; k < D; ++k)
    {
        dA.features_offset(k) = 0; dA.features_scale(k) = 1;
        dB.features_offset(k) = 0; dB.features_scale(k) = 1;
    }
    for (int f = 0; f < nf; ++f)
    {
        vec3 wA; quat rA;
        forward_kinematics(wA, rA, dA.bone_positions(f), dA.bone_rotations(f), dA.bone_parents, tA.arm.wrist);
        vec3 wB; quat rB;
        forward_kinematics(wB, rB, dB.bone_positions(f), dB.bone_rotations(f), dB.bone_parents, tB.arm.wrist);
        dA.features(f, 0) = wA.x; dA.features(f, 1) = wA.y; dA.features(f, 2) = wA.z; dA.features(f, 3) = float(f);
        dB.features(f, 0) = wB.x; dB.features(f, 1) = wB.y; dB.features(f, 2) = wB.z; dB.features(f, 3) = float(f);
    }
    database_build_bounds(dA);
    database_build_bounds(dB);

    character skinA, skinB;
    build_outline_skin(skinA, dA, tA);
    build_outline_skin(skinB, dB, tB);

    Contact ct;
    ct.point = kContact;
    ct.bend_a = kBendA;
    ct.bend_b = kBendB;
    ct.active = true;
    Controller ctl;
    ctl.set_config(cfg);
    ctl.set_contact(ct);
    CharacterSpec sa; sa.db = &dA; sa.arm = tA.arm; sa.root_position = kRootA; sa.root_rotation = quat(); sa.skin = &skinA;
    CharacterSpec sb; sb.db = &dB; sb.arm = tB.arm; sb.root_position = kRootB; sb.root_rotation = kRootBRot; sb.skin = &skinB;
    ctl.set_character(0, sa);
    ctl.set_character(1, sb);
    ctl.set_player(0, ctl.make_player_from_frame(0, 0));
    ctl.set_player(1, ctl.make_player_from_frame(1, 0));
    if (ctl.activate() != Status::Ok)
    {
        std::fprintf(stderr, "example: activation failed: %s\n", ctl.last_error().c_str());
        return 1;
    }

    const int NF = 12;
    std::vector<Snap> snaps;
    snaps.reserve(NF);
    float maxDist = 0.0f;
    for (int f = 0; f < NF; ++f)
    {
        array1d<float> qA(D), qB(D);
        for (int k = 0; k < D; ++k) { qA(k) = dA.features(f, k); qB(k) = dB.features(f, k); }
        Result r;
        Status st = ctl.search(qA, qB, r);
        if (st != Status::Ok || !r.found)
        {
            std::fprintf(stderr, "example: frame %d search failed: %s\n", f, status_name(st));
            return 1;
        }
        FrameOutput out;
        if (ctl.commit(r, &out) != Status::Ok)
        {
            std::fprintf(stderr, "example: frame %d commit failed\n", f);
            return 1;
        }
        maxDist = std::max(maxDist, out.hand_separation);
        Snap s;
        s.ia = r.ia; s.ib = r.ib; s.sep = out.hand_separation; s.out = std::move(out);
        snaps.push_back(std::move(s));
    }

    SvgCanvas canvas;
    canvas.skinA_tris.assign(skinA.triangles.data, skinA.triangles.data + skinA.triangles.size);
    canvas.skinB_tris.assign(skinB.triangles.data, skinB.triangles.data + skinB.triangles.size);
    std::string svgPath = dir + "/paired.svg";
    canvas.write(svgPath, snaps, dA, dB);

    std::printf("EXAMPLE_FRAMES=%d\n", NF);
    std::printf("EXAMPLE_MAX_HAND_DISTANCE=%.6e (world units)\n", maxDist);
    std::printf("EXAMPLE_SVG=%s bytes=%zu\n", svgPath.c_str(), canvas.os.str().size());
    return 0;
}
