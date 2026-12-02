//
// Task sensitivity test suite: adjoints, compounds and compat groups.
//
// The numerical checks execute the GLSL source produced by
// MaterialXGenGlsl::GlslSensitivityGenerator through a small in-process
// GLSL-subset interpretation bridge. Every executed function body and
// expression is parsed from the production-generated pixel source; the
// bridge never evaluates the original MaterialX graph itself.
//

#include "task_support/check.h"
#include "task_support/fixture.h"

#include <MaterialXGenGlsl/Sensitivity.h>

#include <MaterialXCore/Document.h>
#include <MaterialXFormat/Util.h>
#include <MaterialXFormat/XmlIo.h>
#include <MaterialXGenShader/GenContext.h>
#include <MaterialXGenShader/Shader.h>

#include <array>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace sens_test
{

namespace mx = MaterialX;

// ===========================================================================
// Tiny GLSL subset interpreter for the exact dialect emitted by
// GlslSensitivityGenerator (float/vec3/vec4, arithmetic, sin/cos/dot/
// normalize/length/mix, vec3/vec4 constructors, constant indexing,
// if/else, user functions with out parameters).
// ===========================================================================

struct GVal
{
    int kind = 0; // 0 = float, 3 = vec3, 4 = vec4
    double f = 0.0;
    double c[4] = {0.0, 0.0, 0.0, 0.0};

    static GVal fl(double x) { GVal v; v.kind = 0; v.f = x; return v; }
    static GVal vec(int n, const double* x)
    {
        GVal v;
        v.kind = n;
        for (int i = 0; i < n && i < 4; ++i) v.c[i] = x[i];
        return v;
    }
};

struct GTok
{
    int kind; // 0 ident, 1 number, 2 punctuation
    std::string text;
    double num = 0.0;
    size_t off = 0;
};

struct GExpr
{
    enum Type { NUM, VAR, CALL, INDEX, UNARY, BIN } type = NUM;
    double num = 0.0;
    std::string name;
    std::string op;
    std::vector<std::unique_ptr<GExpr>> args;
    std::unique_ptr<GExpr> left;
    std::unique_ptr<GExpr> right;
};
using GExprPtr = std::unique_ptr<GExpr>;

struct GStmt
{
    enum Type { DECL, ASSIGN, EXPR, IF, RET } type = EXPR;
    std::string name;
    int dtype = 0;
    GExprPtr expr;
    GExprPtr cond;
    std::vector<GStmt> thenBody;
    std::vector<GStmt> elseBody;
};

struct GParam
{
    std::string name;
    int dtype = 0;
    bool out = false;
};

struct GFunc
{
    std::string name;
    int retType = 0; // -1 void
    std::vector<GParam> params;
    std::vector<GStmt> body;
};

struct GEnv
{
    std::unordered_map<std::string, GVal> vars;
    GEnv* parent = nullptr;
};

class GlslBridge
{
  public:
    explicit GlslBridge(const std::string& source) : _source(source)
    {
        tokenize(source);
        parseTop();
    }

    /// Run main() with the given float uniform overrides and return the
    /// four components of the written `root` vec4.
    std::array<double, 4> run(const std::map<std::string, double>& overrides)
    {
        for (const auto& kv : overrides)
        {
            _global.vars[kv.first] = GVal::fl(kv.second);
        }
        GEnv mainEnv;
        mainEnv.parent = &_global;
        auto it = _funcs.find("main");
        if (it == _funcs.end()) throw std::runtime_error("generated source has no main()");
        execStmts(it->second.body, mainEnv);
        auto rootIt = _global.vars.find("root");
        if (rootIt == _global.vars.end()) throw std::runtime_error("generated source never writes root");
        const GVal& root = rootIt->second;
        return {root.c[0], root.c[1], root.c[2], root.c[3]};
    }

    double uniformFloat(const std::string& name) const
    {
        auto it = _global.vars.find(name);
        return it == _global.vars.end() ? 0.0 : it->second.f;
    }

    bool hasFunction(const std::string& name) const { return _funcs.count(name) != 0; }
    const std::string& source() const { return _source; }

  private:
    std::string _source;
    std::vector<GTok> _toks;
    size_t _pos = 0;
    GEnv _global;
    std::unordered_map<std::string, GFunc> _funcs;

    // -- tokenizer --------------------------------------------------------

    void tokenize(const std::string& src)
    {
        for (size_t i = 0; i < src.size();)
        {
            char ch = src[i];
            if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') { ++i; continue; }
            if (ch == '/' && i + 1 < src.size() && src[i + 1] == '/')
            {
                while (i < src.size() && src[i] != '\n') ++i;
                continue;
            }
            if (ch == '#')
            {
                while (i < src.size() && src[i] != '\n') ++i;
                continue;
            }
            if (std::isalpha(static_cast<unsigned char>(ch)) || ch == '_')
            {
                size_t j = i + 1;
                while (j < src.size() &&
                       (std::isalnum(static_cast<unsigned char>(src[j])) || src[j] == '_'))
                    ++j;
                _toks.push_back({0, src.substr(i, j - i), 0.0, i});
                i = j;
                continue;
            }
            if (std::isdigit(static_cast<unsigned char>(ch)) ||
                (ch == '.' && i + 1 < src.size() &&
                 std::isdigit(static_cast<unsigned char>(src[i + 1]))))
            {
                size_t j = i;
                bool dot = false, exp = false;
                while (j < src.size())
                {
                    char d = src[j];
                    if (std::isdigit(static_cast<unsigned char>(d))) { ++j; }
                    else if (d == '.' && !dot && !exp) { dot = true; ++j; }
                    else if ((d == 'e' || d == 'E') && !exp)
                    {
                        exp = true;
                        ++j;
                        if (j < src.size() && (src[j] == '+' || src[j] == '-')) ++j;
                    }
                    else break;
                }
                std::string num = src.substr(i, j - i);
                _toks.push_back({1, num, std::strtod(num.c_str(), nullptr), i});
                i = j;
                continue;
            }
            _toks.push_back({2, std::string(1, ch), 0.0, i});
            ++i;
        }
    }

    const GTok& peek(size_t off = 0) const
    {
        static const GTok eof{2, "", 0.0};
        return _pos + off < _toks.size() ? _toks[_pos + off] : eof;
    }
    GTok nextTok() { return _toks[_pos++]; }
    bool acceptPunct(const std::string& p)
    {
        if (peek().kind == 2 && peek().text == p) { ++_pos; return true; }
        return false;
    }
    void expectPunct(const std::string& p)
    {
        if (!acceptPunct(p))
            throw std::runtime_error("bridge: expected '" + p + "' but got '" + peek().text +
                                     "' at line " + std::to_string(currentLine()));
    }
    int currentLine() const
    {
        size_t off = _pos < _toks.size() ? _toks[_pos].off : _source.size();
        int line = 1;
        for (size_t i = 0; i < off && i < _source.size(); ++i)
            if (_source[i] == '\n') ++line;
        return line;
    }
    std::string expectIdent()
    {
        if (peek().kind != 0)
            throw std::runtime_error("bridge: expected identifier but got '" + peek().text + "'");
        return nextTok().text;
    }
    static int typeKind(const std::string& t)
    {
        if (t == "float" || t == "int") return 0;
        if (t == "vec3") return 3;
        if (t == "vec4") return 4;
        if (t == "void") return -1;
        return -2;
    }

    // -- parser -----------------------------------------------------------

    void parseTop()
    {
        while (_pos < _toks.size())
        {
            const GTok& t = peek();
            if (t.kind == 2 && t.text == ";") { ++_pos; continue; }

            if (t.kind == 0 && (t.text == "uniform" || t.text == "out"))
            {
                ++_pos;
                int dt = typeKind(expectIdent());
                std::string name = expectIdent();
                GVal init;
                bool hasInit = false;
                if (acceptPunct("="))
                {
                    GExprPtr e = parseExpr();
                    init = evalConst(*e);
                    hasInit = true;
                }
                expectPunct(";");
                _global.vars[name] = hasInit ? init : zeroVal(dt);
                continue;
            }

            int ret = typeKind(t.text);
            if (ret >= -1 && t.kind == 0)
            {
                ++_pos;
                std::string name = expectIdent();
                expectPunct("(");
                GFunc f;
                f.name = name;
                f.retType = ret;
                while (!peekPunct(")"))
                {
                    bool out = false;
                    if (peek().kind == 0 && peek().text == "out") { ++_pos; out = true; }
                    int dt = typeKind(expectIdent());
                    std::string pname = expectIdent();
                    f.params.push_back({pname, dt, out});
                    if (acceptPunct(",")) continue;
                    break;
                }
                expectPunct(")");
                expectPunct("{");
                f.body = parseStmts();
                expectPunct("}");
                _funcs[name] = std::move(f);
                continue;
            }
            throw std::runtime_error("bridge: unexpected top-level token '" + t.text + "'");
        }
    }

    bool peekPunct(const std::string& p) const
    {
        return peek().kind == 2 && peek().text == p;
    }

    std::vector<GStmt> parseStmts()
    {
        std::vector<GStmt> body;
        while (!peekPunct("}"))
        {
            body.push_back(parseStmt());
        }
        return body;
    }

    GStmt parseStmt()
    {
        const GTok& t = peek();
        if (t.kind == 0 && t.text == "if")
        {
            nextTok();
            expectPunct("(");
            GStmt s;
            s.type = GStmt::IF;
            s.cond = parseExpr();
            expectPunct(")");
            expectPunct("{");
            s.thenBody = parseStmts();
            expectPunct("}");
            if (peek().kind == 0 && peek().text == "else")
            {
                nextTok();
                expectPunct("{");
                s.elseBody = parseStmts();
                expectPunct("}");
            }
            return s;
        }
        if (t.kind == 0 && t.text == "return")
        {
            nextTok();
            GStmt s;
            s.type = GStmt::RET;
            if (!peekPunct(";")) s.expr = parseExpr();
            expectPunct(";");
            return s;
        }
        int dt = typeKind(t.text);
        if (dt >= 0 && t.kind == 0)
        {
            nextTok();
            GStmt s;
            s.type = GStmt::DECL;
            s.dtype = dt;
            s.name = expectIdent();
            if (acceptPunct("=")) s.expr = parseExpr();
            expectPunct(";");
            return s;
        }

        GExprPtr e = parseExpr();
        if (acceptPunct("="))
        {
            GStmt s;
            s.type = GStmt::ASSIGN;
            if (e->type != GExpr::VAR) throw std::runtime_error("bridge: assignment target is not a variable");
            s.name = e->name;
            s.expr = parseExpr();
            expectPunct(";");
            return s;
        }
        expectPunct(";");
        GStmt s;
        s.type = GStmt::EXPR;
        s.expr = std::move(e);
        return s;
    }

    GExprPtr parseExpr() { return parseComparison(); }

    GExprPtr parseComparison()
    {
        GExprPtr l = parseAdd();
        while (peekPunct(">"))
        {
            std::string op = nextTok().text;
            GExprPtr r = parseAdd();
            auto e = std::make_unique<GExpr>();
            e->type = GExpr::BIN; e->op = op; e->left = std::move(l); e->right = std::move(r);
            l = std::move(e);
        }
        return l;
    }
    GExprPtr parseAdd()
    {
        GExprPtr l = parseMul();
        while (peekPunct("+") || peekPunct("-"))
        {
            std::string op = nextTok().text;
            GExprPtr r = parseMul();
            auto e = std::make_unique<GExpr>();
            e->type = GExpr::BIN; e->op = op; e->left = std::move(l); e->right = std::move(r);
            l = std::move(e);
        }
        return l;
    }
    GExprPtr parseMul()
    {
        GExprPtr l = parseUnary();
        while (peekPunct("*") || peekPunct("/"))
        {
            std::string op = nextTok().text;
            GExprPtr r = parseUnary();
            auto e = std::make_unique<GExpr>();
            e->type = GExpr::BIN; e->op = op; e->left = std::move(l); e->right = std::move(r);
            l = std::move(e);
        }
        return l;
    }
    GExprPtr parseUnary()
    {
        if (peekPunct("-") || peekPunct("+"))
        {
            std::string op = nextTok().text;
            GExprPtr operand = parseUnary();
            auto e = std::make_unique<GExpr>();
            e->type = GExpr::UNARY; e->op = op; e->left = std::move(operand);
            return e;
        }
        return parsePrimary();
    }
    GExprPtr parsePostfix(GExprPtr base)
    {
        while (peekPunct("["))
        {
            ++_pos;
            GExprPtr index = parseExpr();
            expectPunct("]");
            auto e = std::make_unique<GExpr>();
            e->type = GExpr::INDEX; e->left = std::move(base); e->right = std::move(index);
            base = std::move(e);
        }
        return base;
    }
    GExprPtr parsePrimary()
    {
        const GTok& t = peek();
        if (t.kind == 1)
        {
            ++_pos;
            auto e = std::make_unique<GExpr>();
            e->type = GExpr::NUM; e->num = t.num;
            return e;
        }
        if (t.kind == 2 && t.text == "(")
        {
            ++_pos;
            GExprPtr inner = parseExpr();
            expectPunct(")");
            return parsePostfix(std::move(inner));
        }
        if (t.kind == 0)
        {
            std::string name = nextTok().text;
            GExprPtr e;
            if (peekPunct("("))
            {
                ++_pos;
                auto call = std::make_unique<GExpr>();
                call->type = GExpr::CALL; call->name = name;
                if (!peekPunct(")"))
                {
                    while (true)
                    {
                        call->args.push_back(parseExpr());
                        if (acceptPunct(",")) continue;
                        expectPunct(")");
                        break;
                    }
                }
                else
                {
                    ++_pos; // empty argument list: consume ')'
                }
                e = std::move(call);
            }
            else
            {
                auto v = std::make_unique<GExpr>();
                v->type = GExpr::VAR; v->name = name;
                e = std::move(v);
            }
            return parsePostfix(std::move(e));
        }
        throw std::runtime_error("bridge: unexpected token '" + t.text + "' in expression");
    }

    // -- evaluation -------------------------------------------------------

    static GVal zeroVal(int dtype)
    {
        double z[4] = {0, 0, 0, 0};
        return GVal::vec(dtype < 0 ? 0 : dtype, z);
    }

    GVal evalConst(const GExpr& e) { return eval(e, _global); }

    GVal lookupVar(const std::string& name, GEnv& env)
    {
        for (GEnv* p = &env; p; p = p->parent)
        {
            auto it = p->vars.find(name);
            if (it != p->vars.end()) return it->second;
        }
        throw std::runtime_error("bridge: unknown variable '" + name + "'");
    }

    void assignVar(const std::string& name, const GVal& value, GEnv& env)
    {
        for (GEnv* p = &env; p; p = p->parent)
        {
            auto it = p->vars.find(name);
            if (it != p->vars.end()) { it->second = value; return; }
        }
        env.vars[name] = value;
    }

    static double component(const GVal& v, int i)
    {
        return v.kind == 0 ? v.f : v.c[i];
    }
    static int vectorLength(const GVal& v) { return v.kind == 0 ? 1 : v.kind; }

    static double applyScalar(const std::string& op, double a, double b)
    {
        if (op == "+") return a + b;
        if (op == "-") return a - b;
        if (op == "*") return a * b;
        if (op == "/") return a / b;
        throw std::runtime_error("bridge: unknown operator '" + op + "'");
    }

    GVal evalBin(const GExpr& e, GEnv& env)
    {
        GVal a = eval(*e.left, env);
        GVal b = eval(*e.right, env);
        if (e.op == ">")
        {
            return GVal::fl(component(a, 0) > component(b, 0) ? 1.0 : 0.0);
        }
        int n = std::max(vectorLength(a), vectorLength(b));
        GVal result;
        result.kind = (n == 1) ? 0 : n; // GVal.kind is a type tag (0 float, 3 vec3, ...)
        for (int i = 0; i < n; ++i)
        {
            result.c[i] = applyScalar(e.op, component(a, i), component(b, i));
        }
        if (n == 1) result.f = result.c[0];
        return result;
    }

    GVal eval(const GExpr& e, GEnv& env)
    {
        switch (e.type)
        {
            case GExpr::NUM:
                return GVal::fl(e.num);
            case GExpr::VAR:
                return lookupVar(e.name, env);
            case GExpr::INDEX:
            {
                GVal base = eval(*e.left, env);
                GVal idx = eval(*e.right, env);
                int i = static_cast<int>(idx.f);
                if (base.kind == 0) return GVal::fl(base.f);
                if (i < 0 || i >= base.kind) throw std::runtime_error("bridge: vector index out of range");
                return GVal::fl(base.c[i]);
            }
            case GExpr::UNARY:
            {
                GVal v = eval(*e.left, env);
                if (e.op != "-") return v;
                if (v.kind == 0) return GVal::fl(-v.f);
                GVal r = v;
                for (int i = 0; i < v.kind; ++i) r.c[i] = -v.c[i];
                return r;
            }
            case GExpr::BIN:
                return evalBin(e, env);
            case GExpr::CALL:
                return evalCall(e, env);
        }
        throw std::runtime_error("bridge: invalid expression");
    }

    GVal evalBuiltin(const std::string& name, const std::vector<GExprPtr>& args, GEnv& env)
    {
        auto arg = [&](size_t i) { return eval(*args[i], env); };
        if (name == "sin" || name == "cos")
        {
            GVal v = arg(0);
            if (v.kind == 0) return GVal::fl(name == "sin" ? std::sin(v.f) : std::cos(v.f));
            GVal r = v;
            for (int i = 0; i < v.kind; ++i)
                r.c[i] = name == "sin" ? std::sin(v.c[i]) : std::cos(v.c[i]);
            return r;
        }
        if (name == "dot")
        {
            GVal a = arg(0), b = arg(1);
            double s = 0.0;
            for (int i = 0; i < std::min(a.kind, b.kind); ++i) s += a.c[i] * b.c[i];
            return GVal::fl(s);
        }
        if (name == "length")
        {
            GVal v = arg(0);
            double s = 0.0;
            for (int i = 0; i < v.kind; ++i) s += v.c[i] * v.c[i];
            return GVal::fl(std::sqrt(s));
        }
        if (name == "normalize")
        {
            GVal v = arg(0);
            double len = 0.0;
            for (int i = 0; i < v.kind; ++i) len += v.c[i] * v.c[i];
            len = std::sqrt(len);
            GVal r = v;
            for (int i = 0; i < v.kind; ++i) r.c[i] = v.c[i] / len;
            return r;
        }
        if (name == "mix")
        {
            GVal a = arg(0), b = arg(1), t = arg(2);
            int n = std::max(vectorLength(a), vectorLength(b));
            GVal r; r.kind = (n == 1) ? 0 : n;
            double tw = t.kind == 0 ? t.f : t.c[0];
            for (int i = 0; i < n; ++i)
            {
                double ai = component(a, i), bi = component(b, i);
                r.c[i] = ai * (1.0 - tw) + bi * tw;
            }
            if (n == 1) r.f = r.c[0];
            return r;
        }
        if (name == "vec3" || name == "vec4")
        {
            int n = name == "vec3" ? 3 : 4;
            double x[4] = {0, 0, 0, 0};
            for (int i = 0; i < n; ++i) x[i] = eval(*args[i], env).f;
            return GVal::vec(n, x);
        }
        throw std::runtime_error("bridge: unknown builtin '" + name + "'");
    }

    GVal evalCall(const GExpr& e, GEnv& caller)
    {
        if (e.name == "sin" || e.name == "cos" || e.name == "dot" || e.name == "length" ||
            e.name == "normalize" || e.name == "mix" || e.name == "vec3" || e.name == "vec4")
        {
            return evalBuiltin(e.name, e.args, caller);
        }

        auto it = _funcs.find(e.name);
        if (it == _funcs.end()) throw std::runtime_error("bridge: unknown function '" + e.name + "'");
        const GFunc& f = it->second;
        if (e.args.size() != f.params.size())
            throw std::runtime_error("bridge: argument count mismatch for '" + e.name + "'");

        GEnv callee;
        callee.parent = &_global;
        std::vector<std::pair<GEnv*, std::string>> outWrites;
        for (size_t k = 0; k < f.params.size(); ++k)
        {
            GVal value = eval(*e.args[k], caller);
            callee.vars[f.params[k].name] = value;
            if (f.params[k].out)
            {
                if (e.args[k]->type != GExpr::VAR)
                    throw std::runtime_error("bridge: out argument must be a variable for '" + e.name + "'");
                outWrites.push_back({&caller, e.args[k]->name});
            }
        }

        std::optional<GVal> returned = execStmts(f.body, callee);

        size_t outIndex = 0;
        for (size_t k = 0; k < f.params.size(); ++k)
        {
            if (!f.params[k].out) continue;
            GVal written = callee.vars.at(f.params[k].name);
            assignVar(outWrites[outIndex].second, written, *outWrites[outIndex].first);
            ++outIndex;
        }

        if (returned) return *returned;
        return zeroVal(f.retType);
    }

    std::optional<GVal> execStmts(const std::vector<GStmt>& stmts, GEnv& env)
    {
        const bool trace = std::getenv("BRIDGE_TRACE") != nullptr;
        auto fmtVal = [](const GVal& v) {
            std::ostringstream os;
            if (v.kind == 0) os << v.f;
            else { os << "vec" << v.kind << "("; for (int i = 0; i < v.kind; ++i) { if (i) os << ","; os << v.c[i]; } os << ")"; }
            return os.str();
        };
        for (const GStmt& s : stmts)
        {
            switch (s.type)
            {
                case GStmt::DECL:
                {
                    GVal value = s.expr ? eval(*s.expr, env) : zeroVal(s.dtype);
                    env.vars[s.name] = value;
                    if (trace) std::cerr << "TRACE DECL " << s.name << " = " << fmtVal(value) << "\n";
                    break;
                }
                case GStmt::ASSIGN:
                {
                    GVal value = eval(*s.expr, env);
                    assignVar(s.name, value, env);
                    if (trace) std::cerr << "TRACE ASSIGN " << s.name << " = " << fmtVal(value) << "\n";
                    break;
                }
                case GStmt::EXPR:
                    eval(*s.expr, env);
                    break;
                case GStmt::IF:
                {
                    GVal cond = eval(*s.cond, env);
                    const std::vector<GStmt>& branch = cond.f != 0.0 ? s.thenBody : s.elseBody;
                    if (auto ret = execStmts(branch, env)) return ret;
                    break;
                }
                case GStmt::RET:
                    if (s.expr) return eval(*s.expr, env);
                    return GVal::fl(0.0);
            }
        }
        return std::nullopt;
    }
};

// ===========================================================================
// MaterialX document / generation helpers
// ===========================================================================

inline mx::DocumentPtr makeDocument(const std::string& xml)
{
    mx::DocumentPtr library = mx::createDocument();
    mx::FileSearchPath paths;
    paths.append(mx::FilePath("."));
    mx::loadLibraries({"libraries"}, paths, library);

    mx::DocumentPtr doc = mx::createDocument();
    doc->setDataLibrary(library);
    mx::readFromXmlString(doc, xml);
    return doc;
}

inline void addSourcePaths(mx::GenContext& context)
{
    mx::FileSearchPath path;
    path.append(mx::FilePath("libraries"));
    context.registerSourceCodeSearchPath(path);
}

struct SensRun
{
    mx::DocumentPtr doc;
    mx::ShaderGeneratorPtr generator;
    std::unique_ptr<mx::GenContext> context;
    mx::SensitivityResult result;
    std::unique_ptr<GlslBridge> bridge;
};

inline SensRun runSensitivity(const std::string& xml, const mx::StringVec& paths,
                             const std::string& shaderName = "task_sens")
{
    SensRun run;
    run.doc = makeDocument(xml);
    run.generator = mx::GlslShaderGenerator::create();
    run.context = std::make_unique<mx::GenContext>(run.generator);
    addSourcePaths(*run.context);
    mx::OutputPtr root = run.doc->getOutput("root");
    if (!root) throw std::runtime_error("test document has no 'root' output");
    run.result = mx::GlslSensitivityGenerator::generate(shaderName, root, paths, *run.context);
    run.bridge = std::make_unique<GlslBridge>(
        run.result.shader->getStage(mx::Stage::PIXEL).getSourceCode());
    return run;
}

inline std::array<double, 4> evalPoint(GlslBridge& bridge, const mx::StringVec& uniforms,
                                       const std::vector<double>& values)
{
    std::map<std::string, double> overrides;
    for (size_t i = 0; i < uniforms.size() && i < values.size(); ++i)
        overrides[uniforms[i]] = values[i];
    return bridge.run(overrides);
}

inline double finiteDifference(GlslBridge& bridge, const mx::StringVec& uniforms,
                               const std::vector<double>& point, size_t parameterIndex, double h)
{
    auto evaluate = [&](double delta)
    {
        std::map<std::string, double> overrides;
        for (size_t i = 0; i < uniforms.size(); ++i)
            overrides[uniforms[i]] = point[i];
        overrides[uniforms[parameterIndex]] = point[parameterIndex] + delta;
        return bridge.run(overrides)[0];
    };
    return (evaluate(h) - evaluate(-h)) / (2.0 * h);
}

inline bool finite4(const std::array<double, 4>& v)
{
    for (double x : v)
        if (!std::isfinite(x)) return false;
    return true;
}

inline bool closeDoubles(double a, double b, double absoluteTolerance, double relativeTolerance)
{
    if (!std::isfinite(a) || !std::isfinite(b)) return false;
    return std::abs(a - b) <=
           absoluteTolerance + relativeTolerance * std::max(std::abs(a), std::abs(b));
}

struct CheckBag
{
    int failures = 0;
};

inline void checkThat(CheckBag& bag, bool condition, const char* expression,
                     const char* file, int line)
{
    if (!task_check(condition ? 1 : 0, expression, file, line)) ++bag.failures;
}

#define CK(bag, condition) checkThat((bag), static_cast<bool>(condition), #condition, __FILE__, __LINE__)

inline size_t countSubstring(const std::string& haystack, const std::string& needle)
{
    size_t count = 0;
    size_t pos = 0;
    while ((pos = haystack.find(needle, pos)) != std::string::npos)
    {
        ++count;
        pos += needle.size();
    }
    return count;
}

inline bool throwsException(const std::function<void()>& fn, std::string* message = nullptr)
{
    try
    {
        fn();
        return false;
    }
    catch (const std::exception& e)
    {
        if (message) *message = e.what();
        return true;
    }
}

// ===========================================================================
// Test documents
// ===========================================================================

const char* const XML_MIX = R"XML(
<materialx version="1.39">
  <add name="px" type="float">
    <input name="in1" type="float" value="1.0"/>
    <input name="in2" type="float" value="0.25"/>
  </add>
  <multiply name="py" type="float">
    <input name="in1" type="float" value="2.0"/>
    <input name="in2" type="float" value="0.5"/>
  </multiply>
  <add name="pz" type="float">
    <input name="in1" type="float" value="1.0"/>
    <input name="in2" type="float" value="0.5"/>
  </add>
  <sin name="sx" type="float"><input name="in" type="float" nodename="px"/></sin>
  <cos name="cy" type="float"><input name="in" type="float" nodename="py"/></cos>
  <multiply name="m1" type="float">
    <input name="in1" type="float" nodename="sx"/>
    <input name="in2" type="float" nodename="cy"/>
  </multiply>
  <divide name="dv" type="float">
    <input name="in1" type="float" nodename="m1"/>
    <input name="in2" type="float" nodename="pz"/>
  </divide>
  <add name="fin" type="float">
    <input name="in1" type="float" nodename="dv"/>
    <input name="in2" type="float" value="3.0"/>
  </add>
  <output name="root" type="float" nodename="fin"/>
</materialx>
)XML";

