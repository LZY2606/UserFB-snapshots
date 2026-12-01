//=============================================================================
//
// HLSLComponentSlice.cpp
//
// Output-component slicing for parsed HLSL trees.
//
// The slicer works on the typed AST (never on source text filtering):
//
//   1. A demand-driven backward liveness analysis runs per function/context
//      (entry return mask + per-output-argument masks). Component masks are
//      tracked through constructors, swizzles, broadcasts and component-wise
//      arithmetic; loop back edges are solved to a fixed point so loop
//      carried values, break/continue and early returns are handled.
//   2. Every distinct demand context of a helper gets its own specialized
//      version; call requirements are passed back to the caller through the
//      bound function and the out/inout argument masks.
//   3. An independent HLSLTree is built (fresh allocator/string pool) from
//      the surviving statements with dead return components zeroed. The
//      source tree is only read.
//   4. The existing HLSLGenerator (legacy) and GLSLGenerator
//      (fragment / Version_140) produce the returned strings.
//
// Only C++17 standard library plus the existing parser/generator sources.
//
//=============================================================================

#include "HLSLComponentSlice.h"

#include "GLSLGenerator.h"
#include "HLSLGenerator.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace M4
{

namespace slice_impl
{

// ---------------------------------------------------------------------------
// Component masks and type helpers
// ---------------------------------------------------------------------------

static int TypeWidth(HLSLBaseType t)
{
    switch (t)
    {
    case HLSLBaseType_Float:
    case HLSLBaseType_Half:
    case HLSLBaseType_Bool:
    case HLSLBaseType_Int:
    case HLSLBaseType_Uint:
        return 1;
    case HLSLBaseType_Float2:
    case HLSLBaseType_Half2:
    case HLSLBaseType_Bool2:
    case HLSLBaseType_Int2:
    case HLSLBaseType_Uint2:
        return 2;
    case HLSLBaseType_Float3:
    case HLSLBaseType_Half3:
    case HLSLBaseType_Bool3:
    case HLSLBaseType_Int3:
    case HLSLBaseType_Uint3:
        return 3;
    case HLSLBaseType_Float4:
    case HLSLBaseType_Half4:
    case HLSLBaseType_Bool4:
    case HLSLBaseType_Int4:
    case HLSLBaseType_Uint4:
        return 4;
    case HLSLBaseType_Void:
    case HLSLBaseType_Unknown:
    default:
        return 0;
    }
}

static unsigned FullMask(int width)
{
    if (width <= 0) return 0;
    if (width >= 4) return 15u;
    return (1u << width) - 1u;
}

// Extra demand bit (outside the xyzw component mask) meaning "this variable's
// declaration/storage must exist" even when every value component it provides
// is overwritten by a kept write or passed as an out argument.
static const unsigned kStorageRequired = 0x10u;

static HLSLBaseType ScalarBaseOf(HLSLBaseType t)
{
    switch (t)
    {
    case HLSLBaseType_Float2: case HLSLBaseType_Float3: case HLSLBaseType_Float4:
        return HLSLBaseType_Float;
    case HLSLBaseType_Half2: case HLSLBaseType_Half3: case HLSLBaseType_Half4:
        return HLSLBaseType_Half;
    case HLSLBaseType_Bool2: case HLSLBaseType_Bool3: case HLSLBaseType_Bool4:
        return HLSLBaseType_Bool;
    case HLSLBaseType_Int2: case HLSLBaseType_Int3: case HLSLBaseType_Int4:
        return HLSLBaseType_Int;
    case HLSLBaseType_Uint2: case HLSLBaseType_Uint3: case HLSLBaseType_Uint4:
        return HLSLBaseType_Uint;
    default:
        return t;
    }
}

// Types the slice engine can analyse and rewrite. Anything reachable outside
// this set is reported with its location instead of being silently dropped.
static bool IsSupportedType(const HLSLType& type, std::string& reason)
{
    if (type.array)
    {
        reason = "arrays are not supported by the output slice";
        return false;
    }
    switch (type.baseType)
    {
    case HLSLBaseType_Float:
    case HLSLBaseType_Float2:
    case HLSLBaseType_Float3:
    case HLSLBaseType_Float4:
    case HLSLBaseType_Half:
    case HLSLBaseType_Half2:
    case HLSLBaseType_Half3:
    case HLSLBaseType_Half4:
    case HLSLBaseType_Bool:
    case HLSLBaseType_Int:
        return true;
    case HLSLBaseType_Void:
        return true; // only legal as a helper return type
    default:
        reason = std::string("unsupported type '") +
                 (type.typeName ? type.typeName : "<builtin>") + "'";
        return false;
    }
}

// Parses an xyzw/rgba swizzle into result-position -> source-component maps.
// A swizzle on a scalar object reads the scalar for every position.
static bool ParseSwizzle(const char* field, int objectWidth, std::vector<int>& map)
{
    map.clear();
    if (!field || !*field) return false;
    for (const char* p = field; *p; ++p)
    {
        int c = -1;
        switch (*p)
        {
        case 'x': case 'r': c = 0; break;
        case 'y': case 'g': c = 1; break;
        case 'z': case 'b': c = 2; break;
        case 'w': case 'a': c = 3; break;
        default: return false;
        }
        if (objectWidth <= 1)
            map.push_back(0);
        else
        {
            if (c >= objectWidth) return false;
            map.push_back(c);
        }
    }
    return map.size() >= 1 && map.size() <= 4;
}

// Component layout of a vector constructor: for every output component the
// argument index and the component inside that argument.
struct CtorLayout
{
    std::vector<HLSLExpression*> args;
    std::vector<int>             argOf;   // -1 when unmapped
    std::vector<int>             compOf;
};

static CtorLayout BuildCtorLayout(const HLSLConstructorExpression* c)
{
    CtorLayout layout;
    int targetWidth = TypeWidth(c->type.baseType);
    for (HLSLExpression* a = c->argument; a != NULL; a = a->nextExpression)
        layout.args.push_back(a);

    layout.argOf.assign(targetWidth, -1);
    layout.compOf.assign(targetWidth, -1);

    // Single scalar argument broadcasts to every component.
    if (layout.args.size() == 1 && targetWidth > 1 &&
        TypeWidth(layout.args[0]->expressionType.baseType) == 1)
    {
        for (int k = 0; k < targetWidth; ++k)
        {
            layout.argOf[k] = 0;
            layout.compOf[k] = 0;
        }
        return layout;
    }

    int pos = 0;
    for (size_t i = 0; i < layout.args.size(); ++i)
    {
        int w = TypeWidth(layout.args[i]->expressionType.baseType);
        if (w <= 0) w = 1;
        for (int k = 0; k < w && pos < targetWidth; ++k, ++pos)
        {
            layout.argOf[pos] = (int)i;
            layout.compOf[pos] = k;
        }
    }
    return layout;
}

// Maps a demand mask on a constructor result to per-argument demand masks.
static std::vector<unsigned> CtorArgMasks(const HLSLConstructorExpression* c, unsigned mask)
{
    CtorLayout layout = BuildCtorLayout(c);
    std::vector<unsigned> masks(layout.args.size(), 0);
    int targetWidth = TypeWidth(c->type.baseType);
    for (int comp = 0; comp < targetWidth; ++comp)
    {
        if (!(mask & (1u << comp))) continue;
        int ai = layout.argOf[comp];
        int ci = layout.compOf[comp];
        if (ai >= 0 && ci >= 0)
            masks[ai] |= (1u << ci);
    }
    return masks;
}

// Maps a demand mask on a swizzle result to a mask on the swizzled object.
static unsigned SwizzleObjectMask(const char* field, int objectWidth, unsigned resultMask)
{
    std::vector<int> map;
    if (!ParseSwizzle(field, objectWidth, map)) return 0;
    unsigned objectMask = 0;
    for (size_t k = 0; k < map.size(); ++k)
    {
        if (resultMask & (1u << k))
            objectMask |= (1u << map[k]);
    }
    return objectMask;
}

// ---------------------------------------------------------------------------
// Binding identity and backward demand sets
// ---------------------------------------------------------------------------

struct VarId
{
    int         kind;   // 0 = HLSLDeclaration* (local or global), 1 = HLSLArgument*
    const void* ptr;

    bool operator<(const VarId& other) const
    {
        if (kind != other.kind) return kind < other.kind;
        return ptr < other.ptr;
    }
    bool operator==(const VarId& other) const
    {
        return kind == other.kind && ptr == other.ptr;
    }
};

struct Binding
{
    VarId       id;
    HLSLType    type;
    bool        isGlobal;
};

struct Scope
{
    Scope* parent;
    std::map<std::string, Binding> names;

    explicit Scope(Scope* parentScope = NULL) : parent(parentScope) {}

    const Binding* Find(const char* name) const
    {
        if (name == NULL) return NULL;
        for (const Scope* s = this; s != NULL; s = s->parent)
        {
            std::map<std::string, Binding>::const_iterator it = s->names.find(name);
            if (it != s->names.end()) return &it->second;
        }
        return NULL;
    }

    void Add(const char* name, const Binding& binding)
    {
        if (name != NULL) names[name] = binding;
    }
};

typedef std::map<VarId, unsigned> DemandSet;

static unsigned DemandGet(const DemandSet& d, const VarId& v)
{
    DemandSet::const_iterator it = d.find(v);
    return it == d.end() ? 0u : it->second;
}

static void DemandAdd(DemandSet& d, const VarId& v, unsigned mask)
{
    if (mask) d[v] |= (mask & 15u);
}

static void DemandMerge(DemandSet& dst, const DemandSet& src)
{
    for (DemandSet::const_iterator it = src.begin(); it != src.end(); ++it)
        dst[it->first] |= it->second;
}

// ---------------------------------------------------------------------------
// Function demand contexts and analysis plans
// ---------------------------------------------------------------------------

struct CallKey
{
    const HLSLFunction*    def;       // resolved definition node
    unsigned               retMask;  // demanded return components (0 for void/effect-only)
    std::vector<unsigned>   outMask;  // per argument index, for out/inout params

    bool operator<(const CallKey& other) const
    {
        if (def != other.def) return def < other.def;
        if (retMask != other.retMask) return retMask < other.retMask;
        return outMask < other.outMask;
    }
};

struct Plan
{
    CallKey                                key;
    std::map<const HLSLStatement*, bool>   keep;       // source statement -> emitted
    std::map<const HLSLDeclaration*, unsigned> declMask;
    std::map<const HLSLExpression*, unsigned> stmtMask;
    std::map<const HLSLFunctionCall*, CallKey> calls;  // call site -> context key
    std::vector<unsigned>                  paramRead;  // per argument: incoming components read
    bool                                   effectful;
    Plan() : effectful(false) {}
};

struct Version
{
    CallKey                        key;
    Plan*                          plan;
    HLSLFunction*                  outFunc;
    bool                           isEntry;
    std::set<const HLSLStatement*> emitted;
    std::vector<HLSLDeclaration*>  pendingTemps; // generated temps for masked returns

    Version() : plan(NULL), outFunc(NULL), isEntry(false) {}
};

struct SliceEngine;

// ---------------------------------------------------------------------------
// Analysis
// ---------------------------------------------------------------------------

struct Analyzer
{
    SliceEngine& eng;
    Plan&        plan;

    Analyzer(SliceEngine& e, Plan& p) : eng(e), plan(p) {}

    bool Run(const HLSLFunction* def);

    // Expression demand walk. mask is the demanded component mask of e's value.
    // All sub-expressions are traversed even when mask is 0 so that side
    // effects and call contexts are still discovered.
    bool WalkExpr(HLSLExpression* e, unsigned mask, Scope& sc, DemandSet& reads,
                  const DemandSet* outDemand);

    bool WalkChain(HLSLStatement* first, const DemandSet& dOut, Scope& sc,
                   DemandSet& dIn, bool& anyKept);

    bool WalkStatement(HLSLStatement* s, const DemandSet& dOut, Scope& sc,
                      DemandSet& dIn, bool& kept);

    bool WalkDeclChain(HLSLDeclaration* first, const DemandSet& dOut, Scope& sc,
                       DemandSet& dIn);

    bool WalkIf(HLSLIfStatement* ifs, const DemandSet& dOut, Scope& sc,
                DemandSet& dIn, bool& kept);

    bool WalkFor(HLSLForStatement* forS, const DemandSet& dOut, Scope& sc,
                 DemandSet& dIn, bool& kept);

    bool TransferWrite(HLSLExpression* writeExpr, const DemandSet& dOut, Scope& sc,
                       DemandSet& dIn, bool& kept);

    const Plan* RecordCall(HLSLFunctionCall* call, unsigned retMask,
                           const DemandSet* outDemand, Scope& sc);

    bool ExprHasEffect(const HLSLExpression* e);
};

// ---------------------------------------------------------------------------
// Engine: owns the independent output tree and all analysis/build state
// ---------------------------------------------------------------------------

struct SliceEngine
{
    HLSLTree*              source;
    std::string            error;
    int                    errorLine;
    std::string            errorFile;

    M4::Allocator          outAllocator;
    HLSLTree               outTree;
    const char*            fileName;

    Scope                  globalScope;
    std::set<const HLSLDeclaration*> globalsUsed;
    std::set<const HLSLFunction*>    userDefs;

    std::vector<std::unique_ptr<Plan>>   planStore;
    std::map<CallKey, Plan*>             plans;

    std::vector<std::unique_ptr<Version>> versionStore;
    std::map<CallKey, Version*>           versions;
    std::vector<Version*>                 buildOrder;

    std::vector<const HLSLFunction*>     activeStack;
    unsigned                              nameSerial;
    unsigned                              tempSerial;

    explicit SliceEngine(HLSLTree* src)
        : source(src), outTree(&outAllocator), fileName(NULL), nameSerial(0), tempSerial(0)
    {
        fileName = outTree.AddString("slice.hlsl");
        BuildSourceIndex();
        BuildGlobalScope();
    }

    void SetError(const std::string& reason, const HLSLNode* node)
    {
        error = reason;
        errorLine = node ? node->line : 0;
        errorFile = (node && node->fileName) ? node->fileName : "";
    }

    std::string FormatError() const
    {
        std::ostringstream os;
        if (!errorFile.empty()) os << errorFile << ":";
        if (errorLine > 0) os << errorLine << ": ";
        os << error;
        return os.str();
    }

    bool Fail(const std::string& reason, const HLSLNode* node)
    {
        SetError(reason, node);
        return false;
    }

    void BuildSourceIndex()
    {
        HLSLRoot* root = source->GetRoot();
        for (HLSLStatement* s = root->statement; s != NULL; s = s->nextStatement)
        {
            if (s->nodeType == HLSLNodeType_Function)
            {
                HLSLFunction* f = static_cast<HLSLFunction*>(s);
                // Definition nodes have no forward pointer. Forward-declaration
                // nodes point at their definition through ->forward (and may
                // have an empty body themselves). Empty-body definitions
                // (e.g. "void sink(float x) {}") still count as user helpers.
                if (f->forward == NULL)
                    userDefs.insert(f);
            }
        }
    }

    void BuildGlobalScope()
    {
        HLSLRoot* root = source->GetRoot();
        for (HLSLStatement* s = root->statement; s != NULL; s = s->nextStatement)
        {
            if (s->nodeType == HLSLNodeType_Declaration)
            {
                HLSLDeclaration* d = static_cast<HLSLDeclaration*>(s);
                Binding b;
                b.id.kind = 0;
                b.id.ptr = d;
                b.type = d->type;
                b.isGlobal = true;
                globalScope.Add(d->name, b);
            }
        }
    }

    const HLSLFunction* ResolveDef(const HLSLFunction* f) const
    {
        if (f != NULL && f->forward != NULL && f->forward->statement != NULL)
            return f->forward;
        return f;
    }

    bool IsUserDef(const HLSLFunction* def) const
    {
        return def != NULL && userDefs.find(def) != userDefs.end();
    }

    Plan* GetPlan(const CallKey& key, const HLSLFunctionCall* site)
    {
        std::map<CallKey, Plan*>::iterator it = plans.find(key);
        if (it != plans.end()) return it->second;

        for (size_t i = 0; i < activeStack.size(); ++i)
        {
            if (activeStack[i] == key.def)
            {
                std::string name = key.def->name ? key.def->name : "<unknown>";
                return FailReturn("recursive helper call to '" + name +
                                  "' is not supported", site ? static_cast<const HLSLNode*>(site)
                                                            : static_cast<const HLSLNode*>(key.def));
            }
        }

        std::unique_ptr<Plan> owned(new Plan());
        Plan* p = owned.get();
        p->key = key;
        p->paramRead.assign(key.def->numArguments, 0);
        planStore.push_back(std::move(owned));
        plans[key] = p;

        activeStack.push_back(key.def);
        Analyzer analyzer(*this, *p);
        bool ok = analyzer.Run(key.def);
        activeStack.pop_back();

        if (!ok) return NULL;
        return p;
    }

    Plan* FailReturn(const std::string& reason, const HLSLNode* node)
    {
        Fail(reason, node);
        return NULL;
    }

    Version* BuildVersion(const CallKey& key, Plan* plan, bool isEntry, const std::string& entryName);

    // Effect scan used by the builder's dead-slot / dead-argument decisions.
    bool ExprTreeHasEffect(const HLSLExpression* e, Plan& p)
    {
        Analyzer analyzer(*this, p);
        return analyzer.ExprHasEffect(e);
    }

    void FinalizeRootChain();
    size_t CountRemovedStatements() const;
};

// ---------------------------------------------------------------------------
// Small expression / statement helpers shared by analysis and build
// ---------------------------------------------------------------------------

static void CollectChainDecls(HLSLStatement* first, Scope& sc)
{
    for (HLSLStatement* s = first; s != NULL; s = s->nextStatement)
    {
        if (s->nodeType == HLSLNodeType_Declaration)
        {
            for (HLSLDeclaration* d = static_cast<HLSLDeclaration*>(s); d != NULL;
                 d = d->nextDeclaration)
            {
                Binding b;
                b.id.kind = 0;
                b.id.ptr = d;
                b.type = d->type;
                b.isGlobal = false;
                sc.Add(d->name, b);
            }
        }
        else if (s->nodeType == HLSLNodeType_ForStatement)
        {
            HLSLForStatement* f = static_cast<HLSLForStatement*>(s);
            for (HLSLDeclaration* d = f->initialization; d != NULL; d = d->nextDeclaration)
            {
                Binding b;
                b.id.kind = 0;
                b.id.ptr = d;
                b.type = d->type;
                b.isGlobal = false;
                sc.Add(d->name, b);
            }
        }
    }
}

// Resolves the lvalue place of an assignment-like expression.
struct WritePlace
{
    VarId        base;          // binding of the base variable
    HLSLType     baseType;
    bool         isGlobal;
    bool         isSwizzle;
    std::vector<int> swizMap;   // callee/write position -> base component
    unsigned     writtenCallMask; // mask over base components actually written
    bool         valid;
};

static WritePlace ResolveWritePlace(SliceEngine& eng, HLSLExpression* target, Scope& sc)
{
    WritePlace place;
    place.valid = false;
    place.writtenCallMask = 0;

    HLSLExpression* baseExpr = target;
    std::vector<int> map;
    bool swizzle = false;

    if (target->nodeType == HLSLNodeType_MemberAccess)
    {
        HLSLMemberAccess* ma = static_cast<HLSLMemberAccess*>(target);
        if (ma->swizzle && ma->object != NULL &&
            ma->object->nodeType == HLSLNodeType_IdentifierExpression)
        {
            int objW = TypeWidth(ma->object->expressionType.baseType);
            if (ParseSwizzle(ma->field, objW > 0 ? objW : 1, map))
            {
                swizzle = true;
                baseExpr = ma->object;
            }
        }
    }

    if (baseExpr->nodeType != HLSLNodeType_IdentifierExpression)
    {
        // Vector/index writes (e.g. v[0] = ...) are accepted conservatively
        // by the analysis; the exact component mapping is not required for
        // the supported material set.
        return place;
    }

    HLSLIdentifierExpression* id = static_cast<HLSLIdentifierExpression*>(baseExpr);
    const Binding* b = sc.Find(id->name);
    if (b == NULL)
    {
        eng.Fail(std::string("undeclared identifier '") + (id->name ? id->name : "?") + "'", id);
        return place;
    }

    place.base = b->id;
    place.baseType = b->type;
    place.isGlobal = b->isGlobal || id->global;
    place.isSwizzle = swizzle;
    place.swizMap = map;

    int baseW = TypeWidth(b->type.baseType);
    if (swizzle)
    {
        for (size_t k = 0; k < map.size(); ++k)
            place.writtenCallMask |= (1u << map[k]);
    }
    else
    {
        place.writtenCallMask = FullMask(baseW > 0 ? baseW : 1);
    }
    place.valid = true;
    return place;
}

// ---------------------------------------------------------------------------
// Analyzer::Run - analyse one function context
// ---------------------------------------------------------------------------

bool Analyzer::Run(const HLSLFunction* def)
{
    if (def == NULL)
        return eng.Fail("function has no definition", def);

    std::string reason;
    if (def->returnType.baseType != HLSLBaseType_Void &&
        !IsSupportedType(def->returnType, reason))
        return eng.Fail("unsupported function return type: " + reason, def);

    if (plan.key.retMask != 0 && def->returnType.baseType != HLSLBaseType_Void)
    {
        int w = TypeWidth(def->returnType.baseType);
        if (plan.key.retMask & ~FullMask(w))
            return eng.Fail("internal return mask out of range", def);
    }

    for (HLSLArgument* a = def->argument; a != NULL; a = a->nextArgument)
    {
        if (!IsSupportedType(a->type, reason))
            return eng.Fail("unsupported parameter type: " + reason, a);
    }

    Scope argScope(&eng.globalScope);
    int argIndex = 0;
    for (HLSLArgument* a = def->argument; a != NULL; a = a->nextArgument, ++argIndex)
    {
        Binding b;
        b.id.kind = 1;
        b.id.ptr = a;
        b.type = a->type;
        b.isGlobal = false;
        argScope.Add(a->name, b);
    }

    Scope bodyScope(&argScope);
    CollectChainDecls(def->statement, bodyScope);

    DemandSet seed;
    for (int i = 0; i < def->numArguments; ++i)
    {
        if (i < (int)plan.key.outMask.size() && plan.key.outMask[i] != 0)
        {
            HLSLArgument* a = def->argument;
            for (int k = 0; k < i && a != NULL; ++k) a = a->nextArgument;
            if (a != NULL && (a->modifier == HLSLArgumentModifier_Out ||
                              a->modifier == HLSLArgumentModifier_Inout))
            {
                VarId v;
                v.kind = 1;
                v.ptr = a;
                DemandAdd(seed, v, plan.key.outMask[i]);
            }
        }
    }

    DemandSet dIn;
    bool anyKept = false;
    if (!WalkChain(def->statement, seed, bodyScope, dIn, anyKept))
        return false;

    argIndex = 0;
    for (HLSLArgument* a = def->argument; a != NULL; a = a->nextArgument, ++argIndex)
    {
        VarId v;
        v.kind = 1;
        v.ptr = a;
        plan.paramRead[argIndex] = DemandGet(dIn, v);
    }

    return true;
}

// ---------------------------------------------------------------------------
// Call context recording
// ---------------------------------------------------------------------------

static void CollectExpressions(HLSLExpression* first, std::vector<HLSLExpression*>& out)
{
    for (HLSLExpression* e = first; e != NULL; e = e->nextExpression)
        out.push_back(e);
}

static void CollectArguments(const HLSLFunction* f, std::vector<HLSLArgument*>& out)
{
    for (HLSLArgument* a = f->argument; a != NULL; a = a->nextArgument)
        out.push_back(a);
}

const Plan* Analyzer::RecordCall(HLSLFunctionCall* call, unsigned retMask,
                                 const DemandSet* outDemand, Scope& sc)
{
    const HLSLFunction* bound = call->function;
    const HLSLFunction* def = eng.ResolveDef(bound);

    if (!eng.IsUserDef(def))
    {
        std::string name = bound && bound->name ? bound->name : "?";
        eng.Fail("reachable built-in/intrinsic call '" + name +
                 "' is outside the supported slice subset", call);
        return NULL;
    }

    std::vector<HLSLExpression*> callArgs;
    CollectExpressions(call->argument, callArgs);
    std::vector<HLSLArgument*> params;
    CollectArguments(def, params);

    CallKey key;
    key.def = def;
    int retW = TypeWidth(call->expressionType.baseType);
    if (retW == 0) retW = TypeWidth(def->returnType.baseType);
    key.retMask = retMask & FullMask(retW);
    key.outMask.assign(def->numArguments, 0);

    for (size_t i = 0; i < params.size() && i < callArgs.size(); ++i)
    {
        HLSLArgument* par = params[i];
        if (par->modifier != HLSLArgumentModifier_Out &&
            par->modifier != HLSLArgumentModifier_Inout)
            continue;

        HLSLExpression* arg = callArgs[i];
        unsigned om = 0;

        if (arg->nodeType == HLSLNodeType_IdentifierExpression)
        {
            HLSLIdentifierExpression* id = static_cast<HLSLIdentifierExpression*>(arg);
            const Binding* b = sc.Find(id->name);
            if (b == NULL)
            {
                eng.Fail(std::string("undeclared output argument '") +
                         (id->name ? id->name : "?") + "'", arg);
                return NULL;
            }
            unsigned demand = outDemand ? DemandGet(*outDemand, b->id) : 0;
            int pw = TypeWidth(par->type.baseType);
            om = demand & FullMask(pw > 0 ? pw : 1);
        }
        else if (arg->nodeType == HLSLNodeType_MemberAccess)
        {
            HLSLMemberAccess* ma = static_cast<HLSLMemberAccess*>(arg);
            HLSLExpression* obj = ma->object;
            if (ma->swizzle && obj && obj->nodeType == HLSLNodeType_IdentifierExpression)
            {
                HLSLIdentifierExpression* id = static_cast<HLSLIdentifierExpression*>(obj);
                const Binding* b = sc.Find(id->name);
                if (b == NULL)
                {
                    eng.Fail(std::string("undeclared output base '") +
                             (id->name ? id->name : "?") + "'", arg);
                    return NULL;
                }
                int objW = TypeWidth(b->type.baseType);
                std::vector<int> map;
                if (!ParseSwizzle(ma->field, objW > 0 ? objW : 1, map))
                {
                    eng.Fail("invalid output swizzle", arg);
                    return NULL;
                }
                unsigned demand = outDemand ? DemandGet(*outDemand, b->id) : 0;
                for (size_t k = 0; k < map.size(); ++k)
                {
                    if (demand & (1u << map[k]))
                        om |= (1u << k);
                }
            }
            else
            {
                eng.Fail("out/inout call argument must be a local variable or a "
                         "side-effect-free swizzle of one", arg);
                return NULL;
            }
        }
        else
        {
            eng.Fail("out/inout call argument must be a local variable or a "
                     "side-effect-free swizzle of one", arg);
            return NULL;
        }

        key.outMask[i] = om;
    }

    plan.calls[call] = key;

    Plan* callee = eng.GetPlan(key, call);
    if (callee == NULL) return NULL;
    if (callee->effectful) plan.effectful = true;
    return callee;
}

// ---------------------------------------------------------------------------
// Expression effect scan (uses plans already recorded for this context)
// ---------------------------------------------------------------------------

bool Analyzer::ExprHasEffect(const HLSLExpression* e)
{
    if (e == NULL) return false;

    switch (e->nodeType)
    {
    case HLSLNodeType_FunctionCall:
    {
        const HLSLFunctionCall* call = static_cast<const HLSLFunctionCall*>(e);
        std::map<const HLSLFunctionCall*, CallKey>::const_iterator it = plan.calls.find(call);
        if (it == plan.calls.end()) return true; // conservative
        std::map<CallKey, Plan*>::const_iterator pit = eng.plans.find(it->second);
        if (pit == eng.plans.end()) return true;
        if (pit->second->effectful) return true;
        // Arguments may themselves carry effects.
        for (HLSLExpression* a = call->argument; a != NULL; a = a->nextExpression)
            if (ExprHasEffect(a)) return true;
        return false;
    }
    case HLSLNodeType_BinaryExpression:
    {
        const HLSLBinaryExpression* b = static_cast<const HLSLBinaryExpression*>(e);
        if (IsAssignOp(b->binaryOp))
        {
            HLSLExpression* t = b->expression1;
            HLSLIdentifierExpression* id = NULL;
            if (t->nodeType == HLSLNodeType_IdentifierExpression)
                id = static_cast<HLSLIdentifierExpression*>(t);
            else if (t->nodeType == HLSLNodeType_MemberAccess)
            {
                HLSLMemberAccess* ma = static_cast<HLSLMemberAccess*>(t);
                if (ma->object && ma->object->nodeType == HLSLNodeType_IdentifierExpression)
                    id = static_cast<HLSLIdentifierExpression*>(ma->object);
            }
            if (id && id->global) return true;
        }
        return ExprHasEffect(b->expression1) || ExprHasEffect(b->expression2);
    }
    case HLSLNodeType_UnaryExpression:
    {
        const HLSLUnaryExpression* u = static_cast<const HLSLUnaryExpression*>(e);
        if (u->unaryOp == HLSLUnaryOp_PreIncrement || u->unaryOp == HLSLUnaryOp_PreDecrement ||
            u->unaryOp == HLSLUnaryOp_PostIncrement || u->unaryOp == HLSLUnaryOp_PostDecrement)
        {
            HLSLExpression* t = u->expression;
            HLSLIdentifierExpression* id = NULL;
            if (t->nodeType == HLSLNodeType_IdentifierExpression)
                id = static_cast<HLSLIdentifierExpression*>(t);
            else if (t->nodeType == HLSLNodeType_MemberAccess)
            {
                HLSLMemberAccess* ma = static_cast<HLSLMemberAccess*>(t);
                if (ma->object && ma->object->nodeType == HLSLNodeType_IdentifierExpression)
                    id = static_cast<HLSLIdentifierExpression*>(ma->object);
            }
            if (id && id->global) return true;
        }
        return ExprHasEffect(u->expression);
    }
    case HLSLNodeType_ConditionalExpression:
    {
        const HLSLConditionalExpression* c = static_cast<const HLSLConditionalExpression*>(e);
        return ExprHasEffect(c->condition) || ExprHasEffect(c->trueExpression) ||
               ExprHasEffect(c->falseExpression);
    }
    case HLSLNodeType_CastingExpression:
        return ExprHasEffect(static_cast<const HLSLCastingExpression*>(e)->expression);
    case HLSLNodeType_ConstructorExpression:
    {
        const HLSLConstructorExpression* c = static_cast<const HLSLConstructorExpression*>(e);
        for (HLSLExpression* a = c->argument; a != NULL; a = a->nextExpression)
            if (ExprHasEffect(a)) return true;
        return false;
    }
    case HLSLNodeType_MemberAccess:
        return ExprHasEffect(static_cast<const HLSLMemberAccess*>(e)->object);
    case HLSLNodeType_ArrayAccess:
    {
        const HLSLArrayAccess* a = static_cast<const HLSLArrayAccess*>(e);
        return ExprHasEffect(a->array) || ExprHasEffect(a->index);
    }
    case HLSLNodeType_LiteralExpression:
    case HLSLNodeType_IdentifierExpression:
        return false;
    default:
        return false;
    }
}

// ---------------------------------------------------------------------------
// Expression demand walk
// ---------------------------------------------------------------------------

bool Analyzer::WalkExpr(HLSLExpression* e, unsigned mask, Scope& sc, DemandSet& reads,
                       const DemandSet* outDemand)
{
    if (e == NULL) return true;

    switch (e->nodeType)
    {
    case HLSLNodeType_LiteralExpression:
        return true;

    case HLSLNodeType_IdentifierExpression:
    {
        HLSLIdentifierExpression* id = static_cast<HLSLIdentifierExpression*>(e);
        const Binding* b = sc.Find(id->name);
        if (b == NULL)
            return eng.Fail(std::string("undeclared identifier '") +
                             (id->name ? id->name : "?") + "'", id);
        int w = TypeWidth(b->type.baseType);
        unsigned m = mask & FullMask(w > 0 ? w : 1);
        DemandAdd(reads, b->id, m);
        if (b->isGlobal) eng.globalsUsed.insert(static_cast<const HLSLDeclaration*>(b->id.ptr));
        return true;
    }

    case HLSLNodeType_CastingExpression:
    {
        HLSLCastingExpression* c = static_cast<HLSLCastingExpression*>(e);
        std::string reason;
        if (!IsSupportedType(c->type, reason))
            return eng.Fail("unsupported cast type: " + reason, c);
        return WalkExpr(c->expression, mask, sc, reads, outDemand);
    }

    case HLSLNodeType_ConstructorExpression:
    {
        HLSLConstructorExpression* c = static_cast<HLSLConstructorExpression*>(e);
        std::string reason;
        if (!IsSupportedType(c->type, reason))
            return eng.Fail("unsupported constructor type: " + reason, c);
        std::vector<unsigned> argMasks = CtorArgMasks(c, mask);
        std::vector<HLSLExpression*> args;
        CollectExpressions(c->argument, args);
        for (size_t i = 0; i < args.size(); ++i)
        {
            unsigned am = i < argMasks.size() ? argMasks[i] : 0;
            if (!WalkExpr(args[i], am, sc, reads, outDemand)) return false;
        }
        return true;
    }

    case HLSLNodeType_UnaryExpression:
    {
        HLSLUnaryExpression* u = static_cast<HLSLUnaryExpression*>(e);
        return WalkExpr(u->expression, mask, sc, reads, outDemand);
    }

    case HLSLNodeType_BinaryExpression:
    {
        HLSLBinaryExpression* b = static_cast<HLSLBinaryExpression*>(e);

        if (IsAssignOp(b->binaryOp))
        {
            // Assignment inside an expression (rare in the supported subset).
            // Treat the target as a read for demand purposes and walk the RHS
            // with the incoming mask.
            if (!WalkExpr(b->expression1, FullMask(TypeWidth(b->expression1->expressionType.baseType) > 0
                                                      ? TypeWidth(b->expression1->expressionType.baseType)
                                                      : 1),
                          sc, reads, outDemand))
                return false;
            if (!WalkExpr(b->expression2, mask, sc, reads, outDemand))
                return false;
            if (b->binaryOp != HLSLBinaryOp_Assign)
            {
                // Compound assignment reads the old target value.
            }
            return true;
        }

        if (IsCompareOp(b->binaryOp) || IsLogicOp(b->binaryOp))
        {
            // Control values are scalar; be conservative about vector compares.
            if (!WalkExpr(b->expression1, FullMask(TypeWidth(b->expression1->expressionType.baseType) > 0
                                                      ? TypeWidth(b->expression1->expressionType.baseType)
                                                      : 1),
                          sc, reads, outDemand))
                return false;
            return WalkExpr(b->expression2, FullMask(TypeWidth(b->expression2->expressionType.baseType) > 0
                                                        ? TypeWidth(b->expression2->expressionType.baseType)
                                                        : 1),
                            sc, reads, outDemand);
        }

        unsigned lm = 0, rm = 0;
        int resW = TypeWidth(b->expressionType.baseType);
        int w1 = TypeWidth(b->expression1->expressionType.baseType);
        int w2 = TypeWidth(b->expression2->expressionType.baseType);
        if (w1 <= 1) lm = mask ? 1u : 0u;
        else lm = mask & FullMask(w1);
        if (w2 <= 1) rm = mask ? 1u : 0u;
        else rm = mask & FullMask(w2);
        (void)resW;
        if (!WalkExpr(b->expression1, lm, sc, reads, outDemand)) return false;
        return WalkExpr(b->expression2, rm, sc, reads, outDemand);
    }

    case HLSLNodeType_ConditionalExpression:
    {
        HLSLConditionalExpression* c = static_cast<HLSLConditionalExpression*>(e);
        if (!WalkExpr(c->condition, 1, sc, reads, outDemand)) return false;
        if (!WalkExpr(c->trueExpression, mask, sc, reads, outDemand)) return false;
        return WalkExpr(c->falseExpression, mask, sc, reads, outDemand);
    }

    case HLSLNodeType_MemberAccess:
    {
        HLSLMemberAccess* ma = static_cast<HLSLMemberAccess*>(e);
        if (!ma->swizzle)
            return eng.Fail("struct/object member access is outside the supported "
                            "slice subset", ma);
        int objW = TypeWidth(ma->object->expressionType.baseType);
        unsigned objMask = SwizzleObjectMask(ma->field, objW > 0 ? objW : 1, mask);
        return WalkExpr(ma->object, objMask, sc, reads, outDemand);
    }

    case HLSLNodeType_ArrayAccess:
    {
        HLSLArrayAccess* a = static_cast<HLSLArrayAccess*>(e);
        if (!WalkExpr(a->array, FullMask(TypeWidth(a->array->expressionType.baseType) > 0
                                             ? TypeWidth(a->array->expressionType.baseType)
                                             : 4),
                      sc, reads, outDemand))
            return false;
        return WalkExpr(a->index, 1, sc, reads, outDemand);
    }

    case HLSLNodeType_FunctionCall:
    {
        HLSLFunctionCall* call = static_cast<HLSLFunctionCall*>(e);
        const Plan* callee = RecordCall(call, mask, outDemand, sc);
        if (callee == NULL) return false;

        std::vector<HLSLExpression*> args;
        CollectExpressions(call->argument, args);
        std::vector<HLSLArgument*> params;
        CollectArguments(eng.ResolveDef(call->function), params);
        for (size_t i = 0; i < args.size(); ++i)
        {
            bool isOut = i < params.size() &&
                         (params[i]->modifier == HLSLArgumentModifier_Out ||
                          params[i]->modifier == HLSLArgumentModifier_Inout);
            if (isOut) continue; // output lvalues are handled by the call transfer
            int w = TypeWidth(args[i]->expressionType.baseType);
            if (!WalkExpr(args[i], FullMask(w > 0 ? w : 1), sc, reads, outDemand))
                return false;
        }
        return true;
    }

    default:
        return eng.Fail("unsupported expression node in reachable code", e);
    }
}

// ---------------------------------------------------------------------------
// Write (assignment / increment) transfer
// ---------------------------------------------------------------------------

bool Analyzer::TransferWrite(HLSLExpression* writeExpr, const DemandSet& dOut, Scope& sc,
                            DemandSet& dIn, bool& kept)
{
    HLSLExpression* rhs = NULL;
    HLSLExpression* target = writeExpr;
    bool compound = false;

    if (writeExpr->nodeType == HLSLNodeType_BinaryExpression)
    {
        HLSLBinaryExpression* b = static_cast<HLSLBinaryExpression*>(writeExpr);
        if (!IsAssignOp(b->binaryOp))
            return eng.Fail("expected assignment expression", writeExpr);
        target = b->expression1;
        rhs = b->expression2;
        compound = b->binaryOp != HLSLBinaryOp_Assign;
    }
    else if (writeExpr->nodeType == HLSLNodeType_UnaryExpression)
    {
        HLSLUnaryExpression* u = static_cast<HLSLUnaryExpression*>(writeExpr);
        if (u->unaryOp != HLSLUnaryOp_PreIncrement && u->unaryOp != HLSLUnaryOp_PreDecrement &&
            u->unaryOp != HLSLUnaryOp_PostIncrement && u->unaryOp != HLSLUnaryOp_PostDecrement)
            return eng.Fail("unsupported unary expression statement", writeExpr);
        target = u->expression;
        compound = true;
    }
    else
    {
        return eng.Fail("unsupported expression statement", writeExpr);
    }

    WritePlace place = ResolveWritePlace(eng, target, sc);
    if (!place.valid)
    {
        // Unknown write target (e.g. array index): keep conservatively and
        // walk the RHS so all effects/reads are preserved.
        DemandSet reads;
        if (rhs)
        {
            int w = TypeWidth(rhs->expressionType.baseType);
            if (!WalkExpr(rhs, FullMask(w > 0 ? w : 1), sc, reads, &dOut)) return false;
        }
        if (ExprHasEffect(writeExpr)) plan.effectful = true;
        kept = true;
        dIn = dOut;
        DemandMerge(dIn, reads);
        return true;
    }

    unsigned demandOnBase = DemandGet(dOut, place.base);
    unsigned neededWrite = demandOnBase & place.writtenCallMask;

    // Walk the RHS first so call contexts/plans exist for effect detection.
    DemandSet rhsReads;
    if (rhs)
    {
        unsigned rhsMask;
        int rhsW = TypeWidth(rhs->expressionType.baseType);
        if (place.isSwizzle)
        {
            // Convert base-component demand into mask over the RHS (swizzle
            // position) components.
            rhsMask = 0;
            for (size_t k = 0; k < place.swizMap.size(); ++k)
            {
                if (neededWrite & (1u << place.swizMap[k]))
                    rhsMask |= (1u << k);
            }
            if (rhsW <= 1) rhsMask = neededWrite ? 1u : 0u;
        }
        else
        {
            rhsMask = neededWrite & FullMask(rhsW > 0 ? rhsW : 1);
        }
        if (!WalkExpr(rhs, rhsMask, sc, rhsReads, &dOut)) return false;
    }

    bool rhsEffect = rhs && ExprHasEffect(rhs);
    if (place.isGlobal)
    {
        plan.effectful = true;
        eng.globalsUsed.insert(static_cast<const HLSLDeclaration*>(place.base.ptr));
    }
    if (rhsEffect) plan.effectful = true;

    kept = (neededWrite != 0) || place.isGlobal || rhsEffect;

    dIn = dOut;
    if (kept)
    {
        // The write defines the written components: drop their outgoing
        // demand, then re-add the old-value reads for compound operations and
        // partial swizzle writes (unwritten components survive).
        if (place.isSwizzle)
        {
            unsigned survive = DemandGet(dIn, place.base) & ~place.writtenCallMask;
            dIn[place.base] = survive;
            if (compound) dIn[place.base] |= place.writtenCallMask;
        }
        else
        {
            dIn.erase(place.base);
            if (compound) DemandAdd(dIn, place.base, place.writtenCallMask);
        }
        // The target variable itself must remain declared.
        dIn[place.base] = DemandGet(dIn, place.base) | kStorageRequired;
        DemandMerge(dIn, rhsReads);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Declaration chains
// ---------------------------------------------------------------------------

bool Analyzer::WalkDeclChain(HLSLDeclaration* first, const DemandSet& dOut, Scope& sc,
                             DemandSet& dIn)
{
    std::vector<HLSLDeclaration*> decls;
    for (HLSLDeclaration* d = first; d != NULL; d = d->nextDeclaration)
        decls.push_back(d);

    DemandSet d = dOut;
    bool chainKept = false;

    for (int i = (int)decls.size() - 1; i >= 0; --i)
    {
        HLSLDeclaration* decl = decls[i];
        std::string reason;
        if (!IsSupportedType(decl->type, reason))
            return eng.Fail("unsupported local/global declaration type: " + reason, decl);

        const Binding* b = sc.Find(decl->name);
        VarId vid;
        if (b != NULL)
            vid = b->id;
        else
        {
            // Should not happen because CollectChainDecls pre-registers them.
            vid.kind = 0;
            vid.ptr = decl;
        }

        int width = TypeWidth(decl->type.baseType);
        unsigned rawDemand = DemandGet(d, vid);
        unsigned m = rawDemand & FullMask(width > 0 ? width : 1);
        bool storageRequired = (rawDemand & kStorageRequired) != 0;

        DemandSet initReads;
        if (decl->assignment != NULL)
        {
            if (!WalkExpr(decl->assignment, m, sc, initReads, &dOut)) return false;
        }
        bool initEffect = decl->assignment != NULL && ExprHasEffect(decl->assignment);
        if (initEffect) plan.effectful = true;

        bool kept = (m != 0) || storageRequired || initEffect;
        plan.keep[decl] = kept;
        plan.declMask[decl] = m;
        chainKept = chainKept || kept;

        d.erase(vid);
        if (kept)
            DemandMerge(d, initReads);
    }

    plan.keep[first] = chainKept;
    dIn = d;
    return true;
}

// ---------------------------------------------------------------------------
// If / for / statements
// ---------------------------------------------------------------------------

bool Analyzer::WalkIf(HLSLIfStatement* ifs, const DemandSet& dOut, Scope& sc,
                      DemandSet& dIn, bool& kept)
{
    DemandSet condReads;
    if (!WalkExpr(ifs->condition, 1, sc, condReads, &dOut)) return false;
    bool condEffect = ExprHasEffect(ifs->condition);
    if (condEffect) plan.effectful = true;

    Scope thenScope(&sc);
    CollectChainDecls(ifs->statement, thenScope);
    DemandSet thenIn;
    bool thenKept = false;
    if (!WalkChain(ifs->statement, dOut, thenScope, thenIn, thenKept)) return false;

    DemandSet elseIn = dOut;
    bool elseKept = false;
    if (ifs->elseStatement != NULL)
    {
        Scope elseScope(&sc);
        CollectChainDecls(ifs->elseStatement, elseScope);
        if (!WalkChain(ifs->elseStatement, dOut, elseScope, elseIn, elseKept)) return false;
    }

    kept = thenKept || elseKept || condEffect;
    plan.keep[ifs] = kept;

    dIn = condReads;
    DemandMerge(dIn, thenIn);
    DemandMerge(dIn, ifs->elseStatement ? elseIn : dOut);
    return true;
}

bool Analyzer::WalkFor(HLSLForStatement* forS, const DemandSet& dOut, Scope& sc,
                      DemandSet& dIn, bool& kept)
{
    Scope forScope(&sc);
    if (forS->initialization != NULL)
        CollectChainDecls(static_cast<HLSLStatement*>(forS->initialization), forScope);

    // Fixed point over the header demand: cond reads + exit demand merge with
    // the demand arriving from the body/inc back edge. Masks are finite, so
    // the map monotonicly grows until stable.
    DemandSet H = dOut;
    const int kMaxIterations = 64;
    for (int iter = 0; iter < kMaxIterations; ++iter)
    {
        DemandSet incIn;
        bool incKept = false;
        if (forS->increment != NULL)
        {
            if (!TransferWrite(forS->increment, H, forScope, incIn, incKept))
                return false;
        }
        else
        {
            incIn = H;
        }

        Scope bodyScope(&forScope);
        CollectChainDecls(forS->statement, bodyScope);
        DemandSet bodyIn;
        bool bodyKept = false;
        if (!WalkChain(forS->statement, incIn, bodyScope, bodyIn, bodyKept))
            return false;

        DemandSet condReads;
        if (forS->condition != NULL)
        {
            if (!WalkExpr(forS->condition, 1, forScope, condReads, &H))
                return false;
        }

        DemandSet Hnew = condReads;
        DemandMerge(Hnew, dOut);     // cond-false exit
        DemandMerge(Hnew, bodyIn);   // cond-true / body entry

        if (Hnew == H)
        {
            H = Hnew;
            break;
        }
        H = Hnew;
    }

    // Analyse the initialization declaration chain with the stable header
    // demand so the loop variable definition is kept when carried.
    DemandSet initIn;
    if (forS->initialization != NULL)
    {
        if (!WalkDeclChain(forS->initialization, H, forScope, initIn))
            return false;
    }
    else
    {
        initIn = H;
    }

    bool condEffect = forS->condition && ExprHasEffect(forS->condition);
    bool incEffect = forS->increment && ExprHasEffect(forS->increment);
    if (condEffect || incEffect) plan.effectful = true;

    // Loops are structured control flow: always retain the node once its
    // context is live. The fixed-point above decides which inner statements
    // and the init are needed.
    kept = true;
    plan.keep[forS] = true;

    dIn = initIn;
    return true;
}

bool Analyzer::WalkStatement(HLSLStatement* s, const DemandSet& dOut, Scope& sc,
                             DemandSet& dIn, bool& kept)
{
    kept = false;
    if (s == NULL) { dIn = dOut; return true; }

    switch (s->nodeType)
    {
    case HLSLNodeType_Declaration:
    {
        HLSLDeclaration* d = static_cast<HLSLDeclaration*>(s);
        // The statement chain only links the first declarator; the rest are
        // reachable through nextDeclaration.
        return WalkDeclChain(d, dOut, sc, dIn);
    }

    case HLSLNodeType_ExpressionStatement:
    {
        HLSLExpressionStatement* es = static_cast<HLSLExpressionStatement*>(s);
        HLSLExpression* e = es->expression;

        if (e && e->nodeType == HLSLNodeType_FunctionCall)
        {
            HLSLFunctionCall* call = static_cast<HLSLFunctionCall*>(e);
            const Plan* callee = RecordCall(call, 0, &dOut, sc);
            if (callee == NULL) return false;

            std::vector<HLSLExpression*> callArgs;
            CollectExpressions(call->argument, callArgs);
            std::vector<HLSLArgument*> params;
            CollectArguments(eng.ResolveDef(call->function), params);

            bool hasOut = false;
            std::map<const HLSLFunctionCall*, CallKey>::const_iterator ki = plan.calls.find(call);
            if (ki != plan.calls.end())
                for (size_t i = 0; i < ki->second.outMask.size(); ++i)
                    if (ki->second.outMask[i] != 0) hasOut = true;

            // Walk every input argument first: this records nested call
            // contexts, accumulates their reads and exposes argument side
            // effects which must keep the call alive even when its return
            // value and outputs are unused.
            DemandSet argReads;
            bool argEffect = false;
            for (size_t i = 0; i < callArgs.size(); ++i)
            {
                HLSLArgument* par = i < params.size() ? params[i] : NULL;
                bool isOut = par && (par->modifier == HLSLArgumentModifier_Out ||
                                     par->modifier == HLSLArgumentModifier_Inout);
                if (isOut) continue;
                int w = TypeWidth(callArgs[i]->expressionType.baseType);
                if (!WalkExpr(callArgs[i], FullMask(w > 0 ? w : 1), sc, argReads, &dOut))
                    return false;
                if (ExprHasEffect(callArgs[i])) argEffect = true;
            }
            if (argEffect) plan.effectful = true;

            bool callKept = callee->effectful || hasOut || argEffect;
            plan.keep[s] = callKept;
            kept = callKept;
            if (!callKept)
            {
                dIn = dOut;
                return true;
            }

            // Thread demand through the call's output arguments and merge
            // the input argument reads.
            dIn = dOut;
            DemandMerge(dIn, argReads);

            for (size_t i = 0; i < params.size() && i < callArgs.size(); ++i)
            {
                HLSLArgument* par = params[i];
                if (par->modifier != HLSLArgumentModifier_Out &&
                    par->modifier != HLSLArgumentModifier_Inout)
                    continue;

                HLSLExpression* arg = callArgs[i];
                WritePlace place = ResolveWritePlace(eng, arg, sc);
                if (!place.valid)
                {
                    // Non-resolvable output place: conservatively keep.
                    continue;
                }
                unsigned written = place.writtenCallMask;
                unsigned survive = DemandGet(dIn, place.base) & ~written;
                dIn[place.base] = survive;

                if (i < callee->paramRead.size())
                {
                    unsigned pr = callee->paramRead[i];
                    if (place.isSwizzle)
                    {
                        for (size_t k = 0; k < place.swizMap.size(); ++k)
                        {
                            if (pr & (1u << k))
                                DemandAdd(dIn, place.base, 1u << place.swizMap[k]);
                        }
                    }
                    else if (pr)
                    {
                        DemandAdd(dIn, place.base, pr & FullMask(TypeWidth(place.baseType.baseType) > 0
                                                                              ? TypeWidth(place.baseType.baseType)
                                                                              : 1));
                    }
                }
                // The caller variable passed by reference must stay declared.
                dIn[place.base] = DemandGet(dIn, place.base) | kStorageRequired;
            }
            return true;
        }

        if (e && (e->nodeType == HLSLNodeType_BinaryExpression ||
                  e->nodeType == HLSLNodeType_UnaryExpression))
        {
            HLSLBinaryExpression* b = e->nodeType == HLSLNodeType_BinaryExpression
                                          ? static_cast<HLSLBinaryExpression*>(e) : NULL;
            bool isWrite = b ? IsAssignOp(b->binaryOp)
                             : (static_cast<HLSLUnaryExpression*>(e)->unaryOp == HLSLUnaryOp_PreIncrement ||
                                static_cast<HLSLUnaryExpression*>(e)->unaryOp == HLSLUnaryOp_PreDecrement ||
                                static_cast<HLSLUnaryExpression*>(e)->unaryOp == HLSLUnaryOp_PostIncrement ||
                                static_cast<HLSLUnaryExpression*>(e)->unaryOp == HLSLUnaryOp_PostDecrement);
            if (isWrite)
            {
                bool writeKept = false;
                if (!TransferWrite(e, dOut, sc, dIn, writeKept)) return false;
                plan.keep[s] = writeKept;
                kept = writeKept;
                return true;
            }
        }

        // Bare value expression statement: only retained if it has effects.
        DemandSet reads;
        if (e)
        {
            int w = TypeWidth(e->expressionType.baseType);
            if (!WalkExpr(e, FullMask(w > 0 ? w : 1), sc, reads, &dOut)) return false;
        }
        bool effect = e && ExprHasEffect(e);
        if (effect) plan.effectful = true;
        kept = effect;
        plan.keep[s] = kept;
        dIn = dOut;
        if (kept) DemandMerge(dIn, reads);
        return true;
    }

    case HLSLNodeType_ReturnStatement:
    {
        HLSLReturnStatement* rs = static_cast<HLSLReturnStatement*>(s);
        plan.keep[s] = true;
        DemandSet reads;
        unsigned m = plan.key.retMask;
        if (rs->expression != NULL)
        {
            int w = TypeWidth(rs->expression->expressionType.baseType);
            m &= FullMask(w > 0 ? w : 1);
            if (!WalkExpr(rs->expression, m, sc, reads, NULL)) return false;
        }
        dIn = reads; // return is a terminator: only its own demand flows back
        return true;
    }

    case HLSLNodeType_DiscardStatement:
        plan.keep[s] = true;
        plan.effectful = true;
        dIn = dOut;
        return true;

    case HLSLNodeType_BreakStatement:
    case HLSLNodeType_ContinueStatement:
        plan.keep[s] = true;
        dIn = dOut; // jumps to loop exit/header carrying the surrounding demand
        return true;

    case HLSLNodeType_IfStatement:
        return WalkIf(static_cast<HLSLIfStatement*>(s), dOut, sc, dIn, kept);

    case HLSLNodeType_ForStatement:
        return WalkFor(static_cast<HLSLForStatement*>(s), dOut, sc, dIn, kept);

    case HLSLNodeType_BlockStatement:
    {
        HLSLBlockStatement* block = static_cast<HLSLBlockStatement*>(s);
        Scope blockScope(&sc);
        CollectChainDecls(block->statement, blockScope);
        bool blockKept = false;
        if (!WalkChain(block->statement, dOut, blockScope, dIn, blockKept)) return false;
        kept = blockKept;
        plan.keep[s] = kept;
        return true;
    }

    default:
        return eng.Fail("unsupported statement node in reachable code", s);
    }
}

bool Analyzer::WalkChain(HLSLStatement* first, const DemandSet& dOut, Scope& sc,
                        DemandSet& dIn, bool& anyKept)
{
    std::vector<HLSLStatement*> sts;
    for (HLSLStatement* s = first; s != NULL; s = s->nextStatement)
        sts.push_back(s);

    // The first direct terminator ends the reachable part of this chain;
    // statements after it are unreachable (e.g. code after an early return).
    int termIndex = -1;
    for (int i = 0; i < (int)sts.size(); ++i)
    {
        if (sts[i]->nodeType == HLSLNodeType_ReturnStatement ||
            sts[i]->nodeType == HLSLNodeType_BreakStatement ||
            sts[i]->nodeType == HLSLNodeType_ContinueStatement)
        {
            termIndex = i;
            break;
        }
    }
    int last = termIndex >= 0 ? termIndex : (int)sts.size() - 1;

    DemandSet d = dOut;
    anyKept = false;

    // Backward threading over the reachable prefix (terminator first).
    for (int i = last; i >= 0; --i)
    {
        HLSLStatement* s = sts[i];
        bool kept = false;
        DemandSet in;
        if (!WalkStatement(s, d, sc, in, kept)) return false;
        kept = plan.keep.count(s) ? plan.keep[s] : kept;
        anyKept = anyKept || kept;
        d = in;
    }

    // Mark the unreachable tail as dropped (only when a direct terminator
    // was found; with no terminator the whole chain is reachable).
    if (termIndex >= 0)
    {
        for (int i = termIndex + 1; i < (int)sts.size(); ++i)
            plan.keep[sts[i]] = false;
    }

    dIn = d;
    return true;
}

// ---------------------------------------------------------------------------
// Builder: constructs the independent sliced HLSLTree
// ---------------------------------------------------------------------------

struct Builder
{
    SliceEngine& eng;
    Plan&        plan;
    Version&     version;

    explicit Builder(SliceEngine& e, Plan& p, Version& v) : eng(e), plan(p), version(v) {}

    const char* FN(const HLSLNode* n) { return eng.fileName; }
    int LN(const HLSLNode* n) { return n ? n->line : 1; }
    const char* IS(const char* s) { return s ? eng.outTree.AddString(s) : NULL; }

    template <class T>
    T* NewNode(const HLSLNode* src)
    {
        return eng.outTree.AddNode<T>(eng.fileName, LN(src));
    }

    HLSLExpression* MakeZero(const HLSLType& type);
    HLSLExpression* CloneExpr(const HLSLExpression* e, unsigned mask);
    HLSLExpression* CloneCall(const HLSLFunctionCall* call);
    HLSLStatement*  BuildChain(const HLSLStatement* first);
    void            BuildChainInto(const HLSLStatement* first, std::vector<HLSLStatement*>& out);
    HLSLStatement*  BuildStatement(HLSLStatement* s);
    HLSLDeclaration* BuildDeclChain(const HLSLDeclaration* first);
    HLSLReturnStatement* BuildMaskedReturn(HLSLReturnStatement* rs);
    void            RecordEmitted(const HLSLStatement* s) { version.emitted.insert(s); }
};

HLSLExpression* Builder::MakeZero(const HLSLType& type)
{
    int w = TypeWidth(type.baseType);
    if (w <= 1)
    {
        HLSLLiteralExpression* lit = NewNode<HLSLLiteralExpression>(NULL);
        lit->expressionType = type;
        lit->type = ScalarBaseOf(type.baseType);
        if (type.baseType == HLSLBaseType_Bool)
        {
            lit->bValue = false;
            lit->type = HLSLBaseType_Bool;
        }
        else if (type.baseType == HLSLBaseType_Int)
        {
            lit->iValue = 0;
            lit->type = HLSLBaseType_Int;
        }
        else if (type.baseType == HLSLBaseType_Uint)
        {
            lit->iValue = 0;
            lit->type = HLSLBaseType_Uint;
        }
        else
        {
            lit->fValue = 0.0f;
            lit->type = HLSLBaseType_Float;
        }
        return lit;
    }

    HLSLConstructorExpression* ctor = NewNode<HLSLConstructorExpression>(NULL);
    ctor->type = type;
    ctor->expressionType = type;
    HLSLExpression* head = NULL;
    HLSLExpression* tail = NULL;
    HLSLType scalarType = type;
    scalarType.baseType = ScalarBaseOf(type.baseType);
    for (int i = 0; i < w; ++i)
    {
        HLSLExpression* z = MakeZero(scalarType);
        z->nextExpression = NULL;
        if (!head) head = z;
        else tail->nextExpression = z;
        tail = z;
    }
    ctor->argument = head;
    return ctor;
}

HLSLExpression* Builder::CloneCall(const HLSLFunctionCall* call)
{
    std::map<const HLSLFunctionCall*, CallKey>::const_iterator it = plan.calls.find(call);
    if (it == plan.calls.end())
    {
        eng.Fail("internal: no demand context recorded for call", call);
        return NULL;
    }
    CallKey key = it->second;
    std::map<CallKey, Plan*>::iterator pit = eng.plans.find(key);
    if (pit == eng.plans.end())
    {
        eng.Fail("internal: missing plan for call context", call);
        return NULL;
    }
    Version* callee = eng.BuildVersion(key, pit->second, false, std::string());
    if (callee == NULL) return NULL;

    HLSLFunctionCall* nc = NewNode<HLSLFunctionCall>(call);
    nc->function = callee->outFunc;
    nc->numArguments = call->numArguments;
    nc->expressionType = callee->outFunc->returnType;

    std::vector<HLSLExpression*> args;
    CollectExpressions(call->argument, args);
    std::vector<HLSLArgument*> params;
    CollectArguments(key.def, params);

    HLSLExpression* head = NULL;
    HLSLExpression* tail = NULL;
    for (size_t i = 0; i < args.size(); ++i)
    {
        HLSLExpression* na = NULL;
        HLSLArgument* par = i < params.size() ? params[i] : NULL;
        bool isOut = par && (par->modifier == HLSLArgumentModifier_Out ||
                             par->modifier == HLSLArgumentModifier_Inout);

        if (isOut)
        {
            na = CloneExpr(args[i], FullMask(TypeWidth(args[i]->expressionType.baseType) > 0
                                                 ? TypeWidth(args[i]->expressionType.baseType)
                                                 : 1));
        }
        else if (par && i < pit->second->paramRead.size() && pit->second->paramRead[i] == 0 &&
                 !eng.ExprTreeHasEffect(args[i], plan))
        {
            // Dead input argument: same-type zero, but only when the original
            // argument carries no observable effect (effectful arguments are
            // cloned in full so their side effects stay in place).
            na = MakeZero(par->type);
        }
        else
        {
            int w = TypeWidth(args[i]->expressionType.baseType);
            na = CloneExpr(args[i], FullMask(w > 0 ? w : 1));
        }
        if (na == NULL) return NULL;
        na->nextExpression = NULL;
        if (!head) head = na;
        else tail->nextExpression = na;
        tail = na;
    }
    nc->argument = head;
    return nc;
}

HLSLExpression* Builder::CloneExpr(const HLSLExpression* e, unsigned mask)
{
    if (e == NULL) return NULL;

    // A fully unused component slot: replace a pure subtree by a same-type
    // zero; effectful subtrees are cloned so their effects survive.
    if (mask == 0 && e->nodeType != HLSLNodeType_FunctionCall &&
        !eng.ExprTreeHasEffect(e, plan))
    {
        return MakeZero(e->expressionType);
    }

    switch (e->nodeType)
    {
    case HLSLNodeType_LiteralExpression:
    {
        const HLSLLiteralExpression* lit = static_cast<const HLSLLiteralExpression*>(e);
        HLSLLiteralExpression* n = NewNode<HLSLLiteralExpression>(e);
        n->type = lit->type;
        n->expressionType = lit->expressionType;
        n->bValue = lit->bValue;
        n->fValue = lit->fValue;
        n->iValue = lit->iValue;
        return n;
    }

    case HLSLNodeType_IdentifierExpression:
    {
        const HLSLIdentifierExpression* id = static_cast<const HLSLIdentifierExpression*>(e);
        HLSLIdentifierExpression* n = NewNode<HLSLIdentifierExpression>(e);
        n->name = IS(id->name);
        n->global = id->global;
        n->expressionType = id->expressionType;
        return n;
    }

    case HLSLNodeType_CastingExpression:
    {
        const HLSLCastingExpression* c = static_cast<const HLSLCastingExpression*>(e);
        HLSLCastingExpression* n = NewNode<HLSLCastingExpression>(e);
        n->type = c->type;
        n->expressionType = c->expressionType;
        n->expression = CloneExpr(c->expression, mask);
        return n;
    }

    case HLSLNodeType_ConstructorExpression:
    {
        const HLSLConstructorExpression* c = static_cast<const HLSLConstructorExpression*>(e);
        HLSLConstructorExpression* n = NewNode<HLSLConstructorExpression>(e);
        n->type = c->type;
        n->expressionType = c->expressionType;
        std::vector<unsigned> argMasks = CtorArgMasks(c, mask);
        std::vector<HLSLExpression*> args;
        CollectExpressions(c->argument, args);
        HLSLExpression* head = NULL;
        HLSLExpression* tail = NULL;
        for (size_t i = 0; i < args.size(); ++i)
        {
            unsigned am = i < argMasks.size() ? argMasks[i] : 0;
            HLSLExpression* na = CloneExpr(args[i], am);
            if (!na) return NULL;
            na->nextExpression = NULL;
            if (!head) head = na;
            else tail->nextExpression = na;
            tail = na;
        }
        n->argument = head;
        return n;
    }

    case HLSLNodeType_UnaryExpression:
    {
        const HLSLUnaryExpression* u = static_cast<const HLSLUnaryExpression*>(e);
        HLSLUnaryExpression* n = NewNode<HLSLUnaryExpression>(e);
        n->unaryOp = u->unaryOp;
        n->expressionType = u->expressionType;
        n->expression = CloneExpr(u->expression, mask);
        return n;
    }

    case HLSLNodeType_BinaryExpression:
    {
        const HLSLBinaryExpression* b = static_cast<const HLSLBinaryExpression*>(e);
        HLSLBinaryExpression* n = NewNode<HLSLBinaryExpression>(e);
        n->binaryOp = b->binaryOp;
        n->expressionType = b->expressionType;

        if (IsAssignOp(b->binaryOp))
        {
            n->expression1 = CloneExpr(b->expression1,
                FullMask(TypeWidth(b->expression1->expressionType.baseType) > 0
                             ? TypeWidth(b->expression1->expressionType.baseType) : 1));
            n->expression2 = CloneExpr(b->expression2, mask);
        }
        else if (IsCompareOp(b->binaryOp) || IsLogicOp(b->binaryOp))
        {
            n->expression1 = CloneExpr(b->expression1,
                FullMask(TypeWidth(b->expression1->expressionType.baseType) > 0
                             ? TypeWidth(b->expression1->expressionType.baseType) : 1));
            n->expression2 = CloneExpr(b->expression2,
                FullMask(TypeWidth(b->expression2->expressionType.baseType) > 0
                             ? TypeWidth(b->expression2->expressionType.baseType) : 1));
        }
        else
        {
            int w1 = TypeWidth(b->expression1->expressionType.baseType);
            int w2 = TypeWidth(b->expression2->expressionType.baseType);
            unsigned lm = w1 <= 1 ? (mask ? 1u : 0u) : (mask & FullMask(w1));
            unsigned rm = w2 <= 1 ? (mask ? 1u : 0u) : (mask & FullMask(w2));
            n->expression1 = CloneExpr(b->expression1, lm);
            n->expression2 = CloneExpr(b->expression2, rm);
        }
        return n;
    }

    case HLSLNodeType_ConditionalExpression:
    {
        const HLSLConditionalExpression* c = static_cast<const HLSLConditionalExpression*>(e);
        HLSLConditionalExpression* n = NewNode<HLSLConditionalExpression>(e);
        n->expressionType = c->expressionType;
        n->condition = CloneExpr(c->condition, 1);
        n->trueExpression = CloneExpr(c->trueExpression, mask);
        n->falseExpression = CloneExpr(c->falseExpression, mask);
        return n;
    }

    case HLSLNodeType_MemberAccess:
    {
        const HLSLMemberAccess* ma = static_cast<const HLSLMemberAccess*>(e);
        HLSLMemberAccess* n = NewNode<HLSLMemberAccess>(e);
        n->field = IS(ma->field);
        n->swizzle = ma->swizzle;
        n->expressionType = ma->expressionType;
        int objW = TypeWidth(ma->object->expressionType.baseType);
        unsigned objMask = ma->swizzle
                               ? SwizzleObjectMask(ma->field, objW > 0 ? objW : 1, mask)
                               : FullMask(objW > 0 ? objW : 1);
        n->object = CloneExpr(ma->object, objMask);
        return n;
    }

    case HLSLNodeType_ArrayAccess:
    {
        const HLSLArrayAccess* a = static_cast<const HLSLArrayAccess*>(e);
        HLSLArrayAccess* n = NewNode<HLSLArrayAccess>(e);
        n->expressionType = a->expressionType;
        n->array = CloneExpr(a->array,
            FullMask(TypeWidth(a->array->expressionType.baseType) > 0
                         ? TypeWidth(a->array->expressionType.baseType) : 4));
        n->index = CloneExpr(a->index, 1);
        return n;
    }

    case HLSLNodeType_FunctionCall:
        return CloneCall(static_cast<const HLSLFunctionCall*>(e));

    default:
        eng.Fail("internal: cannot clone unsupported expression node", e);
        return NULL;
    }
}

HLSLDeclaration* Builder::BuildDeclChain(const HLSLDeclaration* first)
{
    HLSLDeclaration* head = NULL;
    HLSLDeclaration* tail = NULL;

    for (const HLSLDeclaration* d = first; d != NULL; d = d->nextDeclaration)
    {
        bool keep = plan.keep.count(d) ? plan.keep[d] : true;
        if (!keep) continue;

        HLSLDeclaration* nd = NewNode<HLSLDeclaration>(d);
        nd->name = IS(d->name);
        nd->type = d->type;
        nd->registerName = d->registerName ? IS(d->registerName) : NULL;
        nd->semantic = d->semantic ? IS(d->semantic) : NULL;
        nd->buffer = NULL;
        nd->assignment = NULL;

        unsigned m = plan.declMask.count(d) ? plan.declMask[d] : FullMask(TypeWidth(d->type.baseType) > 0
                                                                              ? TypeWidth(d->type.baseType) : 1);
        if (d->assignment != NULL)
        {
            nd->assignment = CloneExpr(d->assignment, m);
            if (nd->assignment == NULL) return NULL;
        }

        RecordEmitted(d);
        nd->nextDeclaration = NULL;
        nd->nextStatement = NULL;
        if (!head) head = nd;
        else tail->nextDeclaration = nd;
        tail = nd;
    }
    return head;
}

HLSLReturnStatement* Builder::BuildMaskedReturn(HLSLReturnStatement* rs)
{
    HLSLFunction* def = version.outFunc;
    int w = TypeWidth(def->returnType.baseType);
    unsigned M = plan.key.retMask & FullMask(w > 0 ? w : 1);

    HLSLReturnStatement* nr = NewNode<HLSLReturnStatement>(rs);

    if (rs->expression == NULL || M == FullMask(w > 0 ? w : 1))
    {
        nr->expression = rs->expression ? CloneExpr(rs->expression, M) : NULL;
        return nr;
    }

    // Partial return: evaluate the original expression into a generated temp
    // (demand-directed so dead component slots are zeroed), then return a
    // constructor that keeps only the requested components and zeroes the
    // rest. The temp is a generated statement and is not counted.
    std::ostringstream name;
    name << "__slice_ret_" << eng.tempSerial++ << "_" << rs->line;
    const char* tmpName = eng.outTree.AddString(name.str().c_str());

    HLSLDeclaration* tmp = eng.outTree.AddNode<HLSLDeclaration>(eng.fileName, rs->line);
    tmp->name = tmpName;
    tmp->type = def->returnType;
    tmp->assignment = CloneExpr(rs->expression, M);
    if (tmp->assignment == NULL) return NULL;
    // The temp is prepended to the same chain by the caller via a vector.
    nr->expression = NULL;
    nr->expression = NULL;

    HLSLConstructorExpression* ctor = eng.outTree.AddNode<HLSLConstructorExpression>(eng.fileName, rs->line);
    ctor->type = def->returnType;
    ctor->expressionType = def->returnType;

    HLSLType scalarType = def->returnType;
    scalarType.baseType = ScalarBaseOf(def->returnType.baseType);

    HLSLExpression* argHead = NULL;
    HLSLExpression* argTail = NULL;
    for (int c = 0; c < w; ++c)
    {
        HLSLExpression* comp = NULL;
        if (M & (1u << c))
        {
            HLSLIdentifierExpression* id = eng.outTree.AddNode<HLSLIdentifierExpression>(eng.fileName, rs->line);
            id->name = tmpName;
            id->global = false;
            id->expressionType = def->returnType;

            HLSLMemberAccess* ma = eng.outTree.AddNode<HLSLMemberAccess>(eng.fileName, rs->line);
            ma->object = id;
            char componentName[2] = { "xyzw"[c], '\0' };
            ma->field = eng.outTree.AddString(componentName);
            ma->swizzle = true;
            ma->expressionType = scalarType;
            comp = ma;
        }
        else
        {
            comp = MakeZero(scalarType);
        }
        comp->nextExpression = NULL;
        if (!argHead) argHead = comp;
        else argTail->nextExpression = comp;
        argTail = comp;
    }
    ctor->argument = argHead;
    nr->expression = ctor;

    // Stash the temp declaration on the return node via a side channel: the
    // caller (BuildStatement) asks for it through version-local storage.
    version.pendingTemps.push_back(tmp);
    return nr;
}

void Builder::BuildChainInto(const HLSLStatement* first, std::vector<HLSLStatement*>& out)
{
    for (const HLSLStatement* s = first; s != NULL; s = s->nextStatement)
    {
        if (s->nodeType == HLSLNodeType_Declaration)
        {
            // Chain membership is the first declarator; BuildDeclChain handles
            // the whole nextDeclaration list.
            HLSLDeclaration* nd = BuildDeclChain(static_cast<const HLSLDeclaration*>(s));
            if (nd) out.push_back(nd);
            continue;
        }

        if (!plan.keep.count(s) || !plan.keep[s])
            continue;

        HLSLStatement* ns = BuildStatement(const_cast<HLSLStatement*>(s));
        if (ns == NULL) return;
        if (s->nodeType == HLSLNodeType_ReturnStatement)
        {
            // BuildMaskedReturn may have queued a generated temp.
            std::vector<HLSLDeclaration*>& temps = version.pendingTemps;
            if (!temps.empty())
            {
                for (HLSLDeclaration* t : temps) out.push_back(t);
                temps.clear();
            }
        }
        out.push_back(ns);
        RecordEmitted(s);
    }
}

HLSLStatement* Builder::BuildChain(const HLSLStatement* first)
{
    std::vector<HLSLStatement*> out;
    BuildChainInto(first, out);
    HLSLStatement* head = NULL;
    HLSLStatement* tail = NULL;
    for (size_t i = 0; i < out.size(); ++i)
    {
        HLSLStatement* s = out[i];
        s->nextStatement = NULL;
        if (!head) head = s;
        else tail->nextStatement = s;
        tail = s;
    }
    return head;
}

HLSLStatement* Builder::BuildStatement(HLSLStatement* s)
{
    switch (s->nodeType)
    {
    case HLSLNodeType_ExpressionStatement:
    {
        const HLSLExpressionStatement* es = static_cast<const HLSLExpressionStatement*>(s);
        HLSLExpressionStatement* ns = NewNode<HLSLExpressionStatement>(s);
        if (es->expression && es->expression->nodeType == HLSLNodeType_FunctionCall)
            ns->expression = CloneCall(static_cast<const HLSLFunctionCall*>(es->expression));
        else
        {
            unsigned mask = plan.stmtMask.count(es->expression)
                                ? plan.stmtMask[es->expression]
                                : FullMask(TypeWidth(es->expression ? es->expression->expressionType.baseType
                                                                     : HLSLBaseType_Float) > 0
                                               ? TypeWidth(es->expression->expressionType.baseType) : 1);
            ns->expression = CloneExpr(es->expression, mask);
        }
        return ns;
    }

    case HLSLNodeType_ReturnStatement:
        return BuildMaskedReturn(static_cast<HLSLReturnStatement*>(s));

    case HLSLNodeType_DiscardStatement:
        return NewNode<HLSLDiscardStatement>(s);

    case HLSLNodeType_BreakStatement:
        return NewNode<HLSLBreakStatement>(s);

    case HLSLNodeType_ContinueStatement:
        return NewNode<HLSLContinueStatement>(s);

    case HLSLNodeType_IfStatement:
    {
        const HLSLIfStatement* ifs = static_cast<const HLSLIfStatement*>(s);
        HLSLIfStatement* n = NewNode<HLSLIfStatement>(s);
        n->isStatic = ifs->isStatic;
        n->condition = CloneExpr(ifs->condition, 1);
        n->statement = BuildChain(ifs->statement);
        n->elseStatement = ifs->elseStatement ? BuildChain(ifs->elseStatement) : NULL;
        return n;
    }

    case HLSLNodeType_ForStatement:
    {
        const HLSLForStatement* fs = static_cast<const HLSLForStatement*>(s);
        HLSLForStatement* n = NewNode<HLSLForStatement>(s);
        n->initialization = BuildDeclChain(fs->initialization);
        n->condition = fs->condition ? CloneExpr(fs->condition, 1) : NULL;
        n->increment = fs->increment
                           ? CloneExpr(fs->increment,
                               FullMask(TypeWidth(fs->increment->expressionType.baseType) > 0
                                            ? TypeWidth(fs->increment->expressionType.baseType) : 1))
                           : NULL;
        n->statement = BuildChain(fs->statement);
        return n;
    }

    case HLSLNodeType_BlockStatement:
    {
        const HLSLBlockStatement* b = static_cast<const HLSLBlockStatement*>(s);
        HLSLBlockStatement* n = NewNode<HLSLBlockStatement>(s);
        n->statement = BuildChain(b->statement);
        return n;
    }

    default:
        eng.Fail("internal: cannot rebuild unsupported statement", s);
        return NULL;
    }
}

// ---------------------------------------------------------------------------
// Engine build / finalize / counting
// ---------------------------------------------------------------------------

Version* SliceEngine::BuildVersion(const CallKey& key, Plan* plan, bool isEntry,
                                   const std::string& entryName)
{
    std::map<CallKey, Version*>::iterator existing = versions.find(key);
    if (existing != versions.end()) return existing->second;

    std::unique_ptr<Version> owned(new Version());
    Version* v = owned.get();
    v->key = key;
    v->plan = plan;
    v->isEntry = isEntry;
    versionStore.push_back(std::move(owned));
    versions[key] = v;
    buildOrder.push_back(v);

    HLSLFunction* def = const_cast<HLSLFunction*>(key.def);
    HLSLFunction* nf = outTree.AddNode<HLSLFunction>(fileName, def->line);
    v->outFunc = nf;

    if (isEntry)
    {
        nf->name = outTree.AddString(entryName.c_str());
    }
    else
    {
        std::ostringstream nm;
        nm << (def->name ? def->name : "helper") << "__slice" << nameSerial++
           << "_q" << std::hex << key.retMask << std::dec;
        for (size_t i = 0; i < key.outMask.size(); ++i)
        {
            if (key.outMask[i] != 0)
                nm << "_a" << i << "m" << std::hex << key.outMask[i] << std::dec;
        }
        nf->name = outTree.AddString(nm.str().c_str());
    }

    nf->returnType = def->returnType;
    nf->semantic = def->semantic ? outTree.AddString(def->semantic) : NULL;
    nf->sv_semantic = NULL;
    nf->numArguments = def->numArguments;
    nf->numOutputArguments = def->numOutputArguments;
    nf->forward = NULL;
    nf->hidden = false;

    HLSLArgument* argHead = NULL;
    HLSLArgument* argTail = NULL;
    for (HLSLArgument* a = def->argument; a != NULL; a = a->nextArgument)
    {
        HLSLArgument* na = outTree.AddNode<HLSLArgument>(fileName, a->line);
        na->name = a->name ? outTree.AddString(a->name) : NULL;
        na->modifier = a->modifier;
        na->type = a->type;
        na->semantic = a->semantic ? outTree.AddString(a->semantic) : NULL;
        na->sv_semantic = NULL;
        na->defaultValue = NULL;
        na->hidden = false;
        if (!argHead) argHead = na;
        else argTail->nextArgument = na;
        argTail = na;
    }
    nf->argument = argHead;

    Builder builder(*this, *plan, *v);
    nf->statement = builder.BuildChain(def->statement);
    if (error.size() != 0) return NULL;

    return v;
}

// Generic structural clone for global initializers (constant expressions in
// the supported subset; calls in global initializers are outside the spec).
static HLSLExpression* GenericCloneExpr(HLSLTree& tree, const HLSLExpression* e)
{
    if (e == NULL) return NULL;
    const char* fn = "slice.hlsl";
    switch (e->nodeType)
    {
    case HLSLNodeType_LiteralExpression:
    {
        const HLSLLiteralExpression* s = static_cast<const HLSLLiteralExpression*>(e);
        HLSLLiteralExpression* n = tree.AddNode<HLSLLiteralExpression>(fn, e->line);
        n->type = s->type; n->expressionType = s->expressionType;
        n->bValue = s->bValue; n->fValue = s->fValue; n->iValue = s->iValue;
        return n;
    }
    case HLSLNodeType_IdentifierExpression:
    {
        const HLSLIdentifierExpression* s = static_cast<const HLSLIdentifierExpression*>(e);
        HLSLIdentifierExpression* n = tree.AddNode<HLSLIdentifierExpression>(fn, e->line);
        n->name = tree.AddString(s->name); n->global = s->global;
        n->expressionType = s->expressionType;
        return n;
    }
    case HLSLNodeType_ConstructorExpression:
    {
        const HLSLConstructorExpression* s = static_cast<const HLSLConstructorExpression*>(e);
        HLSLConstructorExpression* n = tree.AddNode<HLSLConstructorExpression>(fn, e->line);
        n->type = s->type; n->expressionType = s->expressionType;
        HLSLExpression* h = NULL, *t = NULL;
        for (HLSLExpression* a = s->argument; a; a = a->nextExpression)
        {
            HLSLExpression* na = GenericCloneExpr(tree, a);
            if (!h) h = na; else t->nextExpression = na;
            t = na;
        }
        n->argument = h;
        return n;
    }
    case HLSLNodeType_UnaryExpression:
    {
        const HLSLUnaryExpression* s = static_cast<const HLSLUnaryExpression*>(e);
        HLSLUnaryExpression* n = tree.AddNode<HLSLUnaryExpression>(fn, e->line);
        n->unaryOp = s->unaryOp; n->expressionType = s->expressionType;
        n->expression = GenericCloneExpr(tree, s->expression);
        return n;
    }
    case HLSLNodeType_BinaryExpression:
    {
        const HLSLBinaryExpression* s = static_cast<const HLSLBinaryExpression*>(e);
        HLSLBinaryExpression* n = tree.AddNode<HLSLBinaryExpression>(fn, e->line);
        n->binaryOp = s->binaryOp; n->expressionType = s->expressionType;
        n->expression1 = GenericCloneExpr(tree, s->expression1);
        n->expression2 = GenericCloneExpr(tree, s->expression2);
        return n;
    }
    case HLSLNodeType_MemberAccess:
    {
        const HLSLMemberAccess* s = static_cast<const HLSLMemberAccess*>(e);
        HLSLMemberAccess* n = tree.AddNode<HLSLMemberAccess>(fn, e->line);
        n->field = tree.AddString(s->field); n->swizzle = s->swizzle;
        n->expressionType = s->expressionType;
        n->object = GenericCloneExpr(tree, s->object);
        return n;
    }
    default:
        return NULL;
    }
}

void SliceEngine::FinalizeRootChain()
{
    HLSLStatement* gHead = NULL;
    HLSLStatement* gTail = NULL;

    HLSLRoot* root = source->GetRoot();
    for (HLSLStatement* s = root->statement; s != NULL; s = s->nextStatement)
    {
        if (s->nodeType != HLSLNodeType_Declaration) continue;
        HLSLDeclaration* g = static_cast<HLSLDeclaration*>(s);
        if (globalsUsed.find(g) == globalsUsed.end()) continue;

        HLSLDeclaration* nd = outTree.AddNode<HLSLDeclaration>(fileName, g->line);
        nd->name = outTree.AddString(g->name);
        nd->type = g->type;
        nd->semantic = g->semantic ? outTree.AddString(g->semantic) : NULL;
        nd->registerName = g->registerName ? outTree.AddString(g->registerName) : NULL;
        nd->assignment = g->assignment ? GenericCloneExpr(outTree, g->assignment) : NULL;
        nd->nextDeclaration = NULL;
        nd->nextStatement = NULL;

        if (!gHead) gHead = nd;
        else gTail->nextStatement = nd;
        gTail = nd;
    }

    // Reverse build order places callees before callers (DFS preorder had
    // callers first); the entry is built first and ends up last.
    HLSLStatement* head = gHead;
    HLSLStatement* tail = gTail;
    for (std::vector<Version*>::reverse_iterator it = buildOrder.rbegin();
         it != buildOrder.rend(); ++it)
    {
        HLSLFunction* f = (*it)->outFunc;
        f->nextStatement = NULL;
        if (!head) head = f;
        else tail->nextStatement = f;
        tail = f;
    }

    outTree.GetRoot()->statement = head;
}

static void CollectCandidateStatements(HLSLStatement* first, std::set<const HLSLStatement*>& candidates)
{
    for (HLSLStatement* s = first; s != NULL; s = s->nextStatement)
    {
        if (s->nodeType == HLSLNodeType_Declaration)
        {
            for (HLSLDeclaration* d = static_cast<HLSLDeclaration*>(s); d != NULL;
                 d = d->nextDeclaration)
                candidates.insert(d);
        }
        else if (s->nodeType == HLSLNodeType_ExpressionStatement)
        {
            candidates.insert(s);
        }

        switch (s->nodeType)
        {
        case HLSLNodeType_IfStatement:
            CollectCandidateStatements(static_cast<HLSLIfStatement*>(s)->statement, candidates);
            if (static_cast<HLSLIfStatement*>(s)->elseStatement)
                CollectCandidateStatements(static_cast<HLSLIfStatement*>(s)->elseStatement, candidates);
            break;
        case HLSLNodeType_ForStatement:
        {
            HLSLForStatement* f = static_cast<HLSLForStatement*>(s);
            if (f->initialization)
                for (HLSLDeclaration* d = f->initialization; d != NULL; d = d->nextDeclaration)
                    candidates.insert(d);
            CollectCandidateStatements(f->statement, candidates);
            break;
        }
        case HLSLNodeType_BlockStatement:
            CollectCandidateStatements(static_cast<HLSLBlockStatement*>(s)->statement, candidates);
            break;
        default:
            break;
        }
    }
}

size_t SliceEngine::CountRemovedStatements() const
{
    std::set<const HLSLStatement*> emittedUnion;
    for (size_t i = 0; i < buildOrder.size(); ++i)
    {
        const Version* v = buildOrder[i];
        emittedUnion.insert(v->emitted.begin(), v->emitted.end());
    }

    std::set<const HLSLStatement*> candidates;
    for (size_t i = 0; i < buildOrder.size(); ++i)
        CollectCandidateStatements(const_cast<HLSLFunction*>(buildOrder[i]->key.def)->statement, candidates);

    size_t removed = 0;
    for (std::set<const HLSLStatement*>::const_iterator it = candidates.begin();
         it != candidates.end(); ++it)
    {
        if (emittedUnion.find(*it) == emittedUnion.end())
            ++removed;
    }
    return removed;
}

} // namespace slice_impl

// ---------------------------------------------------------------------------
// Public entry point (declared in HLSLComponentSlice.h, namespace M4)
// ---------------------------------------------------------------------------

bool GenerateOutputSlice(HLSLTree* source, const SliceRequest& request, SliceResult& result)
{
    using namespace slice_impl;

    result = SliceResult();

    auto fail = [&](const std::string& message) -> bool
    {
        result.hlsl.clear();
        result.glsl.clear();
        result.removedStatements = 0;
        result.specializedFunctions = 0;
        result.error = message;
        return false;
    };

    if (source == NULL)
        return fail("GenerateOutputSlice: null source HLSLTree");

    if (request.entry.empty())
        return fail("GenerateOutputSlice: SliceRequest.entry is empty");

    if (request.returnMask == 0)
        return fail("GenerateOutputSlice: returnMask must be non-zero");

    HLSLFunction* entry = source->FindFunction(request.entry.c_str());
    if (entry == NULL)
        return fail("GenerateOutputSlice: entry point '" + request.entry + "' was not found");

    SliceEngine engine(source);
    const HLSLFunction* entryDef = engine.ResolveDef(entry);
    if (entryDef == NULL || entryDef->statement == NULL)
        return fail("GenerateOutputSlice: entry point '" + request.entry + "' has no definition");

    int entryWidth = TypeWidth(entryDef->returnType.baseType);
    bool entryFloat = entryDef->returnType.baseType == HLSLBaseType_Float ||
                      entryDef->returnType.baseType == HLSLBaseType_Float2 ||
                      entryDef->returnType.baseType == HLSLBaseType_Float3 ||
                      entryDef->returnType.baseType == HLSLBaseType_Float4 ||
                      entryDef->returnType.baseType == HLSLBaseType_Half ||
                      entryDef->returnType.baseType == HLSLBaseType_Half2 ||
                      entryDef->returnType.baseType == HLSLBaseType_Half3 ||
                      entryDef->returnType.baseType == HLSLBaseType_Half4;
    if (entryWidth < 1 || !entryFloat || entryDef->returnType.array)
        return fail("GenerateOutputSlice: entry '" + request.entry +
                    "' must return float/float2/float3/float4");

    if (request.returnMask & ~FullMask(entryWidth))
    {
        std::ostringstream os;
        os << "GenerateOutputSlice: returnMask 0x" << std::hex << request.returnMask
           << " names components beyond the entry return width " << std::dec << entryWidth;
        return fail(os.str());
    }

    std::string typeReason;
    for (HLSLArgument* a = entryDef->argument; a != NULL; a = a->nextArgument)
    {
        if (a->modifier == HLSLArgumentModifier_Out ||
            a->modifier == HLSLArgumentModifier_Inout)
        {
            return fail("GenerateOutputSlice: entry point '" + request.entry +
                        "' may only take in parameters; output parameters are not supported");
        }
        if (!IsSupportedType(a->type, typeReason))
        {
            std::ostringstream os;
            os << "GenerateOutputSlice: reachable unsupported entry parameter at line "
               << a->line << ": " << typeReason;
            return fail(os.str());
        }
    }

    CallKey entryKey;
    entryKey.def = entryDef;
    entryKey.retMask = request.returnMask;
    entryKey.outMask.assign(entryDef->numArguments, 0);

    Plan* entryPlan = engine.GetPlan(entryKey, NULL);
    if (entryPlan == NULL)
        return fail("GenerateOutputSlice: " + engine.FormatError());

    Version* entryVersion = engine.BuildVersion(entryKey, entryPlan, true, request.entry);
    if (entryVersion == NULL || entryVersion->outFunc == NULL)
        return fail("GenerateOutputSlice: " + (engine.error.empty() ? "slicing rewrite failed"
                                                                     : engine.FormatError()));

    engine.FinalizeRootChain();
    if (!engine.error.empty())
        return fail("GenerateOutputSlice: " + engine.FormatError());

    // Produce the sliced legacy HLSL through the existing HLSL generator.
    {
        HLSLGenerator hlslGenerator;
        if (!hlslGenerator.Generate(&engine.outTree, HLSLGenerator::Target_PixelShader,
                                    request.entry.c_str(), /*legacy=*/true))
        {
            return fail("GenerateOutputSlice: HLSL generation failed for the sliced tree");
        }
        const char* hlsl = hlslGenerator.GetResult();
        if (hlsl == NULL || hlsl[0] == '\0')
            return fail("GenerateOutputSlice: HLSL generator produced an empty result");
        result.hlsl = hlsl;
    }

    // Produce the fragment GLSL through the existing GLSL generator production
    // path (fragment shader, GLSL 1.40).
    {
        GLSLGenerator glslGenerator;
        if (!glslGenerator.Generate(&engine.outTree, GLSLGenerator::Target_FragmentShader,
                                   GLSLGenerator::Version_140, request.entry.c_str()))
        {
            return fail("GenerateOutputSlice: GLSL generation failed for the sliced tree");
        }
        const char* glsl = glslGenerator.GetResult();
        if (glsl == NULL || glsl[0] == '\0')
            return fail("GenerateOutputSlice: GLSL generator produced an empty result");
        result.glsl = glsl;
    }

    size_t helperVersions = 0;
    for (size_t i = 0; i < engine.buildOrder.size(); ++i)
    {
        if (!engine.buildOrder[i]->isEntry) ++helperVersions;
    }
    result.specializedFunctions = helperVersions;
    result.removedStatements = engine.CountRemovedStatements();
    result.error.clear();
    return true;
}

} // namespace M4
