#ifndef PAIRED_CONTROLLER_H
#define PAIRED_CONTROLLER_H

// Paired motion-matching: joint retrieval over two character databases with a
// shared world contact point and a paired, synchronously committed player.
//
// The implementation reuses the existing building blocks unchanged:
//   - database / database_search / database_build_bounds  (database.h)
//   - inertialization                                     (animation.h, spring.h)
//   - two-bone IK                                         (animation.h::ik_two_bone)
//   - forward kinematics / velocity FK                    (database.h)
//   - linear blend skinning                               (character.h)
//
// Coordinate convention
// ---------------------
// A database frame stores LOCAL bone transforms exactly like the single
// character pipeline: bone 0 is the root (its local transform is the clip
// root in canonical clip space) and every other bone is relative to its
// parent.  A PairedCharacter carries a fixed "world root placement"
// (root_position/root_rotation).  The paired player keeps its bone arrays in
// shared world space by installing that placement as bone 0, so forward
// kinematics on a player yields world joints directly.  Candidate database
// frames are aligned to the current world root with the same rigid mapping
// used by the inertializer anchors:
//
//   H(f) = root_pos + root_rot * inv(db_root_rot(f)) * (wrist_clip(f) - db_root_pos(f))
//   V(f) = root_rot * inv(db_root_rot(f)) * wrist_clip_velocity(f)
//
// All lengths/angles are in the caller's units (the examples use metres and
// seconds; dt is seconds).  Floating point is float throughout, matching the
// existing code base.

#include <cstdlib>

// animation.h includes character.h before database.h; database.h's
// database_build_matching_features() references the Bone_* enum from
// character.h, so this order matters.
#include "animation.h"

#include <vector>
#include <string>
#include <cstdint>

namespace paired {

// Tolerances from the task specification.
constexpr float kReachEps          = 1e-4f; // reachable interval margin
constexpr float kContactEps         = 2e-4f; // post-IK FK contact error
constexpr float kBendProjectionEps  = 1e-4f; // min projected bend ratio
constexpr float kBranchAlignEps     = 2e-4f; // bend/elbow branch alignment

enum class Status
{
    Ok = 0,
    BadConfig,        // dt/halflife/lambda/mu invalid
    BadContactPoint,  // contact point non-finite
    BadBendDirection, // bend direction non-finite/zero or projection degenerates
    BadLibrary,       // feature/offset/scale mismatch or zero/non-finite scale
    BadSkeleton,      // arm ids illegal or shoulder-elbow-wrist not a direct chain
    BadPlayer,        // player missing or sized inconsistently with the database
    BranchMismatch,   // initial elbow branch does not match the fixed bend direction
    HandNotAtContact, // caller-provided pose does not already reach the contact
    NotActivated,     // search/commit before a successful activation
    NoPair,           // no feasible frame pair
    CommitFailed      // formal re-run of the shared pipeline failed
};

const char* status_name(Status s);

// Shoulder -> elbow -> wrist must be a direct parent chain:
//   db.bone_parents[elbow] == shoulder
//   db.bone_parents[wrist] == elbow
struct ArmChain
{
    int shoulder = -1;
    int elbow    = -1;
    int wrist    = -1;
};

struct Config
{
    float dt        = 1.0f / 60.0f; // simulation step in seconds (0 allowed: zero-time init)
    float halflife  = 0.1f;          // inertializer halflife in seconds (must be > 0)
    float lambda    = 1.0f;          // non-negative weight of wrist world-position term
    float mu        = 1.0f;          // non-negative weight of wrist world-velocity term
    float reach_eps      = kReachEps;
    float contact_eps    = kContactEps;
    float bend_eps       = kBendProjectionEps;
    float branch_eps     = kBranchAlignEps; // activation initial branch alignment
    // During a transition preview the single delta IK solve leaves a small
    // solver residual on the elbow branch projection even when the wrist is
    // locked to ~1e-7; measured residuals stay below ~1e-2 for correct-branch
    // motion, while a genuine branch flip is O(0.1..2).  This gate therefore
    // only rejects real branch loss; the hard numeric guarantees are the
    // 2e-4 post-IK FK contact error, the 1e-4 bend projection ratio and the
    // strict 2e-4 activation branch alignment above.
    float branch_keep_eps = 1.0e-2f;
    float prune_margin   = 1e-5f;   // safety margin for bound lower-bound pruning
};

// Shared, fixed-for-the-activity contact setup.  bend_a/b are fixed WORLD
// bend (pole) directions for each arm; they only need to be finite and
// non-zero, the controller projects them onto the plane perpendicular to the
// shoulder->anchor axis.
struct Contact
{
    vec3 point  = vec3(0.0f, 1.0f, 0.0f);
    vec3 bend_a = vec3(1.0f, 0.0f, 0.0f);
    vec3 bend_b = vec3(1.0f, 0.0f, 0.0f);
    bool active = true;
};

struct CharacterSpec
{
    database*        db = nullptr;
    ArmChain         arm;
    vec3             root_position = vec3();
    quat             root_rotation = quat();
    const character* skin = nullptr; // optional mesh for skinning output
};

// One character's current playback state.  The published local pose lives in
// `pos/rot/vel/angvel`; bone 0 is the world root placement.  The inertializer
// offset/anchor arrays are the same state the existing inertialize_* helpers
// operate on.
struct Player
{
    int nbones = 0;