const char* const XML_DIAMOND = R"XML(
<materialx version="1.39">
  <add name="dia" type="float">
    <input name="in1" type="float" value="1.0"/>
    <input name="in2" type="float" value="2.0"/>
  </add>
  <multiply name="sq" type="float">
    <input name="in1" type="float" nodename="dia"/>
    <input name="in2" type="float" nodename="dia"/>
  </multiply>
  <sin name="sn" type="float"><input name="in" type="float" nodename="dia"/></sin>
  <add name="mg" type="float">
    <input name="in1" type="float" nodename="sq"/>
    <input name="in2" type="float" nodename="sn"/>
  </add>
  <multiply name="pair" type="float">
    <input name="in1" type="float" value="1.5"/>
    <input name="in2" type="float" value="2.0"/>
  </multiply>
  <add name="rf" type="float">
    <input name="in1" type="float" nodename="mg"/>
    <input name="in2" type="float" nodename="pair"/>
  </add>
  <output name="root" type="float" nodename="rf"/>
</materialx>
)XML";

const char* const XML_BROADCAST = R"XML(
<materialx version="1.39">
  <combine3 name="cb" type="vector3">
    <input name="in1" type="float" value="0.7"/>
    <input name="in2" type="float" value="1.3"/>
    <input name="in3" type="float" value="2.1"/>
  </combine3>
  <multiply name="bvm" type="vector3">
    <input name="in1" type="vector3" nodename="cb"/>
    <input name="in2" type="float" value="1.5"/>
  </multiply>
  <normalize name="nz" type="vector3">
    <input name="in" type="vector3" nodename="cb"/>
  </normalize>
  <combine3 name="cb2" type="vector3">
    <input name="in1" type="float" value="0.2"/>
    <input name="in2" type="float" value="0.4"/>
    <input name="in3" type="float" value="0.6"/>
  </combine3>
  <dotproduct name="dp" type="float">
    <input name="in1" type="vector3" nodename="bvm"/>
    <input name="in2" type="vector3" nodename="cb2"/>
  </dotproduct>
  <extract name="ex" type="float">
    <input name="in" type="vector3" nodename="nz"/>
    <input name="index" type="integer" value="1"/>
  </extract>
  <mix name="mx1" type="float">
    <input name="fg" type="float" nodename="dp"/>
    <input name="bg" type="float" nodename="ex"/>
    <input name="mix" type="float" value="0.3"/>
  </mix>
  <output name="root" type="float" nodename="mx1"/>
