// Tests for library guard functions with one-directional nullability contracts
// (<not-null-when result="true|false"/> inside <arg>) and their propagation
// through ValueFlow conditions.
//
// Guard semantics used by this fixture (configured in GUARD_CFG below):
//   ready(p)      - pure guard; when the result is true, p is not null.
//                   A false result says nothing about p.
//   accept(p)     - pure guard; when the result is false, p is not null.
//                   A true result says nothing about p.
//   ready_pair(p,q) - pure guard; when the result is true, both p and q are
//                   not null. A false result says nothing.
//   observe(p)    - pure sink used only to read back ValueFlow facts at a
//                   program point. It never dereferences and never
//                   invalidates facts about its argument.
//   peek(p)       - pure predicate sink used as the right-hand side of
//                   short-circuit operators; like observe it cannot
//                   invalidate facts.
// All snippets are benign: unknown pointers are only ever passed to
// observe()/peek(), and every dereference is protected by a real guard.

#include "lib/check.h"
#include "checknullpointer.h"
#include "errorlogger.h"
#include "library.h"
#include "settings.h"
#include "token.h"
#include "tokenize.h"
#include "vfvalue.h"

#include <tinyxml2.h>

#include <sstream>
#include <string>
#include <vector>

#include "task_support/check.h"

// Library::load(const tinyxml2::XMLDocument&) is private; Library befriends
// LibraryHelper for testing (same pattern as test/helpers.h).
struct LibraryHelper {
    static Library::Error loadxmldoc(Library& lib, const tinyxml2::XMLDocument& doc)
    {
        return lib.load(doc);
    }
};