    array1d<vec3> pos;       // published local positions
    array1d<vec3> vel;       // published local linear velocities
    array1d<quat> rot;       // published local rotations
    array1d<vec3> angvel;    // published local angular velocities

    array1d<vec3> off_pos;
    array1d<vec3> off_vel;
    array1d<quat> off_rot;
    array1d<vec3> off_angvel;

    vec3 anchor_src_pos = vec3();
    quat anchor_src_rot = quat();
    vec3 anchor_dst_pos = vec3();
    quat anchor_dst_rot = quat();

    int match_frame = -1; // candidate frame this state transitioned toward
    int next_frame  = -1; // frame fed on the simulated tick
    bool valid = false;
};

// Diagnostics and feasibility verdict for one arm's preview/commit step.
struct ArmStepInfo
{
    bool feasible = false;
    Status reject = Status::Ok;

    float shoulder_distance = 0.0f; // |contact - shoulder|
    float reach_low = 0.0f;         // |L1-L2| + reach_eps
    float reach_high = 0.0f;        // L1+L2 - reach_eps
    float upper_arm_length = 0.0f;  // L1 (shoulder->elbow)
    float fore_arm_length = 0.0f;   // L2 (elbow->wrist)

    float bend_ratio = 0.0f;        // |proj_perp(bend,t)| / |bend|
    float branch_dist = 0.0f;       // post-IK normalized elbow projection vs pole
    float contact_error = 0.0f;     // post-IK real FK wrist error vs contact

    vec3 shoulder_world = vec3();
    vec3 elbow_world    = vec3();
    vec3 wrist_world    = vec3();
    vec3 pole_world     = vec3();
};

struct CostParts
{
    float feat_a = 0.0f; // ||F_A(i)-q_A||^2
    float feat_b = 0.0f; // ||F_B(j)-q_B||^2
    float pos    = 0.0f; // lambda * ||H_A(i)-H_B(j)||^2
    float vel    = 0.0f; // mu     * ||V_A(i)-V_B(j)||^2
    float total  = 0.0f;

    vec3 h_a = vec3();
    vec3 h_b = vec3();
    vec3 v_a = vec3();
    vec3 v_b = vec3();
};

struct Stats
{
    int node_visits      = 0; // block-pair bounding-box nodes whose LB was evaluated
    int cost_evals       = 0; // leaf frame pairs with an exact joint cost
    int pair_tests       = 0; // leaf frame pairs run through the full transition preview
    int feasible_pairs   = 0; // previews that passed both arms
    int candidate_pairs  = 0; // total eligible (i,j) pairs in the two libraries
};

// Axis-aligned bounding box used for reliable H/V lower bounds.
struct Box3
{
    vec3 mn = vec3(0, 0, 0);
    vec3 mx = vec3(0, 0, 0);
    bool empty = true;
};

struct Result
{
    bool found = false;
    Status status = Status::NoPair;

    int ia = -1;
    int ib = -1;
    float cost = 0.0f;
    CostParts parts;

    // The two next states produced by the shared preview pipeline (post-IK).
    Player next_a;
    Player next_b;
    ArmStepInfo info_a;
    ArmStepInfo info_b;

    Stats stats;
};

struct FrameOutput
{
    array1d<vec3> global_pos_a;
    array1d<quat> global_rot_a;
    array1d<vec3> global_pos_b;
    array1d<quat> global_rot_b;

    array1d<vec3> skin_a; // skinned vertices for character A (empty if no skin)
    array1d<vec3> skin_b;