</materialx>
)XML";

const char* const XML_IFGREATER = R"XML(
<materialx version="1.39">
  <add name="cva" type="float">
    <input name="in1" type="float" value="1.0"/>
    <input name="in2" type="float" value="0.5"/>
  </add>
  <multiply name="hi" type="float">
    <input name="in1" type="float" value="2.0"/>
    <input name="in2" type="float" value="3.0"/>
  </multiply>
  <add name="lo" type="float">
    <input name="in1" type="float" value="4.0"/>
    <input name="in2" type="float" value="1.0"/>
  </add>
  <ifgreater name="ig" type="float">
    <input name="value1" type="float" nodename="cva"/>
    <input name="value2" type="float" value="1.0"/>
    <input name="in1" type="float" nodename="hi"/>
    <input name="in2" type="float" nodename="lo"/>
  </ifgreater>
  <output name="root" type="float" nodename="ig"/>
</materialx>
)XML";

const char* const XML_SINGLE = R"XML(
<materialx version="1.39">
  <sin name="sn" type="float"><input name="in" type="float" value="0.6"/></sin>
  <multiply name="mm" type="float">
    <input name="in1" type="float" nodename="sn"/>
    <input name="in2" type="float" value="2.5"/>
  </multiply>
  <add name="ad" type="float">
    <input name="in1" type="float" nodename="mm"/>
    <input name="in2" type="float" value="1.0"/>
  </add>
  <output name="root" type="float" nodename="ad"/>