namespace {

const char GUARD_CFG[] =
    "<?xml version=\"1.0\"?>"
    "<def format=\"2\">"
    "<function name=\"ready\"><pure/><arg nr=\"1\" direction=\"in\"><not-null-when result=\"true\"/></arg></function>"
    "<function name=\"accept\"><pure/><arg nr=\"1\" direction=\"in\"><not-null-when result=\"false\"/></arg></function>"
    "<function name=\"ready_pair\"><pure/><arg nr=\"1\" direction=\"in\"><not-null-when result=\"true\"/></arg>"
    "<arg nr=\"2\" direction=\"in\"><not-null-when result=\"true\"/></arg></function>"
    "<function name=\"observe\"><pure/><arg nr=\"1\" direction=\"in\"/></function>"
    "<function name=\"peek\"><pure/><arg nr=\"1\" direction=\"in\"/></function>"
    "<function name=\"ready_num\"><pure/><arg nr=\"1\" direction=\"in\"><not-null-when result=\"true\"/></arg></function>"
    "</def>";

const char PRELUDE[] =
    "void observe(const int*);\n"
    "bool peek(const int*);\n"
    "bool ready(const int*);\n"
    "bool accept(const int*);\n"
    "bool ready_pair(const int*, const int*);\n"
    "bool ready_num(int);\n"
    "bool opaque(const int*);\n";

struct Logger : ErrorLogger {
    std::vector<ErrorMessage> errors;
    void reportOut(const std::string&, Color) override {}
    void reportErr(const ErrorMessage& e) override { errors.push_back(e); }
};

Library::Error loadCfg(Library& lib, const std::string& xml)
{
    tinyxml2::XMLDocument doc;
    doc.Parse(xml.c_str(), xml.size());
    return LibraryHelper::loadxmldoc(lib, doc);
}

bool isCallTo(const Token* t, const char* name)
{
    return t->str() == name && Token::simpleMatch(t->next(), "(") && t->next()->astOperand1() == t;
}

const Token* findCall(const Token* tokens, const char* name)
{
    for (const Token* t = tokens; t; t = t->next()) {
        if (isCallTo(t, name))
            return t;
    }
    return nullptr;
}

struct Observation {
    const Token* arg = nullptr;
    bool impossibleZero = false; // int 0 is impossible: the argument is known not null here
    bool knownZero = false;      // int 0 is known: the argument is known null here
    const Token* condition = nullptr;
    bool conditionInErrorPath = false;
};

struct AnalysisResult {
    std::vector<Observation> observations;
    int errorDiagnostics = 0;
    int otherDiagnostics = 0;
    bool checkerRan = false;
};

bool analyse(const std::string& code, AnalysisResult& result)
{
    Settings settings;
    Logger logger;
    if (loadCfg(settings.library, GUARD_CFG).errorcode != Library::ErrorCode::OK)
        return false;
    Tokenizer tokenizer(settings, logger);
    std::istringstream input(code);
    if (!tokenizer.list.createTokens(input, "guard.cpp"))
        return false;
    if (!tokenizer.simplifyTokens1(""))
        return false;
    for (const Token* t = tokenizer.tokens(); t; t = t->next()) {
        if (!isCallTo(t, "observe") && !isCallTo(t, "peek"))
            continue;
        const Token* arg = t->next()->astOperand2();
        if (!arg)
            continue;
        Observation obs;
        obs.arg = arg;
        for (const ValueFlow::Value& v : arg->values()) {
            if (!v.isIntValue() || v.intvalue != 0)
                continue;
            if (v.isImpossible()) {
                obs.impossibleZero = true;
                obs.condition = v.condition;
                for (const ErrorPathItem& item : v.errorPath) {
                    if (item.first == v.condition)
                        obs.conditionInErrorPath = true;
                }
            }
            if (v.isKnown())
                obs.knownZero = true;
        }
        result.observations.push_back(obs);
    }
    for (Check* checker : Check::instances()) {
        if (dynamic_cast<CheckNullPointer*>(checker)) {
            checker->runChecks(tokenizer, &logger);
            result.checkerRan = true;
        }
    }
    for (const ErrorMessage& e : logger.errors) {
        if (e.severity == Severity::error)
            ++result.errorDiagnostics;
        else if (e.severity == Severity::warning || e.severity == Severity::style ||
                 e.severity == Severity::performance || e.severity == Severity::portability)
            ++result.otherDiagnostics;
    }
    return true;
}

// ---------------------------------------------------------------- contracts

int case_contracts_load_valid()
{
    {
        Library lib;
        const Library::Error err = loadCfg(lib, "<def format=\"2\"><function name=\"g\"><pure/><arg nr=\"1\"><not-null-when result=\"true\"/></arg></function></def>");
        TASK_CHECK(err.errorcode == Library::ErrorCode::OK);
        TASK_CHECK(lib.functions().at("g").argumentChecks.at(1).notNullWhen == 1);
        // stored separately from the unconditional <not-null/>
        TASK_CHECK(!lib.functions().at("g").argumentChecks.at(1).notnull);
    }
    {
        Library lib;
        const Library::Error err = loadCfg(lib, "<def format=\"2\"><function name=\"g\"><pure/><arg nr=\"1\"><not-null-when result=\"false\"/></arg></function></def>");
        TASK_CHECK(err.errorcode == Library::ErrorCode::OK);
        TASK_CHECK(lib.functions().at("g").argumentChecks.at(1).notNullWhen == -1);
    }
    {
        // <pure/> after <arg/> must not matter
        Library lib;
        const Library::Error err = loadCfg(lib, "<def format=\"2\"><function name=\"g\"><arg nr=\"1\"><not-null-when result=\"true\"/></arg><pure/></function></def>");
        TASK_CHECK(err.errorcode == Library::ErrorCode::OK);
        TASK_CHECK(lib.functions().at("g").argumentChecks.at(1).notNullWhen == 1);
    }
    {
        // plain unconditional <not-null/> still loads and sets no relation
        Library lib;
        const Library::Error err = loadCfg(lib, "<def format=\"2\"><function name=\"g\"><arg nr=\"1\"><not-null/></arg></function></def>");
        TASK_CHECK(err.errorcode == Library::ErrorCode::OK);
        TASK_CHECK(lib.functions().at("g").argumentChecks.at(1).notnull);
        TASK_CHECK(lib.functions().at("g").argumentChecks.at(1).notNullWhen == 0);
    }
    {
        // the pre-existing cfg keeps loading
        Library lib;
        TASK_CHECK(lib.load(nullptr, "task_support/benign.cfg").errorcode == Library::ErrorCode::OK);
    }
    return 0;
}

int case_contracts_reject_invalid()
{
    const struct {
        const char* xml;
        Library::ErrorCode code;
    } bad[] = {
        // missing result attribute
        {"<def format=\"2\"><function name=\"g\"><pure/><arg nr=\"1\"><not-null-when/></arg></function></def>", Library::ErrorCode::MISSING_ATTRIBUTE},
        // result value that is not true/false
        {"<def format=\"2\"><function name=\"g\"><pure/><arg nr=\"1\"><not-null-when result=\"maybe\"/></arg></function></def>", Library::ErrorCode::BAD_ATTRIBUTE_VALUE},
        // duplicate relation for the same argument
        {"<def format=\"2\"><function name=\"g\"><pure/><arg nr=\"1\"><not-null-when result=\"true\"/><not-null-when result=\"false\"/></arg></function></def>", Library::ErrorCode::BAD_XML},
        // duplicate relation spread over two <arg> blocks
        {"<def format=\"2\"><function name=\"g\"><pure/><arg nr=\"1\"><not-null-when result=\"true\"/></arg><arg nr=\"1\"><not-null-when result=\"false\"/></arg></function></def>", Library::ErrorCode::BAD_XML},
        // nr that is not a positive argument number
        {"<def format=\"2\"><function name=\"g\"><pure/><arg nr=\"0\"><not-null-when result=\"true\"/></arg></function></def>", Library::ErrorCode::BAD_ATTRIBUTE_VALUE},
        {"<def format=\"2\"><function name=\"g\"><pure/><arg nr=\"any\"><not-null-when result=\"true\"/></arg></function></def>", Library::ErrorCode::BAD_ATTRIBUTE_VALUE},
        // guard contracts require a pure function
        {"<def format=\"2\"><function name=\"g\"><arg nr=\"1\"><not-null-when result=\"true\"/></arg></function></def>", Library::ErrorCode::BAD_XML},
    };
    for (const auto& b : bad) {
        Library lib;
        const Library::Error err = loadCfg(lib, b.xml);
        TASK_CHECK(err.errorcode == b.code);
        TASK_CHECK(!err.reason.empty());
    }
    return 0;
}

int case_contracts_query_relation()
{
    Settings settings;
    Logger logger;
    TASK_CHECK(loadCfg(settings.library, GUARD_CFG).errorcode == Library::ErrorCode::OK);
    Tokenizer tokenizer(settings, logger);
    std::istringstream input(std::string(PRELUDE) +
                             "void f(const int* p, const int* q) { if (ready(p)) {} if (accept(p)) {} if (ready_pair(p, q)) {} observe(p); if (opaque(p)) {} }");
    TASK_CHECK(tokenizer.list.createTokens(input, "guard.cpp"));
    TASK_CHECK(tokenizer.simplifyTokens1(""));
    const Token* ready = findCall(tokenizer.tokens(), "ready");
    const Token* accept = findCall(tokenizer.tokens(), "accept");
    const Token* pair = findCall(tokenizer.tokens(), "ready_pair");
    const Token* observe = findCall(tokenizer.tokens(), "observe");
    const Token* opaque = findCall(tokenizer.tokens(), "opaque");
    TASK_CHECK(ready && accept && pair && observe && opaque);
    TASK_CHECK(settings.library.notNullWhenResult(ready, 1) == 1);
    TASK_CHECK(settings.library.notNullWhenResult(ready, 2) == 0);
    TASK_CHECK(settings.library.notNullWhenResult(accept, 1) == -1);
    TASK_CHECK(settings.library.notNullWhenResult(pair, 1) == 1);
    TASK_CHECK(settings.library.notNullWhenResult(pair, 2) == 1);
    // no contract configured
    TASK_CHECK(settings.library.notNullWhenResult(observe, 1) == 0);
    // call cannot be bound to a library function
    TASK_CHECK(settings.library.notNullWhenResult(opaque, 1) == 0);
    // a guard is not an unconditional not-null function
    TASK_CHECK(!settings.library.isnullargbad(ready, 1));
    return 0;
}

// ----------------------------------------------------------------- branches

int case_branches_direct_if()
{
    AnalysisResult res;
    TASK_CHECK(analyse(std::string(PRELUDE) + "void f(int* p) { if (ready(p)) { *p = 1; observe(p); } }", res));
    TASK_CHECK(res.checkerRan);
    TASK_CHECK(res.observations.size() == 1);
    const Observation& obs = res.observations[0];
    TASK_CHECK(obs.impossibleZero);
    TASK_CHECK(!obs.knownZero);
    // the fact points back at the guard call
    TASK_CHECK(obs.condition != nullptr);
    TASK_CHECK(obs.conditionInErrorPath);
    // the guarded dereference is benign for the real checker
    TASK_CHECK(res.errorDiagnostics == 0);
    TASK_CHECK(res.otherDiagnostics == 0);
    return 0;
}

int case_branches_condition_source()
{
    Settings settings;
    Logger logger;
    TASK_CHECK(loadCfg(settings.library, GUARD_CFG).errorcode == Library::ErrorCode::OK);
    Tokenizer tokenizer(settings, logger);
    std::istringstream input(std::string(PRELUDE) + "void f(const int* p) { if (ready(p)) { observe(p); } }");
    TASK_CHECK(tokenizer.list.createTokens(input, "guard.cpp"));
    TASK_CHECK(tokenizer.simplifyTokens1(""));
    const Token* call = findCall(tokenizer.tokens(), "ready");
    TASK_CHECK(call != nullptr);
    const Token* paren = call->next();
    const Token* obsCall = findCall(tokenizer.tokens(), "observe");
    TASK_CHECK(obsCall != nullptr);
    const Token* arg = obsCall->next()->astOperand2();
    TASK_CHECK(arg != nullptr);
    bool found = false;
    for (const ValueFlow::Value& v : arg->values()) {
        if (v.isIntValue() && v.intvalue == 0 && v.isImpossible()) {
            // condition/errorPath point at the guard call token in the token list
            TASK_CHECK(v.condition == paren);
            bool inPath = false;
            for (const ErrorPathItem& item : v.errorPath) {
                if (item.first == paren)
                    inPath = true;
            }
            TASK_CHECK(inPath);
            found = true;
        }
    }
    TASK_CHECK(found);
    return 0;
}

int case_branches_negated_early_return()
{
    AnalysisResult res;
    TASK_CHECK(analyse(std::string(PRELUDE) + "void f(const int* p) { if (!ready(p)) { return; } observe(p); }", res));
    TASK_CHECK(res.checkerRan);
    TASK_CHECK(res.observations.size() == 1);
    TASK_CHECK(res.observations[0].impossibleZero);
    TASK_CHECK(!res.observations[0].knownZero);
    TASK_CHECK(res.errorDiagnostics == 0);
    return 0;
}

int case_branches_unknown_side()
{
    AnalysisResult res;
    TASK_CHECK(analyse(std::string(PRELUDE) +
                       "void f(const int* p) { if (ready(p)) {} else { observe(p); } }\n"
                       "void g(const int* p) { if (ready(p)) {} observe(p); }",
                       res));
    TASK_CHECK(res.observations.size() == 2);
    // the false edge of a result="true" guard stays unknown
    TASK_CHECK(!res.observations[0].impossibleZero);
    TASK_CHECK(!res.observations[0].knownZero);
    // a fact that only holds on one edge must not become a global fact after the join
    TASK_CHECK(!res.observations[1].impossibleZero);
    TASK_CHECK(!res.observations[1].knownZero);
    TASK_CHECK(res.errorDiagnostics == 0);
    return 0;
}

int case_branches_false_result()
{
    AnalysisResult res;
    TASK_CHECK(analyse(std::string(PRELUDE) +
                       "void f(const int* p) { if (accept(p)) { return; } observe(p); }\n"
                       "void g(const int* p) { if (accept(p)) { observe(p); } }",
                       res));
    TASK_CHECK(res.observations.size() == 2);
    // accept() returned false on the path after the early return: p is not null
    TASK_CHECK(res.observations[0].impossibleZero);
    // the true edge of a result="false" guard stays unknown
    TASK_CHECK(!res.observations[1].impossibleZero);
    TASK_CHECK(!res.observations[1].knownZero);
    TASK_CHECK(res.errorDiagnostics == 0);
    return 0;
}

int case_branches_short_circuit()
{
    AnalysisResult res;
    TASK_CHECK(analyse(std::string(PRELUDE) +
                       "void f(const int* p, const int* q) { if (ready(p) && ready(q)) { observe(p); observe(q); } }\n"
                       "void g(const int* p) { if (!ready(p) || peek(p)) {} }\n"
                       "void h(const int* p, const int* q) { if (ready_pair(p, q)) { observe(p); observe(q); } }",
                       res));
    TASK_CHECK(res.observations.size() == 5);
    // && chain: both arguments are not null in the body
    TASK_CHECK(res.observations[0].impossibleZero);
    TASK_CHECK(res.observations[1].impossibleZero);
    // || chain: the right-hand side is only reached when ready(p) held
    TASK_CHECK(res.observations[2].impossibleZero);
    // one call, two contracted arguments
    TASK_CHECK(res.observations[3].impossibleZero);
    TASK_CHECK(res.observations[4].impossibleZero);
    TASK_CHECK(res.errorDiagnostics == 0);
    return 0;
}

int case_branches_no_contract()
{
    AnalysisResult res;
    TASK_CHECK(analyse(std::string(PRELUDE) +
                       "void f(const int* p) { if (opaque(p)) { observe(p); } }\n"
                       "void g(const int* p, bool (*fp)(const int*)) { if (fp(p)) { observe(p); } }\n"
                       "void h(const int* p) { if (p) { observe(p); } }\n"
                       "void n(int x) { if (ready_num(x)) { } }",
                       res));
    TASK_CHECK(res.observations.size() == 3);
    // no contract configured: nothing is proven
    TASK_CHECK(!res.observations[0].impossibleZero);
    // call through a function pointer: binding unknown, nothing is proven
    TASK_CHECK(!res.observations[1].impossibleZero);
    // sanity: the native pointer condition still proves non-null
    TASK_CHECK(res.observations[2].impossibleZero);
    // a contract on a non-pointer argument is ignored, nothing breaks
    TASK_CHECK(res.errorDiagnostics == 0);
    return 0;
}

// ------------------------------------------------------------- invalidation

int case_invalidation_rebind()
{
    AnalysisResult res;
    TASK_CHECK(analyse(std::string(PRELUDE) +
                       "void g(const int* p) { if (ready(p)) { observe(p); } }\n"
                       "void f(const int* p, const int* q) { if (ready(p)) { p = q; observe(p); } }",
                       res));
    TASK_CHECK(res.observations.size() == 2);
    // control: the guard proves non-null in this file
    TASK_CHECK(res.observations[0].impossibleZero);
    // rebinding the pointer withdraws the old proof
    TASK_CHECK(!res.observations[1].impossibleZero);
    TASK_CHECK(res.errorDiagnostics == 0);
    return 0;
}

int case_invalidation_mutable_ref()
{
    AnalysisResult res;
    TASK_CHECK(analyse(std::string(PRELUDE) +
                       "void mutate(const int*&);\n"
                       "void g(const int* p) { if (ready(p)) { observe(p); } }\n"
                       "void f(const int* p) { if (ready(p)) { mutate(p); observe(p); } }",
                       res));
    TASK_CHECK(res.observations.size() == 2);
    // control: the guard proves non-null in this file
    TASK_CHECK(res.observations[0].impossibleZero);
    // handing the pointer to an unknown function through a mutable reference
    // withdraws the old proof
    TASK_CHECK(!res.observations[1].impossibleZero);
    TASK_CHECK(res.errorDiagnostics == 0);
    return 0;
}

int case_invalidation_recheck()
{
    AnalysisResult res;
    TASK_CHECK(analyse(std::string(PRELUDE) +
                       "void f(const int* p, const int* q) { if (ready(p)) { p = q; } if (ready(p)) { observe(p); } }",
                       res));
    TASK_CHECK(res.observations.size() == 1);
    // checking again after the rebind establishes a new proof
    TASK_CHECK(res.observations[0].impossibleZero);
    TASK_CHECK(res.errorDiagnostics == 0);
    return 0;
}

int case_invalidation_scope()
{
    AnalysisResult res;
    TASK_CHECK(analyse(std::string(PRELUDE) +
                       "void f(const int* p) { if (ready(p)) { observe(p); } }\n"
                       "void g(const int* p) { observe(p); }",
                       res));
    TASK_CHECK(res.observations.size() == 2);
    // same name, different scope: the fact must not leak between variables
    TASK_CHECK(res.observations[0].impossibleZero);
    TASK_CHECK(!res.observations[1].impossibleZero);
    TASK_CHECK(!res.observations[1].knownZero);
    TASK_CHECK(res.errorDiagnostics == 0);
    return 0;
}

} // namespace

const struct task_case task_cases[] = {
    {"contracts", "load_valid", case_contracts_load_valid},
    {"contracts", "reject_invalid", case_contracts_reject_invalid},
    {"contracts", "query_relation", case_contracts_query_relation},
    {"branches", "direct_if", case_branches_direct_if},
    {"branches", "condition_source", case_branches_condition_source},
    {"branches", "negated_early_return", case_branches_negated_early_return},
    {"branches", "unknown_side", case_branches_unknown_side},
    {"branches", "false_result", case_branches_false_result},
    {"branches", "short_circuit", case_branches_short_circuit},
    {"branches", "no_contract", case_branches_no_contract},
    {"invalidation", "rebind", case_invalidation_rebind},
    {"invalidation", "mutable_ref", case_invalidation_mutable_ref},
    {"invalidation", "recheck", case_invalidation_recheck},
    {"invalidation", "scope", case_invalidation_scope},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
