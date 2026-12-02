// Lifetime-contract regression for mapbox::util::variant.
//
// Ordered fuzz: a fixed-seed generator plus a few handwritten key sequences
// drive the public variant interface through small operation sequences.
//
// Test object types:
//   - plain_value:     records an ordinary value.
//   - throwing_value:  throws from its copy/move constructor at test-planned points.
//   - recursive_node:  stored through mapbox::util::recursive_wrapper.
//
// Every fully constructed object receives a unique test id, kept separate from
// its business value, its storage location and the variant alternative it lives
// in; two constructions with identical business values never merge. An
// independent finite-state model advances only through public operations and
// the pre-arranged exception points. The real objects use a counting log for
// successful constructions, move-out ownership transfers, destructions and
// visitor observations. The first divergence is reported by operation sequence
// number and object id; each case reports the construct/assign/fail/recover
// combinations it actually covered. The checks distinguish: access of an
// invalid state, a successfully constructed object being destroyed twice, and
// a normal recovery path that fails to reclaim an object.

#include "task_support/check.h"

#include <cstdint>
#include <cstdio>
#include <utility>
#include <vector>

#include <mapbox/recursive_wrapper.hpp>
#include <mapbox/variant.hpp>

namespace {

using mapbox::util::no_init;
using mapbox::util::recursive_wrapper;

constexpr int kSlotCount = 3;

// Published move contract of the test types: a moved-from object keeps its
// identity (its destruction is still logged for its own id) and its business
// value becomes kMovedFromValue.
constexpr int kMovedFromValue = -1000003;

struct planned_throw {}; // scheduled exception, part of the test plan

// ---------- counting log ----------

struct object_record {
    int constructions = 0;
    int destructions = 0;
    int move_outs = 0;
};

std::vector<object_record> g_objects;
long g_visitor_observations = 0;
int g_throw_countdown = -1; // -1: disarmed; otherwise the construction that reaches 0 throws
int g_op_seq = 0;
bool g_diverged = false;

long fresh_id()
{
    g_objects.push_back(object_record{});
    return static_cast<long>(g_objects.size() - 1);
}

void note_construct(long id) { g_objects[static_cast<std::size_t>(id)].constructions += 1; }
void note_destruct(long id) { g_objects[static_cast<std::size_t>(id)].destructions += 1; }
void note_move_out(long id) { g_objects[static_cast<std::size_t>(id)].move_outs += 1; }

void diverge(int op_seq, long object_id, const char* what)
{
    if (!g_diverged)
    {
        g_diverged = true;
        std::printf("DIVERGENCE op=%d object=%ld %s\n", op_seq, object_id, what);
    }
}

void maybe_throw()
{
    if (g_throw_countdown > 0)
    {
        --g_throw_countdown;
        if (g_throw_countdown == 0)
        {
            g_throw_countdown = -1;
            throw planned_throw{};
        }
    }
}

// ---------- tracked test object types ----------

struct plain_value
{
    long id;
    int value;
    plain_value() : id(fresh_id()), value(0) { note_construct(id); }
    explicit plain_value(int v) : id(fresh_id()), value(v) { note_construct(id); }
    plain_value(plain_value const& rhs) : id(fresh_id()), value(rhs.value) { note_construct(id); }
    plain_value(plain_value&& rhs) noexcept : id(fresh_id()), value(rhs.value)
    {
        note_construct(id);
        note_move_out(rhs.id);
        rhs.value = kMovedFromValue;
    }
    plain_value& operator=(plain_value const&) = delete;
    plain_value& operator=(plain_value&&) = delete;
    ~plain_value() { note_destruct(id); }
};

struct throwing_value
{
    long id;
    int value;
    // Default and value construction never throw; only copy/move construction
    // follows the test plan.
    throwing_value() : id(fresh_id()), value(0) { note_construct(id); }
    explicit throwing_value(int v) : id(fresh_id()), value(v) { note_construct(id); }
    throwing_value(throwing_value const& rhs) : id(0), value(rhs.value)
    {
        maybe_throw();
        id = fresh_id();
        note_construct(id);
    }
    throwing_value(throwing_value&& rhs) : id(0), value(rhs.value)
    {
        maybe_throw();
        id = fresh_id();
        note_construct(id);
        note_move_out(rhs.id);
        rhs.value = kMovedFromValue;
    }
    throwing_value& operator=(throwing_value const&) = delete;
    throwing_value& operator=(throwing_value&&) = delete;
    ~throwing_value() { note_destruct(id); }
};

struct recursive_node
{
    long id;
    int value;
    recursive_node() : id(fresh_id()), value(0) { note_construct(id); }
    explicit recursive_node(int v) : id(fresh_id()), value(v) { note_construct(id); }
    recursive_node(recursive_node const& rhs) : id(fresh_id()), value(rhs.value) { note_construct(id); }
    recursive_node(recursive_node&& rhs) noexcept : id(fresh_id()), value(rhs.value)
    {
        note_construct(id);
        note_move_out(rhs.id);
        rhs.value = kMovedFromValue;
    }
    recursive_node& operator=(recursive_node const&) = delete;
    recursive_node& operator=(recursive_node&&) = delete;
    ~recursive_node() { note_destruct(id); }
};

using test_variant = mapbox::util::variant<plain_value, throwing_value, recursive_wrapper<recursive_node>>;

// Normal visitor retained for observation: records the alternative and the
// business value it saw, and counts every observation.
struct observe_visitor
{
    using result_type = void;
    int alt_seen = -1;
    int value_seen = 0;
    void operator()(plain_value const& v)
    {
        alt_seen = 0;
        value_seen = v.value;
        ++g_visitor_observations;
    }
    void operator()(throwing_value const& v)
    {
        alt_seen = 1;
        value_seen = v.value;
        ++g_visitor_observations;
    }
    void operator()(recursive_node const& v)
    {
        alt_seen = 2;
        value_seen = v.value;
        ++g_visitor_observations;
    }
};

// ---------- finite-state model ----------

struct model_slot
{
    bool valid = false;
    int alt = -1; // 0 plain, 1 throwing, 2 recursive
    int value = 0;
};

struct coverage
{
    long construct[3] = {0, 0, 0};
    long a_value = 0;
    long a_same = 0;
    long a_cross = 0;
    long a_move = 0;
    long a_self = 0;
    long f_temp = 0;
    long f_internal = 0;
    long recover = 0;
    long no_init = 0;
    long visits = 0;
    long gets = 0;
};

// ---------- operations ----------

enum op_code
{
    OP_ARM_THROW,       // param: countdown to arm (test plan only, no variant access)
    OP_ASSIGN_PLAIN,    // a: slot, b: use lvalue source, param: business value
    OP_ASSIGN_THROWING, // a: slot, b: use lvalue source, param: business value
    OP_ASSIGN_RECURSIVE,// a: slot, b: use lvalue source, param: business value
    OP_COPY_ASSIGN,     // a: dst slot, b: src slot
    OP_MOVE_ASSIGN,     // a: dst slot, b: src slot (a != b; self move-assign is never generated)
    OP_SELF_COPY,       // a: slot; copy-assign from a const lvalue view of itself
    OP_REINIT_NO_INIT,  // a: slot; destroy and re-create via no_init
    OP_VISIT,           // a: slot; observe through the normal visitor
    OP_GET              // a: slot; get<> the active alternative, probe an inactive one
};

struct op_desc
{
    op_code code;
    int a;
    int b;
    int param;
};

void verify_all(test_variant const* slots, model_slot const* models)
{
    for (int i = 0; i < kSlotCount; ++i)
    {
        if (slots[i].valid() != models[i].valid)
        {
            diverge(g_op_seq, -1, "valid() disagrees with model");
        }
        else if (models[i].valid && slots[i].which() != models[i].alt)
        {
            diverge(g_op_seq, -1, "which() disagrees with model");
        }
    }
    for (std::size_t id = 0; id < g_objects.size(); ++id)
    {
        if (g_objects[id].constructions > 1)
            diverge(g_op_seq, static_cast<long>(id), "object constructed more than once");
        if (g_objects[id].destructions > 1)
            diverge(g_op_seq, static_cast<long>(id), "object destroyed more than once");
        if (g_objects[id].destructions > g_objects[id].constructions)
            diverge(g_op_seq, static_cast<long>(id), "destruction without construction");
    }
}

void run_op(test_variant* slots, model_slot* models, op_desc const& op, coverage& cov)
{
    ++g_op_seq;
    switch (op.code)
    {
    case OP_ARM_THROW:
        g_throw_countdown = op.param;
        break;

    case OP_ASSIGN_PLAIN: {
        if (op.b)
        {
            plain_value p(op.param);
            slots[op.a] = p;
        }
        else
        {
            slots[op.a] = plain_value(op.param);
        }
        model_slot& m = models[op.a];
        if (!m.valid) ++cov.recover;
        m.valid = true;
        m.alt = 0;
        m.value = op.param;
        ++cov.a_value;
        ++cov.construct[0];
        break;
    }

    case OP_ASSIGN_THROWING: {
        model_slot& m = models[op.a];
        const int c = g_throw_countdown;
        bool threw = false;
        try
        {
            if (op.b)
            {
                throwing_value t(op.param);
                slots[op.a] = t;
            }
            else
            {
                slots[op.a] = throwing_value(op.param);
            }
        }
        catch (planned_throw const&)
        {
            threw = true;
        }
        if (c == 1)
        {
            // The temporary construction is planned to throw: slot untouched.
            if (!threw) diverge(g_op_seq, -1, "planned temporary construction did not throw");
            ++cov.f_temp;
        }
        else if (c == 2)
        {
            // The construction inside the assignment is planned to throw: the
            // slot was destroyed first and stays invalid.
            if (!threw) diverge(g_op_seq, -1, "planned assignment construction did not throw");
            ++cov.f_internal;
            m.valid = false;
            m.alt = -1;
            m.value = 0;
        }
        else
        {
            if (threw) diverge(g_op_seq, -1, "unplanned throw during value assignment");
            if (!m.valid) ++cov.recover;
            m.valid = true;
            m.alt = 1;
            m.value = op.param;
            ++cov.a_value;
            ++cov.construct[1];
        }
        break;
    }

    case OP_ASSIGN_RECURSIVE: {
        if (op.b)
        {
            recursive_node node(op.param);
            slots[op.a] = node;
        }
        else
        {
            slots[op.a] = recursive_node(op.param);
        }
        model_slot& m = models[op.a];
        if (!m.valid) ++cov.recover;
        m.valid = true;
        m.alt = 2;
        m.value = op.param;
        ++cov.a_value;
        ++cov.construct[2];
        break;
    }

    case OP_COPY_ASSIGN: {
        if (op.a == op.b)
        {
            ++cov.a_self; // library self-check makes this a no-op
            break;
        }
        const model_slot before = models[op.a];
        const model_slot source = models[op.b];
        const bool expect_throw = source.valid && source.alt == 1 && g_throw_countdown == 1;
        bool threw = false;
        try
        {
            slots[op.a] = slots[op.b];
        }
        catch (planned_throw const&)
        {
            threw = true;
        }
        if (threw != expect_throw) diverge(g_op_seq, -1, "copy-assign throw outcome mismatch");
        if (threw)
        {
            ++cov.f_internal;
            models[op.a].valid = false;
            models[op.a].alt = -1;
            models[op.a].value = 0;
        }
        else
        {
            if (before.valid && source.valid)
            {
                if (before.alt == source.alt) ++cov.a_same;
                else ++cov.a_cross;
            }
            models[op.a] = source;
            if (!before.valid && source.valid) ++cov.recover;
            if (source.valid) ++cov.construct[source.alt];
        }
        break;
    }

    case OP_MOVE_ASSIGN: {
        if (op.a == op.b) break; // self move-assignment is asserted by the library: never generated
        const model_slot before = models[op.a];
        const model_slot source = models[op.b];
        const bool expect_throw = source.valid && source.alt == 1 && g_throw_countdown == 1;
        bool threw = false;
        try
        {
            slots[op.a] = std::move(slots[op.b]);
        }
        catch (planned_throw const&)
        {
            threw = true;
        }
        if (threw != expect_throw) diverge(g_op_seq, -1, "move-assign throw outcome mismatch");
        if (threw)
        {
            ++cov.f_internal;
            models[op.a].valid = false;
            models[op.a].alt = -1;
            models[op.a].value = 0;
        }
        else
        {
            if (before.valid && source.valid)
            {
                if (before.alt == source.alt) ++cov.a_same;
                else ++cov.a_cross;
            }
            ++cov.a_move;
            models[op.a] = source;
            if (source.valid)
            {
                // The moved-from source keeps its alternative and becomes a
                // moved-from shell per the published move contract.
                models[op.b].value = kMovedFromValue;
                ++cov.construct[source.alt];
            }
            if (!before.valid && source.valid) ++cov.recover;
        }
        break;
    }

    case OP_SELF_COPY: {
        test_variant const& const_view = slots[op.a]; // self copy-assignment through a const lvalue
        slots[op.a] = const_view;
        ++cov.a_self;
        break;
    }

    case OP_REINIT_NO_INIT: {
        slots[op.a].~test_variant();
        new (&slots[op.a]) test_variant(no_init{});
        models[op.a].valid = false;
        models[op.a].alt = -1;
        models[op.a].value = 0;
        ++cov.no_init;
        break;
    }

    case OP_VISIT: {
        model_slot const& m = models[op.a];
        if (m.valid)
        {
            observe_visitor vis;
            mapbox::util::apply_visitor(vis, slots[op.a]);
            ++cov.visits;
            if (vis.alt_seen != m.alt || vis.value_seen != m.value)
                diverge(g_op_seq, -1, "visitor observation disagrees with model");
        }
        break;
    }

    case OP_GET: {
        model_slot const& m = models[op.a];
        if (!m.valid) break;
        int observed = 0;
        switch (m.alt)
        {
        case 0: observed = slots[op.a].get<plain_value>().value; break;
        case 1: observed = slots[op.a].get<throwing_value>().value; break;
        default: observed = slots[op.a].get<recursive_node>().value; break;
        }
        if (observed != m.value) diverge(g_op_seq, -1, "get<> value disagrees with model");
        bool bad_access_thrown = false;
        try
        {
            if (m.alt == 0)
            {
                (void)slots[op.a].get<throwing_value>();
            }
            else
            {
                (void)slots[op.a].get<plain_value>();
            }
        }
        catch (mapbox::util::bad_variant_access const&)
        {
            bad_access_thrown = true;
        }
        if (!bad_access_thrown) diverge(g_op_seq, -1, "access to inactive alternative did not throw");
        ++cov.gets;
        break;
    }
    }
    verify_all(slots, models);
}

bool verify_final_balance()
{
    for (std::size_t id = 0; id < g_objects.size(); ++id)
    {
        object_record const& rec = g_objects[id];
        if (rec.constructions != 1 || rec.destructions != 1)
        {
            diverge(g_op_seq, static_cast<long>(id),
                    "lifetime imbalance: missing or extra destruction");
            return false;
        }
    }
    return true;
}

// ---------- sequence sources ----------

struct lcg
{
    std::uint64_t state;
    explicit lcg(std::uint64_t seed) : state(seed) {}
    std::uint32_t next()
    {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<std::uint32_t>(state >> 33);
    }
};

std::vector<op_desc> generate_sequence(std::uint64_t seed, int steps, bool allow_throw_plans)
{
    lcg rng(seed);
    std::vector<op_desc> ops;
    for (int i = 0; i < steps; ++i)
    {
        if (allow_throw_plans && (rng.next() % 8) == 0)
        {
            op_desc arm{OP_ARM_THROW, 0, 0, 1 + static_cast<int>(rng.next() % 2)};
            ops.push_back(arm);
        }
        op_desc op{OP_VISIT, 0, 0, 0};
        for (;;)
        {
            const unsigned pick = rng.next() % 100;
            const int a = static_cast<int>(rng.next() % kSlotCount);
            const int b = static_cast<int>(rng.next() % kSlotCount);
            const int val = static_cast<int>(rng.next() % 4); // few distinct values on purpose
            if (pick < 14) op = op_desc{OP_ASSIGN_PLAIN, a, static_cast<int>(rng.next() & 1), val};
            else if (pick < 26) op = op_desc{OP_ASSIGN_THROWING, a, static_cast<int>(rng.next() & 1), val};
            else if (pick < 38) op = op_desc{OP_ASSIGN_RECURSIVE, a, static_cast<int>(rng.next() & 1), val};
            else if (pick < 52) op = op_desc{OP_COPY_ASSIGN, a, b, 0};
            else if (pick < 64)
            {
                if (a == b) continue; // never generate self move-assignment
                op = op_desc{OP_MOVE_ASSIGN, a, b, 0};
            }
            else if (pick < 72) op = op_desc{OP_SELF_COPY, a, 0, 0};
            else if (pick < 76) op = op_desc{OP_REINIT_NO_INIT, a, 0, 0};
            else if (pick < 90) op = op_desc{OP_VISIT, a, 0, 0};
            else op = op_desc{OP_GET, a, 0, 0};
            break;
        }
        ops.push_back(op);
    }
    return ops;
}

std::vector<op_desc> scripted_transitions()
{
    return {
        {OP_ASSIGN_PLAIN, 0, 0, 3},     // rvalue assign into a no_init slot
        {OP_ASSIGN_THROWING, 1, 0, 1},
        {OP_ASSIGN_RECURSIVE, 2, 0, 2}, // recursive_wrapper move construction path
        {OP_VISIT, 0, 0, 0},
        {OP_COPY_ASSIGN, 0, 1, 0},      // cross-type: plain slot <- throwing slot
        {OP_COPY_ASSIGN, 1, 1, 0},      // same slot copy-assign (library self-check)
        {OP_COPY_ASSIGN, 2, 0, 0},      // cross-type: recursive slot <- throwing slot
        {OP_MOVE_ASSIGN, 2, 0, 0},      // same-type move; slot 0 becomes moved-from
        {OP_VISIT, 0, 0, 0},            // moved-from observation per move contract
        {OP_SELF_COPY, 2, 0, 0},        // self copy-assign through a const lvalue
        {OP_GET, 2, 0, 0},
        {OP_ASSIGN_PLAIN, 0, 1, 1},     // lvalue copy path
        {OP_REINIT_NO_INIT, 1, 0, 0},
        {OP_ASSIGN_RECURSIVE, 1, 0, 3}, // valid value back into an invalid slot
        {OP_VISIT, 1, 0, 0},
        {OP_GET, 0, 0, 0},
    };
}

std::vector<op_desc> scripted_exceptions()
{
    return {
        {OP_ASSIGN_PLAIN, 0, 0, 2},
        {OP_ARM_THROW, 0, 0, 1},
        {OP_ASSIGN_THROWING, 1, 0, 4},  // temporary construction throws; slot stays invalid
        {OP_ASSIGN_THROWING, 1, 0, 6},  // recovery: valid value into the invalid slot
        {OP_GET, 1, 0, 0},
        {OP_ARM_THROW, 0, 0, 2},
        {OP_ASSIGN_THROWING, 1, 1, 3},  // lvalue: temporary ok, construction inside assignment throws
        {OP_ASSIGN_PLAIN, 1, 0, 1},     // recovery
        {OP_ASSIGN_THROWING, 2, 0, 5},
        {OP_ARM_THROW, 0, 0, 1},
        {OP_COPY_ASSIGN, 0, 2, 0},      // copy from throwing source throws; slot 0 invalid
        {OP_ASSIGN_RECURSIVE, 0, 0, 2}, // recovery
        {OP_ARM_THROW, 0, 0, 1},
        {OP_MOVE_ASSIGN, 1, 2, 0},      // move from throwing source throws; slot 2 intact
        {OP_VISIT, 2, 0, 0},
        {OP_ASSIGN_THROWING, 1, 0, 7},  // recovery
        {OP_VISIT, 1, 0, 0},
        {OP_GET, 0, 0, 0},
    };
}

std::vector<op_desc> scripted_ownership()
{
    return {
        {OP_ASSIGN_RECURSIVE, 0, 0, 1}, // wrapper move construction path
        {OP_ASSIGN_RECURSIVE, 1, 1, 2}, // wrapper copy construction path
        {OP_COPY_ASSIGN, 2, 0, 0},      // variant copy of the recursive alternative
        {OP_MOVE_ASSIGN, 2, 1, 0},      // variant move of the recursive alternative
        {OP_VISIT, 1, 0, 0},            // moved-from recursive observation
        {OP_VISIT, 2, 0, 0},
        {OP_SELF_COPY, 0, 0, 0},
        {OP_GET, 0, 0, 0},
        {OP_COPY_ASSIGN, 0, 2, 0},      // same-type recursive copy
        {OP_REINIT_NO_INIT, 2, 0, 0},
        {OP_ASSIGN_RECURSIVE, 2, 1, 3}, // recovery with an lvalue node copy
        {OP_VISIT, 0, 0, 0},
        {OP_GET, 2, 0, 0},
    };
}

// ---------- case driver ----------

void print_coverage(const char* name, coverage const& cov)
{
    std::printf("COVERAGE case=%s construct(plain=%ld throwing=%ld recursive=%ld) "
                "assign(value=%ld same=%ld cross=%ld move=%ld self=%ld) "
                "fail(temp=%ld internal=%ld) recover=%ld no_init=%ld visit=%ld get=%ld "
                "objects=%zu observed=%ld\n",
                name, cov.construct[0], cov.construct[1], cov.construct[2],
                cov.a_value, cov.a_same, cov.a_cross, cov.a_move, cov.a_self,
                cov.f_temp, cov.f_internal, cov.recover, cov.no_init, cov.visits, cov.gets,
                g_objects.size(), g_visitor_observations);
}

int run_case(const char* name, std::vector<op_desc> const& ops)
{
    g_objects.clear();
    g_visitor_observations = 0;
    g_throw_countdown = -1;
    g_op_seq = 0;
    g_diverged = false;
    coverage cov;
    {
        test_variant slots[kSlotCount] = {no_init{}, no_init{}, no_init{}};
        model_slot models[kSlotCount];
        for (op_desc const& op : ops)
        {
            run_op(slots, models, op, cov);
            TASK_CHECK(!g_diverged);
        }
    } // slots are destroyed here; the balance check below sees every destruction
    TASK_CHECK(verify_final_balance());
    TASK_CHECK(!g_diverged);
    print_coverage(name, cov);
    return 0;
}

int case_transitions_scripted() { return run_case("transitions_scripted", scripted_transitions()); }
int case_transitions_seeded() { return run_case("transitions_seeded", generate_sequence(0x9e3779b97f4a7c15ULL, 60, false)); }
int case_exceptions_scripted() { return run_case("exceptions_scripted", scripted_exceptions()); }
int case_exceptions_seeded() { return run_case("exceptions_seeded", generate_sequence(0x243f6a8885a308d3ULL, 90, true)); }
int case_ownership_scripted() { return run_case("ownership_scripted", scripted_ownership()); }
int case_ownership_seeded() { return run_case("ownership_seeded", generate_sequence(0x452821e638d01377ULL, 90, true)); }

} // namespace

const struct task_case task_cases[] = {
    {"transitions", "scripted_key_sequence", case_transitions_scripted},
    {"transitions", "seeded_sequence", case_transitions_seeded},
    {"exceptions", "scripted_throw_points", case_exceptions_scripted},
    {"exceptions", "seeded_throw_points", case_exceptions_seeded},
    {"ownership", "scripted_recursive_copy_move", case_ownership_scripted},
    {"ownership", "seeded_ownership", case_ownership_seeded},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