</materialx>
)XML";

const char* const XML_PAIR_COMPOUND = R"XML(
<materialx version="1.39">
  <nodedef name="ND_pair" node="pair">
    <input name="a" type="float" value="0.0"/>
    <input name="b" type="float" value="0.0"/>
    <output name="o1" type="float"/>
    <output name="o2" type="float"/>
  </nodedef>
  <nodegraph name="NG_pair" nodedef="ND_pair">
    <add name="s" type="float">
      <input name="in1" type="float" interfacename="a"/>
      <input name="in2" type="float" interfacename="b"/>
    </add>
    <multiply name="p" type="float">
      <input name="in1" type="float" interfacename="a"/>
      <input name="in2" type="float" interfacename="b"/>
    </multiply>
    <output name="o1" type="float" nodename="s"/>
    <output name="o2" type="float" nodename="p"/>
  </nodegraph>
  <implementation name="IM_pair_genglsl" nodedef="ND_pair" target="genglsl" nodegraph="NG_pair"/>

  <pair name="c1" type="multioutput">
    <input name="a" type="float" value="1.0"/>
    <input name="b" type="float" value="2.0"/>
  </pair>
  <pair name="c2" type="multioutput">
    <input name="a" type="float" value="3.0"/>
    <input name="b" type="float" value="4.0"/>
  </pair>
  <add name="u1" type="float">
    <input name="in1" type="float" nodename="c1" output="o1"/>
    <input name="in2" type="float" nodename="c1" output="o2"/>
  </add>
  <add name="u2" type="float">
    <input name="in1" type="float" nodename="c2" output="o1"/>
    <input name="in2" type="float" nodename="c2" output="o2"/>
  </add>
  <add name="rf" type="float">
    <input name="in1" type="float" nodename="u1"/>
    <input name="in2" type="float" nodename="u2"/>
  </add>
  <output name="root" type="float" nodename="rf"/>
</materialx>
)XML";