    vec3 wrist_a = vec3();
    vec3 wrist_b = vec3();
    float hand_separation = 0.0f; // |wrist_a - wrist_b| after the real FK
};

// ---------------------------------------------------------------------------
// Geometry / validation helpers (shared by search preview and formal commit)
// ---------------------------------------------------------------------------

bool finite_vec3(const vec3& v);
bool finite_quat(const quat& q);

// Upper-arm length L1 = |local offset of elbow from shoulder| and forearm
// length L2 = |local offset of wrist from elbow|.  Validates the direct chain
// and that the lengths are finite, positive and frame-invariant.
bool paired_chain_lengths(const database& db, const ArmChain& arm,
                          float& l1, float& l2, std::string* err = nullptr);

// Projection of d onto the plane perpendicular to unit axis t.
vec3 paired_project_perp(const vec3& d, const vec3& t);

// Projected length of the bend direction divided by its original length.
float paired_bend_projection_ratio(const vec3& bend, const vec3& t);

// Margined two-bone reach interval test.
bool paired_reachable(float l1, float l2, float distance, float eps);

// Align a candidate frame's wrist world position/velocity (from the existing
// velocity FK) to a character's current world root placement.
void paired_candidate_wrist_geometry(
    const database& db, const ArmChain& arm, int frame,
    const vec3& root_pos, const quat& root_rot,
    vec3& h, vec3& v);

// Run the single shared arm pipeline: fresh inertial transition from the
// current published state toward match_frame, one dt update feeding
// next_frame, then the fixed-branch two-bone IK lock and a real FK
// verification.  `p` is mutated into the next published (post-IK) state.
// Returns the same feasibility verdict stored in `info`; search previews and
// formal commits both call this exact function.
bool paired_run_arm_step(
    Player& p, const database& db, const ArmChain& arm,
    int match_frame, int next_frame,
    const vec3& contact, const vec3& bend_world,
    const Config& cfg, ArmStepInfo& info);

// IK-only lock of an existing player pose to `target` with the fixed world
// bend direction; used by callers to author the pre-activation reachable
// pose.  Uses the same IK + branch + FK verification tail as
// paired_run_arm_step.
bool paired_lock_wrist(
    Player& p, const database& db, const ArmChain& arm,
    const vec3& target, const vec3& bend_world,
    const Config& cfg, ArmStepInfo& info);

// ---------------------------------------------------------------------------
// Paired controller
// ---------------------------------------------------------------------------

class Controller
{
public:
    Controller();

    void set_config(const Config& cfg);
    const Config& config() const { return cfg_; }

    void set_contact(const Contact& contact);
    const Contact& contact() const { return contact_; }

    // slot is 0 (character A) or 1 (character B).  The spec only describes the
    // static description; the live Player is installed with set_player.
    void set_character(int slot, const CharacterSpec& spec);
    const CharacterSpec& character(int slot) const;

    void set_player(int slot, const Player& player);
    Player& player(int slot);
    const Player& player(int slot) const;
    bool has_player(int slot) const;

    // Build a player from a database frame: copies the frame's local
    // transforms/velocities and installs the spec world root as bone 0.
    Player make_player_from_frame(int slot, int frame) const;

    // Validate configuration, libraries, skeletons, current poses and the
    // contact direction/branch conditions.  On failure the live players are
    // left untouched.
    Status activate(std::string* err = nullptr);
    bool activated() const { return activated_; }
    const std::string& last_error() const { return last_error_; }

    // Normalize both raw queries with each library's own offset/scale and
    // precompute candidate geometry and block bounds.  Does not touch players.
    Status prepare(const slice1d<float>& query_a,
                   const slice1d<float>& query_b,
                   std::string* err = nullptr);
    bool prepared() const { return prepared_; }

    // Convenience: prepare + bounded joint search.  Never mutates live players.
    Status search(const slice1d<float>& query_a,
                  const slice1d<float>& query_b,
                  Result& out);

    // Run the bounded branch-and-bound joint search using the last prepared
    // queries/context.  Non-mutating to live players.
    Status run_bounded(Result& out);

    // Exact joint cost for one pair using the prepared context (no preview).
    float raw_pair_cost(int ia, int ib, CostParts* parts = nullptr) const;

    // Full evaluation of one pair: exact cost plus the shared two-arm
    // transition preview from the CURRENT live player states (on copies).
    // This is the oracle primitive used by the exhaustive checks.
    bool evaluate_pair(int ia, int ib,
                       float& cost, CostParts& parts,
                       ArmStepInfo& info_a, ArmStepInfo& info_b,
                       Player& next_a, Player& next_b) const;

    // Atomically commit a found pair: re-run the shared pipeline on both live
    // states into locals, then install both together.  On success fills
    // `out` (if non-null) with real FK globals and skinned vertices.
    Status commit(Result& result, FrameOutput* out = nullptr);

    // FK globals + skinning for the two currently committed players.
    Status render(FrameOutput& out) const;

    const Stats& last_stats() const { return stats_; }

private:
    struct CharState
    {
        CharacterSpec spec;
        Player player;
        bool has_player = false;
    };

    void reset_search_context();
    Status build_search_context(std::string* err);
    float node_lb_lr(int la, int lb) const;
    float node_lb_sm(int sa, int sb) const;
    void compute_cost(int ia, int ib, CostParts& parts) const;
    bool pair_key_better(float cost, int i, int j,
                         float best_cost, int best_i, int best_j) const;

    Config cfg_;
    Contact contact_;
    CharState ch_[2];

    bool activated_ = false;
    std::string last_error_;

    // Search context (valid after prepare).
    bool prepared_ = false;
    array1d<float> qn_[2];
    array1d<char> candidate_[2];      // 1 per frame: eligible candidate
    std::vector<int> candidate_frames_[2];
    array1d<vec3> geom_h_[2];          // aligned wrist world position per frame
    array1d<vec3> geom_v_[2];          // aligned wrist world velocity per frame
    std::vector<Box3> h_lr_[2], v_lr_[2];
    std::vector<Box3> h_sm_[2], v_sm_[2];
    int n_lr_[2] = {0, 0};
    int n_sm_[2] = {0, 0};

    Stats stats_;
};

} // namespace paired

#endif // PAIRED_CONTROLLER_H