const char* const XML_NESTED_COMPOUND = R"XML(
<materialx version="1.39">
  <nodedef name="ND_inner" node="inner">
    <input name="x" type="float" value="0.0"/>
    <input name="y" type="float" value="0.0"/>
    <output name="out" type="float"/>
  </nodedef>
  <nodegraph name="NG_inner" nodedef="ND_inner">
    <add name="ay" type="float">
      <input name="in1" type="float" interfacename="y"/>
      <input name="in2" type="float" value="1.0"/>
    </add>
    <sin name="sx" type="float">
      <input name="in" type="float" interfacename="x"/>
    </sin>
    <multiply name="mi" type="float">
      <input name="in1" type="float" nodename="sx"/>
      <input name="in2" type="float" nodename="ay"/>
    </multiply>
    <output name="out" type="float" nodename="mi"/>
  </nodegraph>
  <implementation name="IM_inner_genglsl" nodedef="ND_inner" target="genglsl" nodegraph="NG_inner"/>

  <nodedef name="ND_outer" node="outer">
    <input name="a" type="float" value="0.0"/>
    <input name="b" type="float" value="0.0"/>
    <output name="out" type="float"/>
  </nodedef>
  <nodegraph name="NG_outer" nodedef="ND_outer">
    <inner name="i1" type="float">
      <input name="x" type="float" interfacename="a"/>
      <input name="y" type="float" value="2.0"/>
    </inner>
    <inner name="i2" type="float">
      <input name="x" type="float" interfacename="a"/>
      <input name="y" type="float" interfacename="b"/>
    </inner>
    <add name="ao" type="float">
      <input name="in1" type="float" nodename="i1"/>
      <input name="in2" type="float" nodename="i2"/>
    </add>
    <output name="out" type="float" nodename="ao"/>
  </nodegraph>
  <implementation name="IM_outer_genglsl" nodedef="ND_outer" target="genglsl" nodegraph="NG_outer"/>

  <outer name="t1" type="float">
    <input name="a" type="float" value="1.0"/>
    <input name="b" type="float" value="2.0"/>
  </outer>
  <outer name="t2" type="float">
    <input name="a" type="float" value="0.8"/>
    <input name="b" type="float" value="4.0"/>
  </outer>
  <add name="rf" type="float">
    <input name="in1" type="float" nodename="t1"/>
    <input name="in2" type="float" nodename="t2"/>
  </add>
  <output name="root" type="float" nodename="rf"/>
</materialx>
)XML";

const char* const XML_THREE_COMPOUNDS = R"XML(
<materialx version="1.39">
  <nodedef name="ND_ca" node="ca"><input name="x" type="float" value="0"/><output name="out" type="float"/></nodedef>
  <nodegraph name="NG_ca" nodedef="ND_ca">
    <add name="a1" type="float"><input name="in1" type="float" interfacename="x"/><input name="in2" type="float" value="1.0"/></add>
    <output name="out" type="float" nodename="a1"/>
  </nodegraph>
  <implementation name="IM_ca_genglsl" nodedef="ND_ca" target="genglsl" nodegraph="NG_ca"/>

  <nodedef name="ND_cb" node="cb"><input name="x" type="float" value="0"/><output name="out" type="float"/></nodedef>
  <nodegraph name="NG_cb" nodedef="ND_cb">
    <multiply name="b1" type="float"><input name="in1" type="float" interfacename="x"/><input name="in2" type="float" value="2.0"/></multiply>
    <output name="out" type="float" nodename="b1"/>
  </nodegraph>
  <implementation name="IM_cb_genglsl" nodedef="ND_cb" target="genglsl" nodegraph="NG_cb"/>

  <nodedef name="ND_cc" node="cc"><input name="x" type="float" value="0"/><output name="out" type="float"/></nodedef>
  <nodegraph name="NG_cc" nodedef="ND_cc">
    <sin name="c1" type="float"><input name="in" type="float" interfacename="x"/></sin>
    <output name="out" type="float" nodename="c1"/>
  </nodegraph>
  <implementation name="IM_cc_genglsl" nodedef="ND_cc" target="genglsl" nodegraph="NG_cc"/>

  <ca name="h1" type="float"><input name="x" type="float" value="1.0"/></ca>
  <cb name="h2" type="float"><input name="x" type="float" value="3.0"/></cb>
  <cc name="h3" type="float"><input name="x" type="float" value="2.0"/></cc>
  <add name="r1" type="float"><input name="in1" type="float" nodename="h1"/><input name="in2" type="float" nodename="h2"/></add>
  <add name="r2" type="float"><input name="in1" type="float" nodename="r1"/><input name="in2" type="float" nodename="h3"/></add>
  <output name="root" type="float" nodename="r2"/>
</materialx>
)XML";

const char* const XML_FIXTURE = R"XML(
<materialx version="1.39">
  <multiply name="m" type="float">
    <input name="in1" type="float" value="0.5"/>
    <input name="in2" type="float" value="2.0"/>
  </multiply>
  <output name="root" type="float" nodename="m"/>
</materialx>
)XML";

const char* const XML_SWAP = R"XML(
<materialx version="1.39">
  <multiply name="mm" type="float">
    <input name="in1" type="float" value="2.0"/>
    <input name="in2" type="float" value="3.0"/>
  </multiply>
  <output name="root" type="float" nodename="mm"/>
</materialx>
)XML";

const char* const XML_CONNECTED_PARAM = R"XML(
<materialx version="1.39">
  <constant name="k" type="float"><input name="value" type="float" value="1.5"/></constant>
  <multiply name="m" type="float">
    <input name="in1" type="float" nodename="k"/>
    <input name="in2" type="float" value="2.0"/>
  </multiply>
  <output name="root" type="float" nodename="m"/>
</materialx>
)XML";

const char* const XML_NONFLOAT_PARAM = R"XML(
<materialx version="1.39">
  <normalize name="nz" type="vector3">
    <input name="in" type="vector3" value="1.0, 2.0, 3.0"/>
  </normalize>
  <extract name="ex" type="float">
    <input name="in" type="vector3" nodename="nz"/>
    <input name="index" type="integer" value="0"/>
  </extract>
  <output name="root" type="float" nodename="ex"/>
</materialx>
)XML";

const char* const XML_UNREACHABLE_PARAM = R"XML(
<materialx version="1.39">
  <multiply name="live" type="float">
    <input name="in1" type="float" value="1.0"/>
    <input name="in2" type="float" value="2.0"/>
  </multiply>
  <multiply name="orphan" type="float">
    <input name="in1" type="float" value="3.0"/>
    <input name="in2" type="float" value="4.0"/>
  </multiply>
  <output name="root" type="float" nodename="live"/>
</materialx>
)XML";

const char* const XML_UNSUPPORTED_NODE = R"XML(
<materialx version="1.39">
  <clamp name="cl" type="float">
    <input name="in" type="float" value="0.5"/>
    <input name="min" type="float" value="0.0"/>
    <input name="max" type="float" value="1.0"/>
  </clamp>
  <output name="root" type="float" nodename="cl"/>
</materialx>
)XML";

const char* const XML_RECURSIVE_COMPOUND = R"XML(
<materialx version="1.39">
  <nodedef name="ND_rec" node="rec">
    <input name="x" type="float" value="0.0"/>
    <output name="out" type="float"/>
  </nodedef>
  <nodegraph name="NG_rec" nodedef="ND_rec">
    <rec name="r1" type="float">
      <input name="x" type="float" interfacename="x"/>
    </rec>
    <output name="out" type="float" nodename="r1"/>
  </nodegraph>
  <implementation name="IM_rec_genglsl" nodedef="ND_rec" target="genglsl" nodegraph="NG_rec"/>
  <rec name="top" type="float">
    <input name="x" type="float" value="1.0"/>
  </rec>
  <output name="root" type="float" nodename="top"/>
</materialx>
)XML";

// ===========================================================================
// Analytic references (independent hand-derived formulas)
// ===========================================================================

std::array<double, 4> analyticMix(const std::vector<double>& p)
{
    double X = p[0], Y = p[1], Z = p[2];
    double tX = X + 0.25;
    double tY = 0.5 * Y;
    double tZ = Z + 0.5;
    double sX = std::sin(tX), cX = std::cos(tX);
    double sY = std::sin(tY), cY = std::cos(tY);
    double value = sX * cY / tZ + 3.0;
    double gX = cX * cY / tZ;
    double gY = sX * (-sY * 0.5) / tZ;
    double gZ = -sX * cY / (tZ * tZ);
    return {value, gX, gY, gZ};
}

std::array<double, 4> analyticDiamond(const std::vector<double>& p)
{
    double P = p[0], Q = p[1], R = p[2];
    double t = P + 2.0;
    double value = t * t + std::sin(t) + Q * R;
    double gP = (2.0 * t + std::cos(t));
    double gQ = R;
    double gR = Q;
    return {value, gP, gQ, gR};
}

std::array<double, 4> analyticBroadcast(const std::vector<double>& p)
{
    double X = p[0], Y = p[1], W = p[2];
    const double Z = 2.1;
    const double c0 = 0.2, c1 = 0.4, c2 = 0.6;
    double L3 = std::pow(X * X + Y * Y + Z * Z, 1.5);
    double L = std::sqrt(X * X + Y * Y + Z * Z);
    double n1 = Y / L;
    double S = c0 * X + c1 * Y + c2 * Z;
    double value = 0.7 * n1 + 0.3 * W * S;
    double gX = 0.7 * (-Y * X / L3) + 0.3 * W * c0;
    double gY = 0.7 * ((X * X + Z * Z) / L3) + 0.3 * W * c1;
    double gW = 0.3 * S;
    return {value, gX, gY, gW};
}

std::array<double, 4> analyticSingle(double X)
{
    double value = std::sin(X) * 2.5 + 1.0;
    double g0 = 2.5 * std::cos(X);
    return {value, g0, 0.0, 0.0};
}

std::array<double, 4> analyticPairCompound(const std::vector<double>& p)
{
    double A = p[0], B = p[1], C = p[2];
    const double D = 4.0; // c2/b constant
    // V = (A+B+A*B) + (C+D+C*D)
    double value = A + B + A * B + C + D + C * D;
    double gA = 1.0 + B;
    double gB = 1.0 + A;
    double gC = 1.0 + D;
    return {value, gA, gB, gC};
}

std::array<double, 4> analyticNestedCompound(const std::vector<double>& p)
{
    double A = p[0], B = p[1], C = p[2];
    // outer(a,b) = sin(a)*(b+4); t2 has b=4 -> 8*sin(C)
    double value = std::sin(A) * (B + 4.0) + 8.0 * std::sin(C);
    double gA = std::cos(A) * (B + 4.0);
    double gB = std::sin(A);
    double gC = 8.0 * std::cos(C);
    return {value, gA, gB, gC};
}

/// Verify one evaluation point: generated value/gradients against the
/// independent analytic formula and two central-difference step sizes.
void verifyPoint(CheckBag& bag, GlslBridge& bridge, const mx::StringVec& uniforms,
                 const std::vector<double>& point, const std::array<double, 4>& analytic,
                 int parameterCount)
{
    auto generated = evalPoint(bridge, uniforms, point);
    CK(bag, finite4(generated));

    for (int i = 0; i < 4; ++i)
    {
        // Analytic comparison, item by item after isfinite.
        CK(bag, closeDoubles(generated[i], analytic[i], 1e-6, 1e-6));
    }

    for (int i = 0; i < parameterCount; ++i)
    {
        double fdCoarse = finiteDifference(bridge, uniforms, point, static_cast<size_t>(i), 1e-3);
        double fdFine = finiteDifference(bridge, uniforms, point, static_cast<size_t>(i), 1e-5);
        CK(bag, std::isfinite(fdCoarse) && std::isfinite(fdFine));
        CK(bag, closeDoubles(generated[i + 1], fdCoarse, 2e-4, 1e-4));
        CK(bag, closeDoubles(generated[i + 1], fdFine, 1e-7, 1e-6));
    }

    // Missing gradient channels must be exactly zero.
    for (int i = parameterCount + 1; i < 4; ++i)
    {
        CK(bag, generated[i] == 0.0);
    }
}

// ===========================================================================
// adjoints group
// ===========================================================================

int case_adj_mixed()
{
    try
    {
        CheckBag bag;
        mx::StringVec paths = {"px/in1", "py/in1", "pz/in1"};
        SensRun run = runSensitivity(XML_MIX, paths);
        const mx::StringVec& uniforms = run.result.parameterUniforms;
        CK(bag, uniforms == mx::StringVec({"px_in1", "py_in1", "pz_in1"}));
        CK(bag, run.result.pullbackDefinitions == 0);
        CK(bag, run.result.pullbackCalls == 0);
        CK(bag, run.bridge->hasFunction("mx_sensitivity"));
        CK(bag, countSubstring(run.bridge->source(), "mx_sensitivity(") >= 2);

        std::vector<std::vector<double>> points = {
            {1.0, 2.0, 1.0}, {0.6, 1.4, 0.8}, {1.8, 0.3, 1.2}};
        for (const auto& point : points)
            verifyPoint(bag, *run.bridge, uniforms, point, analyticMix(point), 3);

        TASK_CHECK(bag.failures == 0);
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << "CASE adjoints/mixed exception: " << e.what() << "\n";
        TASK_CHECK(false);
        return 1;
    }
}

int case_adj_diamond()
{
    try
    {
        CheckBag bag;
        mx::StringVec paths = {"dia/in1", "pair/in1", "pair/in2"};
        SensRun run = runSensitivity(XML_DIAMOND, paths);
        const mx::StringVec& uniforms = run.result.parameterUniforms;
        CK(bag, uniforms == mx::StringVec({"dia_in1", "pair_in1", "pair_in2"}));

        // The same diamond output feeds both inputs of sq (repeated edge) and
        // the sin branch; the two pair inputs are the two sides of one node.
        CK(bag, countSubstring(run.bridge->source(), "p1_0 * p1_0") >= 1 ||
                   countSubstring(run.bridge->source(), "(p0_0 * p0_0)") >= 1);

        std::vector<std::vector<double>> points = {
            {1.0, 1.5, 2.0}, {0.5, 2.0, 1.0}, {2.0, 0.5, 2.5}};
        for (const auto& point : points)
            verifyPoint(bag, *run.bridge, uniforms, point, analyticDiamond(point), 3);

        TASK_CHECK(bag.failures == 0);
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << "CASE adjoints/diamond exception: " << e.what() << "\n";
        TASK_CHECK(false);
        return 1;
    }
}

int case_adj_broadcast()
{
    try
    {
        CheckBag bag;
        mx::StringVec paths = {"cb/in1", "cb/in2", "bvm/in2"};
        SensRun run = runSensitivity(XML_BROADCAST, paths);
        const mx::StringVec& uniforms = run.result.parameterUniforms;
        CK(bag, uniforms == mx::StringVec({"cb_in1", "cb_in2", "bvm_in2"}));

        const std::string& source = run.bridge->source();
        // Broadcast reduction must appear for the float scalar gradient.
        CK(bag, source.find("[0] + (") != std::string::npos ||
                   source.find("[0] +") != std::string::npos);
        // Constant extract index is folded as a literal component.
        CK(bag, source.find("(p3_0)[1]") != std::string::npos);

        std::vector<std::vector<double>> points = {
            {0.7, 1.3, 1.5}, {1.2, 0.8, 0.9}, {0.3, 2.0, 1.1}};
        for (const auto& point : points)
            verifyPoint(bag, *run.bridge, uniforms, point, analyticBroadcast(point), 3);

        TASK_CHECK(bag.failures == 0);
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << "CASE adjoints/broadcast exception: " << e.what() << "\n";
        TASK_CHECK(false);
        return 1;
    }
}

int case_adj_ifgreater()
{
    try
    {
        CheckBag bag;
        mx::StringVec paths = {"cva/in1", "hi/in1", "lo/in1"};
        SensRun run = runSensitivity(XML_IFGREATER, paths);
        const mx::StringVec& uniforms = run.result.parameterUniforms;
        CK(bag, uniforms == mx::StringVec({"cva_in1", "hi_in1", "lo_in1"}));
        const std::string& source = run.bridge->source();
        // Both forward and reverse selection must use the strict comparison.
        CK(bag, countSubstring(source, " > ") >= 2);

        // Safe points clearly on each side of the switch (P > 0.5).
        struct PointCase { std::vector<double> p; std::array<double,4> a; };
        std::vector<PointCase> cases = {
            {{1.5, 2.0, 4.0}, {6.0, 0.0, 3.0, 0.0}},  // true side: 3*Q
            {{2.2, 1.3, 4.0}, {3.9, 0.0, 3.0, 0.0}},  // true side
            {{-0.2, 2.0, 4.0}, {5.0, 0.0, 0.0, 1.0}}, // false side: R+1
            {{0.0, 2.0, 7.0}, {8.0, 0.0, 0.0, 1.0}}   // false side
        };
        for (const auto& tc : cases)
            verifyPoint(bag, *run.bridge, uniforms, tc.p, tc.a, 3);

        // Equality follows the production generator's strict '>' routing:
        // P=0.5 makes value1 == value2 (1.0), so the in2 (false) branch wins.
        std::map<std::string, double> equalityOverrides = {
            {uniforms[0], 0.5}, {uniforms[1], 2.0}, {uniforms[2], 4.0}};
        auto equality = run.bridge->run(equalityOverrides);
        CK(bag, finite4(equality));
        CK(bag, closeDoubles(equality[0], 5.0, 1e-9, 0.0)); // R + 1 = 5, not 3Q = 6

        TASK_CHECK(bag.failures == 0);
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << "CASE adjoints/ifgreater exception: " << e.what() << "\n";
        TASK_CHECK(false);
        return 1;
    }
}

int case_adj_single()
{
    try
    {
        CheckBag bag;
        mx::StringVec paths = {"sn/in"};
        SensRun run = runSensitivity(XML_SINGLE, paths);
        const mx::StringVec& uniforms = run.result.parameterUniforms;
        CK(bag, uniforms == mx::StringVec({"sn_in"}));
        CK(bag, run.result.pullbackDefinitions == 0);
        CK(bag, run.result.pullbackCalls == 0);

        std::vector<double> points = {0.6, 1.1, -0.4};
        for (double x : points)
        {
            std::vector<double> point = {x};
            verifyPoint(bag, *run.bridge, uniforms, point, analyticSingle(x), 1);
        }
        TASK_CHECK(bag.failures == 0);
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << "CASE adjoints/single exception: " << e.what() << "\n";
        TASK_CHECK(false);
        return 1;
    }
}

// ===========================================================================
// compounds group
// ===========================================================================

int case_compound_double_output_twice()
{
    try
    {
        CheckBag bag;
        mx::StringVec paths = {"c1/a", "c1/b", "c2/a"};
        SensRun run = runSensitivity(XML_PAIR_COMPOUND, paths);
        const mx::StringVec& uniforms = run.result.parameterUniforms;
        CK(bag, uniforms == mx::StringVec({"c1_a", "c1_b", "c2_a"}));

        // One distinct double-output implementation -> one pullback definition;
        // two call sites at the root -> two static pullback calls.
        CK(bag, run.result.pullbackDefinitions == 1);
        CK(bag, run.result.pullbackCalls == 2);

        const std::string& source = run.bridge->source();
        CK(bag, run.bridge->hasFunction("mx_pull_c0"));
        CK(bag, run.bridge->hasFunction("mx_fwd_c0"));
        // The pullback takes both output cotangents jointly.
        CK(bag, source.find("co0, float co1") != std::string::npos ||
                   source.find("float co0, float co1") != std::string::npos);
        // Two root call sites of the same reusable pullback.
        CK(bag, countSubstring(source, "mx_pull_c0(") == 3); // definition + 2 calls

        std::vector<std::vector<double>> points = {
            {1.0, 2.0, 3.0}, {0.8, 1.5, 2.2}, {2.0, 0.5, 1.0}};
        for (const auto& point : points)
            verifyPoint(bag, *run.bridge, uniforms, point, analyticPairCompound(point), 3);

        TASK_CHECK(bag.failures == 0);
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << "CASE compounds/double_output_twice exception: " << e.what() << "\n";
        TASK_CHECK(false);
        return 1;
    }
}

int case_compound_nested_reuse()
{
    try
    {
        CheckBag bag;
        mx::StringVec paths = {"t1/a", "t1/b", "t2/a"};
        SensRun run = runSensitivity(XML_NESTED_COMPOUND, paths);
        const mx::StringVec& uniforms = run.result.parameterUniforms;
        CK(bag, uniforms == mx::StringVec({"t1_a", "t1_b", "t2_a"}));

        // Two distinct compound implementations (inner + outer) -> 2 defs.
        // Root calls outer twice (2); each outer body calls inner twice (2):
        // total static pullback call sites = 4.
        CK(bag, run.result.pullbackDefinitions == 2);
        CK(bag, run.result.pullbackCalls == 4);

        const std::string& source = run.bridge->source();
        // Both reusable pullback functions exist.
        CK(bag, source.find("void mx_pull_c") != std::string::npos);
        // Count actual pullback call statements (lines that invoke, not define).
        size_t callLines = 0;
        std::istringstream stream(source);
        std::string line;
        while (std::getline(stream, line))
        {
            if (line.find("mx_pull_c") != std::string::npos &&
                line.find("void mx_pull_c") == std::string::npos)
                ++callLines;
        }
        CK(bag, callLines == 4);

        std::vector<std::vector<double>> points = {
            {1.0, 2.0, 0.8}, {0.5, 1.0, 1.2}, {1.4, 3.0, 0.3}};
        for (const auto& point : points)
            verifyPoint(bag, *run.bridge, uniforms, point, analyticNestedCompound(point), 3);

        TASK_CHECK(bag.failures == 0);
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << "CASE compounds/nested_reuse exception: " << e.what() << "\n";
        TASK_CHECK(false);
        return 1;
    }
}

int case_compound_three_implementations()
{
    try
    {
        CheckBag bag;
        mx::StringVec paths = {"h1/x"};
        SensRun run = runSensitivity(XML_THREE_COMPOUNDS, paths);
        const mx::StringVec& uniforms = run.result.parameterUniforms;
        CK(bag, uniforms == mx::StringVec({"h1_x"}));
        CK(bag, run.result.pullbackDefinitions == 3);
        CK(bag, run.result.pullbackCalls == 3);

        // V = (X+1) + (3*2) + sin(2) = X + 7 + sin(2); g0 = 1.
        auto generated = evalPoint(*run.bridge, uniforms, {1.0});
        CK(bag, finite4(generated));
        double expectedValue = 1.0 + 7.0 + std::sin(2.0);
        CK(bag, closeDoubles(generated[0], expectedValue, 1e-9, 0.0));
        CK(bag, closeDoubles(generated[1], 1.0, 1e-9, 0.0));
        CK(bag, generated[2] == 0.0 && generated[3] == 0.0);

        double fd = finiteDifference(*run.bridge, uniforms, {1.0}, 0, 1e-5);
        CK(bag, closeDoubles(generated[1], fd, 1e-7, 1e-6));

        TASK_CHECK(bag.failures == 0);
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << "CASE compounds/three_implementations exception: " << e.what() << "\n";
        TASK_CHECK(false);
        return 1;
    }
}

// ===========================================================================
// compat group
// ===========================================================================

int case_compat_failure_reuse()
{
    try
    {
        CheckBag bag;

        mx::DocumentPtr fixtureDoc = makeDocument(XML_FIXTURE);
        mx::ShaderGeneratorPtr generator = mx::GlslShaderGenerator::create();
        mx::GenContext context(generator);
        addSourcePaths(context);

        auto validRequest = [&]() -> mx::SensitivityResult {
            return mx::GlslSensitivityGenerator::generate(
                "reuse_probe", fixtureDoc->getOutput("root"), mx::StringVec{"m/in1"}, context);
        };
        auto executeValid = [&](const mx::SensitivityResult& result) {
            GlslBridge bridge(result.shader->getStage(mx::Stage::PIXEL).getSourceCode());
            auto out = bridge.run({});
            CK(bag, finite4(out));
            // fixture: m = m_in1 * m_in2 = 0.5 * 2.0 = 1.0; d/d m_in1 = 2.0
            CK(bag, closeDoubles(out[0], 1.0, 1e-9, 0.0));
            CK(bag, closeDoubles(out[1], 2.0, 1e-9, 0.0));
            CK(bag, out[2] == 0.0 && out[3] == 0.0);
        };

        // Baseline valid request on the shared context.
        mx::SensitivityResult baseline = validRequest();
        CK(bag, baseline.parameterUniforms == mx::StringVec({"m_in1"}));
        CK(bag, baseline.pullbackDefinitions == 0 && baseline.pullbackCalls == 0);
        executeValid(baseline);

        struct BadRequest
        {
            const char* xml;
            mx::StringVec paths;
            const char* expectedSubstring;
        };
        std::vector<BadRequest> bad = {
            {XML_FIXTURE, mx::StringVec{}, "between 1 and 3"},
            {XML_FIXTURE, mx::StringVec{"m/in1", "m/in2", "m/in1"}, "Duplicate"},
            {XML_FIXTURE, mx::StringVec{"m/in1", "m/in2", "m/in1", "m/in2"}, "between 1 and 3"},
            {XML_FIXTURE, mx::StringVec{"no/such/path"}, "node/input"},
            {XML_CONNECTED_PARAM, mx::StringVec{"m/in1"}, "m/in1"},
            {XML_NONFLOAT_PARAM, mx::StringVec{"nz/in"}, "nz/in"},
            {XML_UNREACHABLE_PARAM, mx::StringVec{"orphan/in1"}, "orphan/in1"},
            {XML_UNSUPPORTED_NODE, mx::StringVec{"cl/in"}, "cl"},
            {XML_RECURSIVE_COMPOUND, mx::StringVec{"top/x"}, "Recursive"},
        };

        for (const auto& request : bad)
        {
            mx::DocumentPtr doc = makeDocument(request.xml);
            std::string message;
            bool threw = throwsException(
                [&]() {
                    mx::GlslSensitivityGenerator::generate(
                        "bad_request", doc->getOutput("root"), request.paths, context);
                },
                &message);
            CK(bag, threw);
            if (threw)
            {
                CK(bag, message.find(request.expectedSubstring) != std::string::npos);
                // The same context must still serve a valid request afterwards.
                mx::SensitivityResult recovered = validRequest();
                CK(bag, recovered.shader != nullptr);
                CK(bag, recovered.parameterUniforms.size() == 1);
                executeValid(recovered);
            }
        }

        TASK_CHECK(bag.failures == 0);
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << "CASE compat/failure_reuse exception: " << e.what() << "\n";
        TASK_CHECK(false);
        return 1;
    }
}

int case_compat_parameter_order()
{
    try
    {
        CheckBag bag;
        mx::DocumentPtr doc = makeDocument(XML_SWAP);
        mx::ShaderGeneratorPtr generator = mx::GlslShaderGenerator::create();
        mx::GenContext context(generator);
        addSourcePaths(context);
        mx::OutputPtr root = doc->getOutput("root");

        mx::SensitivityResult orderAB = mx::GlslSensitivityGenerator::generate(
            "order_ab", root, mx::StringVec{"mm/in1", "mm/in2"}, context);
        mx::SensitivityResult orderBA = mx::GlslSensitivityGenerator::generate(
            "order_ba", root, mx::StringVec{"mm/in2", "mm/in1"}, context);

        CK(bag, orderAB.parameterUniforms == mx::StringVec({"mm_in1", "mm_in2"}));
        CK(bag, orderBA.parameterUniforms == mx::StringVec({"mm_in2", "mm_in1"}));

        GlslBridge bridgeAB(orderAB.shader->getStage(mx::Stage::PIXEL).getSourceCode());
        GlslBridge bridgeBA(orderBA.shader->getStage(mx::Stage::PIXEL).getSourceCode());

        // Defaults in the document are in1=2, in2=3.
        auto abDefault = bridgeAB.run({});
        auto baDefault = bridgeBA.run({});
        CK(bag, closeDoubles(abDefault[0], 6.0, 1e-9, 0.0));
        CK(bag, closeDoubles(abDefault[1], 3.0, 1e-9, 0.0)); // d/d in1 = in2
        CK(bag, closeDoubles(abDefault[2], 2.0, 1e-9, 0.0)); // d/d in2 = in1
        CK(bag, closeDoubles(baDefault[0], 6.0, 1e-9, 0.0));
        CK(bag, closeDoubles(baDefault[1], 2.0, 1e-9, 0.0)); // first requested = in2 -> d/d in2 = in1
        CK(bag, closeDoubles(baDefault[2], 3.0, 1e-9, 0.0)); // second requested = in1 -> d/d in1 = in2

        // Explicit evaluation point in1=5, in2=7 through the real bindings.
        std::map<std::string, double> point = {{"mm_in1", 5.0}, {"mm_in2", 7.0}};
        auto abPoint = bridgeAB.run(point);
        auto baPoint = bridgeBA.run(point);
        CK(bag, closeDoubles(abPoint[0], 35.0, 1e-9, 0.0));
        CK(bag, closeDoubles(abPoint[1], 7.0, 1e-9, 0.0));
        CK(bag, closeDoubles(abPoint[2], 5.0, 1e-9, 0.0));
        CK(bag, closeDoubles(baPoint[0], 35.0, 1e-9, 0.0));
        CK(bag, closeDoubles(baPoint[1], 5.0, 1e-9, 0.0));
        CK(bag, closeDoubles(baPoint[2], 7.0, 1e-9, 0.0));

        TASK_CHECK(bag.failures == 0);
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << "CASE compat/parameter_order exception: " << e.what() << "\n";
        TASK_CHECK(false);
        return 1;
    }
}

int case_compat_document_unchanged()
{
    try
    {
        CheckBag bag;
        mx::DocumentPtr doc = makeDocument(XML_NESTED_COMPOUND);
        std::string before = mx::writeToXmlString(doc);

        mx::ShaderGeneratorPtr generator = mx::GlslShaderGenerator::create();
        mx::GenContext context(generator);
        addSourcePaths(context);
        mx::OutputPtr root = doc->getOutput("root");

        mx::SensitivityResult result = mx::GlslSensitivityGenerator::generate(
            "doc_check", root, mx::StringVec{"t1/a", "t1/b"}, context);
        CK(bag, result.shader != nullptr);
        GlslBridge bridge(result.shader->getStage(mx::Stage::PIXEL).getSourceCode());
        auto out = bridge.run({});
        CK(bag, finite4(out));

        // Ordinary generation on the same document/context must also work and
        // must not mutate the document.
        mx::ShaderPtr normal = generator->generate("doc_check_normal", root, context);
        CK(bag, normal != nullptr);
        CK(bag, normal->getStage(mx::Stage::PIXEL).getSourceCode().find("void main()") !=
                   std::string::npos);

        std::string after = mx::writeToXmlString(doc);
        CK(bag, before == after);

        TASK_CHECK(bag.failures == 0);
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << "CASE compat/document_unchanged exception: " << e.what() << "\n";
        TASK_CHECK(false);
        return 1;
    }
}

int case_compat_normal_generation()
{
    try
    {
        CheckBag bag;
        struct DocCheck { const char* xml; const char* marker; };
        std::vector<DocCheck> docs = {
            {XML_MIX, "void main()"},
            {XML_DIAMOND, "void main()"},
            {XML_BROADCAST, "void main()"},
            {XML_IFGREATER, "void main()"},
            {XML_SINGLE, "void main()"},
            {XML_PAIR_COMPOUND, "void NG_pair("},
            {XML_NESTED_COMPOUND, "void NG_outer("},
            {XML_THREE_COMPOUNDS, "void NG_ca("},
            {XML_FIXTURE, "m_in1"},
        };

        for (const auto& check : docs)
        {
            mx::DocumentPtr doc = makeDocument(check.xml);
            mx::ShaderGeneratorPtr generator = mx::GlslShaderGenerator::create();
            mx::GenContext context(generator);
            addSourcePaths(context);
            mx::OutputPtr root = doc->getOutput("root");
            mx::ShaderPtr shader = generator->generate("normal_compat", root, context);
            CK(bag, shader != nullptr);
            const std::string& source = shader->getStage(mx::Stage::PIXEL).getSourceCode();
            CK(bag, source.find("void main()") != std::string::npos);
            CK(bag, source.find(check.marker) != std::string::npos);
            // The ordinary generator must keep its single pixel output block.
            CK(bag, shader->getStage(mx::Stage::PIXEL)
                           .getOutputBlock(mx::HW::PIXEL_OUTPUTS)
                           .size() == 1);
        }

        // Sensitivity generation followed by ordinary generation on one
        // context remains compatible.
        mx::DocumentPtr doc = makeDocument(XML_FIXTURE);
        mx::ShaderGeneratorPtr generator = mx::GlslShaderGenerator::create();
        mx::GenContext context(generator);
        addSourcePaths(context);
        mx::OutputPtr root = doc->getOutput("root");
        mx::SensitivityResult sensitivity = mx::GlslSensitivityGenerator::generate(
            "mixed_ctx", root, mx::StringVec{"m/in1"}, context);
        CK(bag, sensitivity.shader != nullptr);
        mx::ShaderPtr normal = generator->generate("mixed_ctx_normal", root, context);
        CK(bag, normal->getStage(mx::Stage::PIXEL).getSourceCode().find("m_in1") !=
                   std::string::npos);

        TASK_CHECK(bag.failures == 0);
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << "CASE compat/normal_generation exception: " << e.what() << "\n";
        TASK_CHECK(false);
        return 1;
    }
}

} // namespace sens_test

// ===========================================================================
// Task harness registration (no main here; task_support/driver.c provides it).
// ===========================================================================

const struct task_case task_cases[] = {
    {"adjoints", "mixed_chain", &sens_test::case_adj_mixed},
    {"adjoints", "shared_diamond_dual_edge", &sens_test::case_adj_diamond},
    {"adjoints", "vector_broadcast_reduce", &sens_test::case_adj_broadcast},
    {"adjoints", "ifgreater_both_sides", &sens_test::case_adj_ifgreater},
    {"adjoints", "single_parameter_zero_channels", &sens_test::case_adj_single},

    {"compounds", "double_output_compound_twice", &sens_test::case_compound_double_output_twice},
    {"compounds", "nested_two_levels_reuse_counts", &sens_test::case_compound_nested_reuse},
    {"compounds", "three_distinct_implementations", &sens_test::case_compound_three_implementations},

    {"compat", "failure_reuse_same_context", &sens_test::case_compat_failure_reuse},
    {"compat", "parameter_order_swap", &sens_test::case_compat_parameter_order},
    {"compat", "document_unchanged", &sens_test::case_compat_document_unchanged},
    {"compat", "normal_generation_compatible", &sens_test::case_compat_normal_generation},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
