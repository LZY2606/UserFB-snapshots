//
// Task sensitivity tests: adjoints, compounds, compat.
//
// This file is compiled together with task_support/driver.c (as C++).  It
// registers task_cases/task_case_count and uses TASK_CHECK; it deliberately
// defines no main().  The numerical GLSL executed below is the source text
// produced by MaterialXGenGlsl::GlslSensitivityGenerator (the mx_sensitivity
// entry point, the generated pullback functions and the production compound
// forward functions extracted from the same shader source).  A small
// hand-written GLSL-subset bridge interprets that text; no value is taken from
// an independent interpretation of the MaterialX graph.
//

#include "task_support/check.h"
#include "task_support/fixture.h"

#include <MaterialXGenGlsl/Sensitivity.h>
#include <MaterialXGenShader/Exception.h>
#include <MaterialXGenShader/ShaderStage.h>
#include <MaterialXGenShader/TypeDesc.h>
#include <MaterialXGenHw/HwConstants.h>
#include <MaterialXFormat/XmlIo.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <typeinfo>
#include <unordered_map>
#include <vector>

namespace {

// ---------------------------------------------------------------------------
// Minimal GLSL subset interpreter for the generated sensitivity source.
// ---------------------------------------------------------------------------

struct GVal
{
    int n = 1; // 1 = float/bool scalar, 3 = vec3, 4 = vec4
    std::array<double, 4> c{0.0, 0.0, 0.0, 0.0};
    bool isBool = false;

    static GVal scalar(double x, bool b = false)
    {
        GVal v;
        v.n = 1;
        v.c[0] = x;
        v.isBool = b;
        return v;
    }
    static GVal vec(int count, const double* values)
    {
        GVal v;
        v.n = count;
        for (int i = 0; i < count && i < 4; ++i)
        {
            v.c[i] = values[i];
        }
        return v;
    }
};

struct GParam
{
    std::string type;
    std::string name;
    bool out = false;
};

struct GFunc
{
    std::string name;
    std::vector<GParam> params;
    std::string body;
};

using Scope = std::unordered_map<std::string, GVal>;

bool isIdentStart(char ch) { return std::isalpha(static_cast<unsigned char>(ch)) != 0 || ch == '_'; }
bool isIdentChar(char ch) { return isIdentStart(ch) || std::isdigit(static_cast<unsigned char>(ch)) != 0; }
std::string trimText(const std::string& s)
{
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

size_t matchPair(const std::string& text, size_t openPos, char openCh, char closeCh)
{
    int depth = 0;
    for (size_t i = openPos; i < text.size(); ++i)
    {
        if (text[i] == openCh) ++depth;
        else if (text[i] == closeCh)
        {
            --depth;
            if (depth == 0) return i;
        }
    }
    return std::string::npos;
}

std::vector<std::string> splitTopLevel(const std::string& text, char separator)
{
    std::vector<std::string> parts;
    int depth = 0;
    size_t start = 0;
    for (size_t i = 0; i < text.size(); ++i)
    {
        char ch = text[i];
        if (ch == '(' || ch == '[' || ch == '{') ++depth;
        else if (ch == ')' || ch == ']' || ch == '}') --depth;
        else if (ch == separator && depth == 0)
        {
            parts.push_back(text.substr(start, i - start));
            start = i + 1;
        }
    }
    parts.push_back(text.substr(start));
    return parts;
}

std::vector<GParam> parseParameters(const std::string& paramText)
{
    std::vector<GParam> params;
    if (trimText(paramText).empty()) return params;
    for (const std::string& raw : splitTopLevel(paramText, ','))
    {
        std::string part = trimText(raw);
        if (part.empty()) continue;
        std::vector<std::string> tokens;
        std::string token;
        for (char ch : part)
        {
            if (std::isspace(static_cast<unsigned char>(ch)))
            {
                if (!token.empty()) { tokens.push_back(token); token.clear(); }
            }
            else token.push_back(ch);
        }
        if (!token.empty()) tokens.push_back(token);
        if (tokens.empty()) continue;
        GParam p;
        size_t idx = 0;
        if (tokens[idx] == "out" || tokens[idx] == "in" || tokens[idx] == "inout" || tokens[idx] == "const")
        {
            if (tokens[idx] == "out" || tokens[idx] == "inout") p.out = true;
            ++idx;
        }
        if (idx < tokens.size()) p.type = tokens[idx++];
        if (idx < tokens.size()) p.name = tokens[idx];
        else if (!tokens.empty()) p.name = tokens.back();
        params.push_back(p);
    }
    return params;
}

// Extracts every top-level function definition from GLSL source text.
std::vector<GFunc> parseFunctions(const std::string& text)
{
    std::vector<GFunc> functions;
    static const std::vector<std::string> returnTypes = {
        "void", "vec4", "vec3", "vec2", "float", "int", "bool", "mat4", "mat3"};
    size_t i = 0;
    while (i < text.size())
    {
        bool advanced = false;
        for (const std::string& type : returnTypes)
        {
            if (text.compare(i, type.size(), type) != 0) continue;
            char after = i + type.size() < text.size() ? text[i + type.size()] : ' ';
            if (isIdentChar(after)) continue;
            size_t j = i + type.size();
            while (j < text.size() && std::isspace(static_cast<unsigned char>(text[j]))) ++j;
            size_t nameStart = j;
            while (j < text.size() && isIdentChar(text[j])) ++j;
            std::string name = text.substr(nameStart, j - nameStart);
            while (j < text.size() && std::isspace(static_cast<unsigned char>(text[j]))) ++j;
            if (name.empty() || j >= text.size() || text[j] != '(') continue;
            size_t parenEnd = matchPair(text, j, '(', ')');
            if (parenEnd == std::string::npos) continue;
            size_t brace = text.find('{', parenEnd);
            if (brace == std::string::npos) continue;
            size_t braceEnd = matchPair(text, brace, '{', '}');
            if (braceEnd == std::string::npos) continue;
            GFunc f;
            f.name = name;
            f.params = parseParameters(text.substr(j + 1, parenEnd - j - 1));
            f.body = text.substr(brace + 1, braceEnd - brace - 1);
            functions.push_back(f);
            i = braceEnd + 1;
            advanced = true;
            break;
        }
        if (!advanced) ++i;
    }
    return functions;
}

class GlslExec
{
  public:
    GlslExec(const std::unordered_map<std::string, GFunc>& functions,
             std::unordered_map<std::string, GVal>& globals) :
        _functions(functions), _globals(globals)
    {
    }

    GVal runEntry(const std::string& entryName)
    {
        auto it = _functions.find(entryName);
        if (it == _functions.end()) throw std::runtime_error("bridge: missing entry function " + entryName);
        Scope scope;
        GVal result;
        bool hasReturn = false;
        executeBody(it->second, scope, result, hasReturn, nullptr);
        if (!hasReturn) throw std::runtime_error("bridge: entry " + entryName + " returned no value");
        return result;
    }

    GVal evalExpression(const std::string& expression, Scope& scope)
    {
        ExprParser parser(*this, expression, scope);
        return parser.parse();
    }

    GVal callUserFunction(const GFunc& function,
                          const std::vector<GVal>& argumentValues,
                          const std::vector<std::string>& argumentTexts,
                          Scope* callerScope)
    {
        Scope local;
        for (size_t i = 0; i < function.params.size(); ++i)
        {
            const GParam& param = function.params[i];
            GVal value;
            if (i < argumentValues.size()) value = argumentValues[i];
            local[param.name] = value;
        }
        GVal result;
        bool hasReturn = false;
        executeBody(function, local, result, hasReturn, callerScope);
        if (callerScope)
        {
            for (size_t i = 0; i < function.params.size() && i < argumentTexts.size(); ++i)
            {
                if (!function.params[i].out) continue;
                std::string argName = trimText(argumentTexts[i]);
                if (!argName.empty() && isIdentStart(argName[0]) &&
                    std::all_of(argName.begin(), argName.end(), [](char ch) { return isIdentChar(ch); }))
                {
                    auto it = local.find(function.params[i].name);
                    (*callerScope)[argName] = it != local.end() ? it->second : GVal{};
                }
            }
        }
        return hasReturn ? result : GVal::scalar(0.0);
    }

    GVal callBuiltin(const std::string& name, const std::vector<GVal>& args)
    {
        if (name == "vec3")
        {
            if (args.size() == 1)
            {
                double v = args[0].c[0];
                double values[3] = {v, v, v};
                return GVal::vec(3, values);
            }
            if (args.size() == 3)
            {
                double values[3] = {args[0].c[0], args[1].c[0], args[2].c[0]};
                return GVal::vec(3, values);
            }
            throw std::runtime_error("bridge: vec3 expects 1 or 3 args");
        }
        if (name == "vec4")
        {
            if (args.size() == 4)
            {
                double values[4] = {args[0].c[0], args[1].c[0], args[2].c[0], args[3].c[0]};
                return GVal::vec(4, values);
            }
            throw std::runtime_error("bridge: vec4 expects 4 args");
        }
        if (name == "sin" || name == "cos" || name == "mx_sin" || name == "mx_cos")
        {
            bool sine = (name == "sin" || name == "mx_sin");
            const GVal& a = args[0];
            GVal out;
            out.n = a.n;
            for (int i = 0; i < a.n && i < 4; ++i)
            {
                out.c[i] = sine ? std::sin(a.c[i]) : std::cos(a.c[i]);
            }
            return out;
        }
        if (name == "dot")
        {
            const GVal& a = args[0];
            const GVal& b = args[1];
            double sum = 0.0;
            for (int i = 0; i < 3; ++i) sum += a.c[i] * b.c[i];
            return GVal::scalar(sum);
        }
        if (name == "length")
        {
            const GVal& a = args[0];
            double sum = 0.0;
            for (int i = 0; i < a.n && i < 4; ++i) sum += a.c[i] * a.c[i];
            return GVal::scalar(std::sqrt(sum));
        }
        if (name == "normalize")
        {
            const GVal& a = args[0];
            double len = 0.0;
            for (int i = 0; i < a.n && i < 4; ++i) len += a.c[i] * a.c[i];
            len = std::sqrt(len);
            GVal out;
            out.n = a.n;
            for (int i = 0; i < a.n && i < 4; ++i) out.c[i] = a.c[i] / len;
            return out;
        }
        if (name == "mix")
        {
            const GVal& x = args[0];
            const GVal& y = args[1];
            const GVal& a = args[2];
            GVal out = binaryArithmetic('+', binaryArithmetic('-', y, x),
                                       binaryArithmetic('*', a, GVal::scalar(1.0)), true);
            // mix(x,y,a) = x + (y-x)*a
            GVal diff = binaryArithmetic('-', y, x);
            GVal scaled = binaryArithmetic('*', diff, a);
            return binaryArithmetic('+', x, scaled);
        }
        throw std::runtime_error("bridge: unknown builtin " + name);
    }

    GVal lookupVariable(const std::string& name, const Scope& scope) const
    {
        auto it = scope.find(name);
        if (it != scope.end()) return it->second;
        auto git = _globals.find(name);
        if (git != _globals.end()) return git->second;
        throw std::runtime_error("bridge: unknown variable '" + name + "'");
    }

    void assignVariable(const std::string& name, const GVal& value, Scope& scope)
    {
        if (scope.count(name) != 0) scope[name] = value;
        else if (_globals.count(name) != 0) _globals[name] = value;
        else scope[name] = value;
    }

    static GVal binaryArithmetic(char op, const GVal& a, const GVal& b, bool /*unused*/ = false)
    {
        int n = std::max(a.n, b.n);
        if (n > 4) n = 4;
        GVal out;
        out.n = n;
        for (int i = 0; i < n; ++i)
        {
            double av = a.n == 1 ? a.c[0] : a.c[i];
            double bv = b.n == 1 ? b.c[0] : b.c[i];
            switch (op)
            {
            case '+': out.c[i] = av + bv; break;
            case '-': out.c[i] = av - bv; break;
            case '*': out.c[i] = av * bv; break;
            case '/': out.c[i] = av / bv; break;
            default: throw std::runtime_error("bridge: bad arithmetic op");
            }
        }
        return out;
    }

    static GVal binaryComparison(const std::string& op, const GVal& a, const GVal& b)
    {
        double av = a.c[0];
        double bv = b.c[0];
        bool result = false;
        if (op == ">") result = av > bv;
        else if (op == "<") result = av < bv;
        else if (op == ">=") result = av >= bv;
        else if (op == "<=") result = av <= bv;
        else if (op == "==") result = av == bv;
        else if (op == "!=") result = av != bv;
        else throw std::runtime_error("bridge: bad comparison " + op);
        return GVal::scalar(result ? 1.0 : 0.0, true);
    }

  private:
    const std::unordered_map<std::string, GFunc>& _functions;
    std::unordered_map<std::string, GVal>& _globals;

    void executeBody(const GFunc& function, Scope& scope, GVal& returnValue,
                     bool& hasReturn, Scope* callerScope)
    {
        std::vector<std::string> statements;
        int parenDepth = 0;
        size_t start = 0;
        for (size_t i = 0; i < function.body.size(); ++i)
        {
            char ch = function.body[i];
            if (ch == '(' || ch == '[') ++parenDepth;
            else if (ch == ')' || ch == ']') --parenDepth;
            else if (ch == ';' && parenDepth == 0)
            {
                statements.push_back(function.body.substr(start, i - start));
                start = i + 1;
            }
        }
        statements.push_back(function.body.substr(start));

        for (const std::string& rawStatement : statements)
        {
            std::string statement = trimText(rawStatement);
            if (statement.empty()) continue;

            if (statement.size() >= 6 && statement.compare(0, 6, "return") == 0 &&
                (statement.size() == 6 || !isIdentChar(statement[6])))
            {
                std::string expression = trimText(statement.substr(6));
                returnValue = evalExpression(expression, scope);
                hasReturn = true;
                return;
            }

            if (parseDeclaration(statement, scope)) continue;

            Assignment assignment;
            if (findAssignment(statement, assignment))
            {
                GVal rhs = evalExpression(assignment.rhs, scope);
                if (assignment.compound)
                {
                    GVal current = lookupVariable(assignment.lhs, scope);
                    char op = assignment.op;
                    rhs = binaryArithmetic(op, current, rhs);
                }
                assignVariable(assignment.lhs, rhs, scope);
                continue;
            }

            // Plain expression statement (typically a user function call with
            // out parameters handled through the call machinery).
            evalExpression(statement, scope);
        }
    }

    struct Assignment
    {
        std::string lhs;
        std::string rhs;
        char op = '=';
        bool compound = false;
    };

    static bool findAssignment(const std::string& statement, Assignment& assignment)
    {
        int depth = 0;
        for (size_t i = 0; i < statement.size(); ++i)
        {
            char ch = statement[i];
            if (ch == '(' || ch == '[') ++depth;
            else if (ch == ')' || ch == ']') --depth;
            if (depth != 0) continue;
            if (ch == '=' && i > 0 &&
                (statement[i - 1] == '=' || statement[i - 1] == '!' ||
                 statement[i - 1] == '<' || statement[i - 1] == '>'))
            {
                continue;
            }
            if (ch == '+' && i + 1 < statement.size() && statement[i + 1] == '=')
            {
                assignment.lhs = trimText(statement.substr(0, i));
                assignment.rhs = statement.substr(i + 2);
                assignment.op = '+';
                assignment.compound = true;
                return true;
            }
            if (ch == '-' && i + 1 < statement.size() && statement[i + 1] == '=')
            {
                assignment.lhs = trimText(statement.substr(0, i));
                assignment.rhs = statement.substr(i + 2);
                assignment.op = '-';
                assignment.compound = true;
                return true;
            }
            if (ch == '*' && i + 1 < statement.size() && statement[i + 1] == '=')
            {
                assignment.lhs = trimText(statement.substr(0, i));
                assignment.rhs = statement.substr(i + 2);
                assignment.op = '*';
                assignment.compound = true;
                return true;
            }
            if (ch == '/' && i + 1 < statement.size() && statement[i + 1] == '=')
            {
                assignment.lhs = trimText(statement.substr(0, i));
                assignment.rhs = statement.substr(i + 2);
                assignment.op = '/';
                assignment.compound = true;
                return true;
            }
            if (ch == '=')
            {
                assignment.lhs = trimText(statement.substr(0, i));
                assignment.rhs = statement.substr(i + 1);
                assignment.op = '=';
                assignment.compound = false;
                return true;
            }
        }
        return false;
    }

    bool parseDeclaration(const std::string& statement, Scope& scope)
    {
        size_t i = 0;
        while (i < statement.size() && std::isspace(static_cast<unsigned char>(statement[i]))) ++i;
        if (statement.compare(i, 6, "const ") == 0) i += 6;
        static const std::vector<std::string> types = {"vec3", "vec4", "float", "int", "bool"};
        std::string type;
        for (const std::string& candidate : types)
        {
            if (statement.compare(i, candidate.size(), candidate) == 0)
            {
                char after = i + candidate.size() < statement.size() ? statement[i + candidate.size()] : ' ';
                if (!isIdentChar(after)) { type = candidate; i += candidate.size(); break; }
            }
        }
        if (type.empty()) return false;
        while (i < statement.size() && std::isspace(static_cast<unsigned char>(statement[i]))) ++i;
        size_t nameStart = i;
        while (i < statement.size() && isIdentChar(statement[i])) ++i;
        std::string name = statement.substr(nameStart, i - nameStart);
        if (name.empty()) return false;
        while (i < statement.size() && std::isspace(static_cast<unsigned char>(statement[i]))) ++i;
        GVal value;
        if (i < statement.size() && statement[i] == '=')
        {
            value = evalExpression(trimText(statement.substr(i + 1)), scope);
        }
        else if (type == "vec3")
        {
            double zeros[3] = {0, 0, 0};
            value = GVal::vec(3, zeros);
        }
        else if (type == "vec4")
        {
            double zeros[4] = {0, 0, 0, 0};
            value = GVal::vec(4, zeros);
        }
        else
        {
            value = GVal::scalar(0.0);
        }
        scope[name] = value;
        return true;
    }

    class ExprParser
    {
      public:
        ExprParser(GlslExec& owner, const std::string& expression, Scope& scope) :
            _owner(owner), _text(expression), _scope(scope)
        {
        }

        GVal parse() { return parseTernary(); }

      private:
        GlslExec& _owner;
        const std::string& _text;
        Scope& _scope;
        size_t _pos = 0;

        void skipSpaces()
        {
            while (_pos < _text.size() && std::isspace(static_cast<unsigned char>(_text[_pos]))) ++_pos;
        }

        char peekChar()
        {
            skipSpaces();
            return _pos < _text.size() ? _text[_pos] : '\0';
        }

        bool consume(char ch)
        {
            skipSpaces();
            if (_pos < _text.size() && _text[_pos] == ch) { ++_pos; return true; }
            return false;
        }

        std::string readIdentifier()
        {
            skipSpaces();
            size_t start = _pos;
            while (_pos < _text.size() && isIdentChar(_text[_pos])) ++_pos;
            return _text.substr(start, _pos - start);
        }

        double readNumber()
        {
            skipSpaces();
            char* end = nullptr;
            double value = std::strtod(_text.c_str() + _pos, &end);
            if (end == _text.c_str() + _pos) throw std::runtime_error("bridge: expected number");
            _pos = static_cast<size_t>(end - _text.c_str());
            return value;
        }

        GVal parseTernary()
        {
            GVal condition = parseComparison();
            skipSpaces();
            if (_pos < _text.size() && _text[_pos] == '?')
            {
                ++_pos;
                GVal thenValue = parseTernary();
                skipSpaces();
                if (_pos < _text.size() && _text[_pos] == ':') ++_pos;
                GVal elseValue = parseTernary();
                double flag = condition.isBool ? condition.c[0] : condition.c[0];
                return flag != 0.0 ? thenValue : elseValue;
            }
            return condition;
        }

        GVal parseComparison()
        {
            GVal left = parseAdditive();
            skipSpaces();
            size_t opStart = _pos;
            std::string op;
            if (_pos + 1 < _text.size())
            {
                std::string two = _text.substr(_pos, 2);
                if (two == "==" || two == "!=" || two == "<=" || two == ">=")
                {
                    op = two;
                    _pos += 2;
                }
            }
            if (op.empty() && _pos < _text.size() && (_text[_pos] == '<' || _text[_pos] == '>'))
            {
                op = std::string(1, _text[_pos]);
                ++_pos;
            }
            if (op.empty()) return left;
            GVal right = parseAdditive();
            (void)opStart;
            return GlslExec::binaryComparison(op, left, right);
        }

        GVal parseAdditive()
        {
            GVal left = parseMultiplicative();
            while (true)
            {
                skipSpaces();
                if (_pos >= _text.size()) break;
                char ch = _text[_pos];
                if (ch != '+' && ch != '-') break;
                ++_pos;
                GVal right = parseMultiplicative();
                left = GlslExec::binaryArithmetic(ch, left, right);
            }
            return left;
        }

        GVal parseMultiplicative()
        {
            GVal left = parseUnary();
            while (true)
            {
                skipSpaces();
                if (_pos >= _text.size()) break;
                char ch = _text[_pos];
                if (ch != '*' && ch != '/') break;
                ++_pos;
                GVal right = parseUnary();
                left = GlslExec::binaryArithmetic(ch, left, right);
            }
            return left;
        }

        GVal parseUnary()
        {
            skipSpaces();
            if (_pos < _text.size() && (_text[_pos] == '-' || _text[_pos] == '+'))
            {
                char op = _text[_pos++];
                GVal value = parseUnary();
                if (op == '-')
                {
                    for (int i = 0; i < value.n && i < 4; ++i) value.c[i] = -value.c[i];
                }
                return value;
            }
            return parsePostfix();
        }

        GVal parsePostfix()
        {
            GVal value = parsePrimary();
            while (true)
            {
                skipSpaces();
                if (_pos >= _text.size()) break;
                if (_text[_pos] == '.')
                {
                    ++_pos;
                    std::string component = readIdentifier();
                    int index = -1;
                    if (component == "x" || component == "r") index = 0;
                    else if (component == "y" || component == "g") index = 1;
                    else if (component == "z" || component == "b") index = 2;
                    else if (component == "w" || component == "a") index = 3;
                    if (index < 0) throw std::runtime_error("bridge: unsupported swizzle ." + component);
                    return GVal::scalar(value.c[index]);
                }
                if (_text[_pos] == '[')
                {
                    ++_pos;
                    GVal indexValue = parseTernary();
                    consume(']');
                    int index = static_cast<int>(indexValue.c[0]);
                    if (index < 0 || index >= value.n) throw std::runtime_error("bridge: bad vector index");
                    return GVal::scalar(value.c[index]);
                }
                break;
            }
            return value;
        }

        GVal parsePrimary()
        {
            skipSpaces();
            if (_pos >= _text.size()) throw std::runtime_error("bridge: unexpected end of expression");
            char ch = _text[_pos];
            if (ch == '(')
            {
                ++_pos;
                GVal value = parseTernary();
                consume(')');
                return value;
            }
            if (std::isdigit(static_cast<unsigned char>(ch)) || (ch == '.'))
            {
                return GVal::scalar(readNumber());
            }
            if (isIdentStart(ch))
            {
                std::string name = readIdentifier();
                skipSpaces();
                if (_pos < _text.size() && _text[_pos] == '(')
                {
                    ++_pos;
                    std::vector<std::string> argumentTexts;
                    std::vector<GVal> argumentValues;
                    skipSpaces();
                    if (!(_pos < _text.size() && _text[_pos] == ')'))
                    {
                        while (true)
                        {
                            size_t argStart = _pos;
                            GVal argument = parseTernary();
                            argumentValues.push_back(argument);
                            argumentTexts.push_back(_text.substr(argStart, _pos - argStart));
                            skipSpaces();
                            if (_pos < _text.size() && _text[_pos] == ',') { ++_pos; continue; }
                            break;
                        }
                    }
                    consume(')');
                    return _owner.evaluateCall(name, argumentValues, argumentTexts, _scope);
                }
                return _owner.lookupVariable(name, _scope);
            }
            throw std::runtime_error("bridge: cannot parse expression at '" + _text.substr(_pos) + "'");
        }
    };

    GVal evaluateCall(const std::string& name,
                      const std::vector<GVal>& argumentValues,
                      const std::vector<std::string>& argumentTexts,
                      Scope& callerScope)
    {
        auto functionIt = _functions.find(name);
        if (functionIt != _functions.end())
        {
            return callUserFunction(functionIt->second, argumentValues, argumentTexts, &callerScope);
        }
        return callBuiltin(name, argumentValues);
    }
};

// ---------------------------------------------------------------------------
// Document / shader harness
// ---------------------------------------------------------------------------

mx::DocumentPtr loadTaskDocument(const std::string& xml)
{
    auto library = mx::createDocument();
    mx::FileSearchPath paths;
    paths.append(mx::FilePath("."));
    mx::loadLibraries({"libraries"}, paths, library);

    auto document = mx::createDocument();
    mx::readFromXmlString(document, xml);
    document->setDataLibrary(library);

    std::string validationError;
    if (!document->validate(&validationError))
    {
        throw std::runtime_error("test document failed validation: " + validationError);
    }
    return document;
}

struct Bridge
{
    mx::SensitivityResult result;
    std::string source;
    std::string marker;
    std::vector<std::string> forwardNames;
    std::unordered_map<std::string, GFunc> functions;
    std::unordered_map<std::string, GVal> uniformDefaults;

    GVal evaluate(const std::map<std::string, double>& overrides) const
    {
        auto globals = uniformDefaults;
        for (const auto& entry : overrides)
        {
            globals[entry.first] = GVal::scalar(entry.second);
        }
        GlslExec executor(functions, globals);
        return executor.runEntry("mx_sensitivity");
    }
};

Bridge buildBridge(mx::DocumentPtr document, const mx::StringVec& paths,
                   mx::GenContext& context, const std::string& shaderName = "sensitivity_case")
{
    Bridge bridge;
    bridge.result = mx::GlslSensitivityGenerator::generate(
        shaderName, document->getOutput("root"), paths, context);
    bridge.source = bridge.result.shader->getStage(mx::Stage::PIXEL).getSourceCode();

    size_t markerBegin = bridge.source.find("@@MX_SENSITIVITY_BEGIN@@");
    size_t markerEnd = bridge.source.find("@@MX_SENSITIVITY_END@@");
    if (markerBegin == std::string::npos || markerEnd == std::string::npos)
    {
        throw std::runtime_error("generated pixel source is missing sensitivity markers");
    }
    bridge.marker = bridge.source.substr(markerBegin, markerEnd - markerBegin);

    for (const GFunc& function : parseFunctions(bridge.marker))
    {
        bridge.functions[function.name] = function;
    }

    size_t listMarker = bridge.source.find("MX_SENSITIVITY_FORWARD_COMPOUNDS");
    if (listMarker != std::string::npos)
    {
        size_t firstAt = bridge.source.find("@@", listMarker);
        size_t secondAt = firstAt != std::string::npos ? bridge.source.find("@@", firstAt + 2) : std::string::npos;
        if (secondAt != std::string::npos)
        {
            std::string list = bridge.source.substr(firstAt + 2, secondAt - firstAt - 2);
            std::string token;
            for (char ch : list)
            {
                if (std::isspace(static_cast<unsigned char>(ch)))
                {
                    if (!token.empty()) { bridge.forwardNames.push_back(token); token.clear(); }
                }
                else token.push_back(ch);
            }
            if (!token.empty()) bridge.forwardNames.push_back(token);
        }
    }

    std::vector<GFunc> allFunctions = parseFunctions(bridge.source);
    for (const GFunc& function : allFunctions)
    {
        if (std::find(bridge.forwardNames.begin(), bridge.forwardNames.end(), function.name) !=
            bridge.forwardNames.end() &&
            bridge.functions.count(function.name) == 0)
        {
            bridge.functions[function.name] = function;
        }
    }

    const mx::VariableBlock& uniforms =
        bridge.result.shader->getStage(mx::Stage::PIXEL).getUniformBlock(mx::HW::PUBLIC_UNIFORMS);
    for (size_t i = 0; i < uniforms.size(); ++i)
    {
        const mx::ShaderPort* port = uniforms[i];
        if (!port->getValue()) continue;
        std::string valueString = port->getValue()->getValueString();
        try
        {
            if (port->getType() == mx::Type::VECTOR3)
            {
                std::vector<std::string> components = splitTopLevel(valueString, ',');
                double values[3] = {0.0, 0.0, 0.0};
                for (size_t k = 0; k < 3 && k < components.size(); ++k)
                {
                    values[k] = std::stod(trimText(components[k]));
                }
                bridge.uniformDefaults[port->getVariable()] = GVal::vec(3, values);
            }
            else
            {
                bridge.uniformDefaults[port->getVariable()] = GVal::scalar(std::stod(valueString));
            }
        }
        catch (const std::exception&)
        {
            // Non-numeric uniforms are not referenced by the sensitivity entry.
        }
    }
    return bridge;
}

bool closeDouble(double actual, double expected, double tolerance)
{
    if (!std::isfinite(actual) || !std::isfinite(expected)) return false;
    double scale = 1.0 + std::fabs(expected);
    return std::fabs(actual - expected) <= tolerance * scale;
}

double centralDifferenceValue(const Bridge& bridge, const std::string& uniform,
                               double center, double step)
{
    GVal up = bridge.evaluate({{uniform, center + step}});
    GVal down = bridge.evaluate({{uniform, center - step}});
    return (up.c[0] - down.c[0]) / (2.0 * step);
}

// Runs the full independent analytic + two-step central-difference check suite
// for one case.  Uses task_check directly so every item is counted and any
// mismatch is reported with its expression.
bool verifyNumerics(const Bridge& bridge,
                    double expectedValue,
                    const std::array<double, 3>& expectedGradients,
                    const std::array<double, 3>& centers)
{
    bool ok = true;
    GVal center = bridge.evaluate({});

    ok &= task_check(center.n == 4, "mx_sensitivity returns vec4(value,g0,g1,g2)",
                     __FILE__, __LINE__);
    ok &= task_check(std::isfinite(center.c[0]), "value is finite", __FILE__, __LINE__);
    ok &= task_check(closeDouble(center.c[0], expectedValue, 1e-9),
                     "executed value matches independent analytic value", __FILE__, __LINE__);

    size_t parameterCount = bridge.result.parameterUniforms.size();
    for (size_t k = 0; k < 3; ++k)
    {
        double gradient = center.c[k + 1];
        ok &= task_check(std::isfinite(gradient), "gradient channel is finite",
                         __FILE__, __LINE__);
        ok &= task_check(closeDouble(gradient, expectedGradients[k], 1e-7),
                         "executed gradient matches independent analytic derivative",
                         __FILE__, __LINE__);

        if (k < parameterCount)
        {
            const std::string& uniform = bridge.result.parameterUniforms[k];
            double centerValue = centers[k];
            double fdLarge = centralDifferenceValue(bridge, uniform, centerValue, 1e-2);
            double fdSmall = centralDifferenceValue(bridge, uniform, centerValue, 1e-3);
            ok &= task_check(std::isfinite(fdLarge) && std::isfinite(fdSmall),
                             "central difference samples are finite", __FILE__, __LINE__);
            ok &= task_check(closeDouble(gradient, fdLarge, 2e-3),
                             "gradient matches central difference at h=1e-2", __FILE__, __LINE__);
            ok &= task_check(closeDouble(gradient, fdSmall, 2e-5),
                             "gradient matches central difference at h=1e-3", __FILE__, __LINE__);
        }
        else
        {
            ok &= task_check(gradient == 0.0, "missing gradient channel is zero",
                             __FILE__, __LINE__);
        }
    }
    return ok;
}

size_t countOccurrences(const std::string& text, const std::string& needle)
{
    size_t count = 0;
    size_t position = 0;
    while ((position = text.find(needle, position)) != std::string::npos)
    {
        ++count;
        position += needle.size();
    }
    return count;
}

mx::GenContext makeContext(mx::ShaderGeneratorPtr& generator)
{
    generator = mx::GlslShaderGenerator::create();
    mx::GenContext context(generator);
    sourcePaths(context);
    return context;
}

// ---------------------------------------------------------------------------
// Test documents
// ---------------------------------------------------------------------------

const char* DIAMOND_XML = R"(<materialx version="1.39">
  <multiply name="pnode" type="float">
    <input name="in1" type="float" value="3.0"/>
    <input name="in2" type="float" value="2.0"/>
  </multiply>
  <add name="branchA" type="float">
    <input name="in1" type="float" nodename="pnode"/>
    <input name="in2" type="float" value="1.0"/>
  </add>
  <multiply name="branchB" type="float">
    <input name="in1" type="float" nodename="pnode"/>
    <input name="in2" type="float" value="4.0"/>
  </multiply>
  <add name="merge" type="float">
    <input name="in1" type="float" nodename="branchA"/>
    <input name="in2" type="float" nodename="branchB"/>
  </add>
  <output name="root" type="float" nodename="merge"/>
</materialx>)";

const char* SAME_EDGE_XML = R"(<materialx version="1.39">
  <multiply name="src" type="float">
    <input name="in1" type="float" value="2.5"/>
    <input name="in2" type="float" value="3.0"/>
  </multiply>
  <multiply name="doubler" type="float">
    <input name="in1" type="float" nodename="src"/>
    <input name="in2" type="float" nodename="src"/>
  </multiply>
  <output name="root" type="float" nodename="doubler"/>
</materialx>)";

const char* BROADCAST_XML = R"(<materialx version="1.39">
  <constant name="cv" type="vector3">
    <input name="value" type="vector3" value="1.0, 2.0, 3.0"/>
  </constant>
  <combine3 name="cb" type="vector3">
    <input name="in1" type="float" value="1.0"/>
    <input name="in2" type="float" value="5.0"/>
    <input name="in3" type="float" value="6.0"/>
  </combine3>
  <multiply name="bm" type="vector3" nodedef="ND_multiply_vector3FA">
    <input name="in1" type="vector3" nodename="cv"/>
    <input name="in2" type="float" value="4.0"/>
  </multiply>
  <mix name="mx" type="vector3" nodedef="ND_mix_vector3">
    <input name="bg" type="vector3" nodename="bm"/>
    <input name="fg" type="vector3" nodename="cb"/>
    <input name="mix" type="float" value="0.25"/>
  </mix>
  <extract name="ex" type="float">
    <input name="in" type="vector3" nodename="mx"/>
    <input name="index" type="integer" value="0"/>
  </extract>
  <output name="root" type="float" nodename="ex"/>
</materialx>)";

const char* IFGT_FLOAT_XML = R"(<materialx version="1.39">
  <multiply name="px" type="float">
    <input name="in1" type="float" value="3.0"/>
    <input name="in2" type="float" value="2.0"/>
  </multiply>
  <add name="py" type="float">
    <input name="in1" type="float" value="7.0"/>
    <input name="in2" type="float" value="1.0"/>
  </add>
  <multiply name="pz" type="float">
    <input name="in1" type="float" value="2.0"/>
    <input name="in2" type="float" value="3.0"/>
  </multiply>
  <ifgreater name="igT" type="float">
    <input name="value1" type="float" value="5.0"/>
    <input name="value2" type="float" value="2.0"/>
    <input name="in1" type="float" nodename="px"/>
    <input name="in2" type="float" value="100.0"/>
  </ifgreater>
  <ifgreater name="igF" type="float">
    <input name="value1" type="float" value="1.0"/>
    <input name="value2" type="float" value="4.0"/>
    <input name="in1" type="float" value="100.0"/>
    <input name="in2" type="float" nodename="py"/>
  </ifgreater>
  <ifgreater name="igE" type="float">
    <input name="value1" type="float" value="3.0"/>
    <input name="value2" type="float" value="3.0"/>
    <input name="in1" type="float" value="200.0"/>
    <input name="in2" type="float" nodename="pz"/>
  </ifgreater>
  <add name="sum1" type="float">
    <input name="in1" type="float" nodename="igT"/>
    <input name="in2" type="float" nodename="igF"/>
  </add>
  <add name="rootadd" type="float">
    <input name="in1" type="float" nodename="sum1"/>
    <input name="in2" type="float" nodename="igE"/>
  </add>
  <output name="root" type="float" nodename="rootadd"/>
</materialx>)";

const char* IFGT_V3_XML = R"(<materialx version="1.39">
  <combine3 name="cb" type="vector3">
    <input name="in1" type="float" value="1.0"/>
    <input name="in2" type="float" value="2.0"/>
    <input name="in3" type="float" value="3.0"/>
  </combine3>
  <constant name="c1" type="vector3">
    <input name="value" type="vector3" value="10.0, 10.0, 10.0"/>
  </constant>
  <constant name="c2" type="vector3">
    <input name="value" type="vector3" value="4.0, 5.0, 6.0"/>
  </constant>
  <ifgreater name="igT" type="vector3">
    <input name="value1" type="float" value="6.0"/>
    <input name="value2" type="float" value="2.0"/>
    <input name="in1" type="vector3" nodename="cb"/>
    <input name="in2" type="vector3" nodename="c1"/>
  </ifgreater>
  <ifgreater name="igF" type="vector3">
    <input name="value1" type="float" value="1.0"/>
    <input name="value2" type="float" value="9.0"/>
    <input name="in1" type="vector3" nodename="c1"/>
    <input name="in2" type="vector3" nodename="c2"/>
  </ifgreater>
  <add name="vadd" type="vector3">
    <input name="in1" type="vector3" nodename="igT"/>
    <input name="in2" type="vector3" nodename="igF"/>
  </add>
  <dotproduct name="dp" type="float">
    <input name="in1" type="vector3" nodename="vadd"/>
    <input name="in2" type="vector3" value="1.0, 1.0, 1.0"/>
  </dotproduct>
  <output name="root" type="float" nodename="dp"/>
</materialx>)";

const char* TRIG_XML = R"(<materialx version="1.39">
  <sin name="sx" type="float">
    <input name="in" type="float" value="0.7"/>
  </sin>
  <cos name="cs" type="float">
    <input name="in" type="float" value="0.4"/>
  </cos>
  <divide name="dv" type="float">
    <input name="in1" type="float" value="5.0"/>
    <input name="in2" type="float" value="2.0"/>
  </divide>
  <add name="sumsc" type="float">
    <input name="in1" type="float" nodename="sx"/>
    <input name="in2" type="float" nodename="cs"/>
  </add>
  <add name="rootadd" type="float">
    <input name="in1" type="float" nodename="sumsc"/>
    <input name="in2" type="float" nodename="dv"/>
  </add>
  <output name="root" type="float" nodename="rootadd"/>
</materialx>)";

const char* SUBTRACT_XML = R"(<materialx version="1.39">
  <subtract name="sb" type="float">
    <input name="in1" type="float" value="10.0"/>
    <input name="in2" type="float" value="3.0"/>
  </subtract>
  <multiply name="sc" type="float">
    <input name="in1" type="float" nodename="sb"/>
    <input name="in2" type="float" value="2.0"/>
  </multiply>
  <subtract name="sd" type="float">
    <input name="in1" type="float" nodename="sc"/>
    <input name="in2" type="float" value="1.0"/>
  </subtract>
  <output name="root" type="float" nodename="sd"/>
</materialx>)";

const char* DUAL_TWO_XML = R"(<materialx version="1.39">
  <nodedef name="ND_dual" node="dual">
    <input name="a" type="float" value="1.0"/>
    <input name="b" type="float" value="2.0"/>
    <output name="o1" type="float"/>
    <output name="o2" type="vector3"/>
  </nodedef>
  <implementation name="IM_dual_genglsl" nodedef="ND_dual" target="genglsl" nodegraph="dualGraph"/>
  <nodegraph name="dualGraph">
    <multiply name="dm" type="float">
      <input name="in1" type="float" interfacename="a"/>
      <input name="in2" type="float" value="2.0"/>
    </multiply>
    <combine3 name="dcb" type="vector3">
      <input name="in1" type="float" nodename="dm"/>
      <input name="in2" type="float" interfacename="b"/>
      <input name="in3" type="float" value="7.0"/>
    </combine3>
    <output name="o1" type="float" nodename="dm"/>
    <output name="o2" type="vector3" nodename="dcb"/>
  </nodegraph>
  <node name="dA" type="multioutput" nodedef="ND_dual">
    <input name="a" type="float" value="3.0"/>
    <input name="b" type="float" value="4.0"/>
  </node>
  <node name="dB" type="multioutput" nodedef="ND_dual">
    <input name="a" type="float" value="5.0"/>
    <input name="b" type="float" value="6.0"/>
  </node>
  <dotproduct name="dotA" type="float">
    <input name="in1" type="vector3" nodename="dA" output="o2"/>
    <input name="in2" type="vector3" value="1.0, 1.0, 1.0"/>
  </dotproduct>
  <dotproduct name="dotB" type="float">
    <input name="in1" type="vector3" nodename="dB" output="o2"/>
    <input name="in2" type="vector3" value="1.0, 1.0, 1.0"/>
  </dotproduct>
  <add name="sumA" type="float">
    <input name="in1" type="float" nodename="dA" output="o1"/>
    <input name="in2" type="float" nodename="dotA"/>
  </add>
  <add name="sumB" type="float">
    <input name="in1" type="float" nodename="dB" output="o1"/>
    <input name="in2" type="float" nodename="dotB"/>
  </add>
  <add name="rootadd" type="float">
    <input name="in1" type="float" nodename="sumA"/>
    <input name="in2" type="float" nodename="sumB"/>
  </add>
  <output name="root" type="float" nodename="rootadd"/>
</materialx>)";

const char* NESTED_XML = R"(<materialx version="1.39">
  <nodedef name="ND_dual" node="dual">
    <input name="a" type="float" value="1.0"/>
    <input name="b" type="float" value="2.0"/>
    <output name="o1" type="float"/>
    <output name="o2" type="vector3"/>
  </nodedef>
  <implementation name="IM_dual_genglsl" nodedef="ND_dual" target="genglsl" nodegraph="dualGraph"/>
  <nodegraph name="dualGraph">
    <multiply name="dm" type="float">
      <input name="in1" type="float" interfacename="a"/>
      <input name="in2" type="float" value="2.0"/>
    </multiply>
    <combine3 name="dcb" type="vector3">
      <input name="in1" type="float" nodename="dm"/>
      <input name="in2" type="float" interfacename="b"/>
      <input name="in3" type="float" value="7.0"/>
    </combine3>
    <output name="o1" type="float" nodename="dm"/>
    <output name="o2" type="vector3" nodename="dcb"/>
  </nodegraph>
  <nodedef name="ND_outer" node="outer">
    <input name="oa" type="float" value="1.0"/>
    <input name="ob" type="float" value="2.0"/>
    <input name="oc" type="float" value="3.0"/>
    <output name="oroot" type="float"/>
  </nodedef>
  <implementation name="IM_outer_genglsl" nodedef="ND_outer" target="genglsl" nodegraph="outerGraph"/>
  <nodegraph name="outerGraph">
    <node name="q1" type="multioutput" nodedef="ND_dual">
      <input name="a" type="float" interfacename="oa"/>
      <input name="b" type="float" value="4.0"/>
    </node>
    <node name="q2" type="multioutput" nodedef="ND_dual">
      <input name="a" type="float" value="5.0"/>
      <input name="b" type="float" interfacename="oc"/>
    </node>
    <dotproduct name="d1" type="float">
      <input name="in1" type="vector3" nodename="q1" output="o2"/>
      <input name="in2" type="vector3" value="1.0, 1.0, 1.0"/>
    </dotproduct>
    <dotproduct name="d2" type="float">
      <input name="in1" type="vector3" nodename="q2" output="o2"/>
      <input name="in2" type="vector3" value="1.0, 1.0, 1.0"/>
    </dotproduct>
    <add name="s1" type="float">
      <input name="in1" type="float" nodename="q1" output="o1"/>
      <input name="in2" type="float" nodename="d1"/>
    </add>
    <add name="s2" type="float">
      <input name="in1" type="float" nodename="q2" output="o1"/>
      <input name="in2" type="float" nodename="d2"/>
    </add>
    <multiply name="ym" type="float">
      <input name="in1" type="float" interfacename="ob"/>
      <input name="in2" type="float" value="2.0"/>
    </multiply>
    <add name="t1" type="float">
      <input name="in1" type="float" nodename="s1"/>
      <input name="in2" type="float" nodename="s2"/>
    </add>
    <add name="or" type="float">
      <input name="in1" type="float" nodename="t1"/>
      <input name="in2" type="float" nodename="ym"/>
    </add>
    <output name="oroot" type="float" nodename="or"/>
  </nodegraph>
  <node name="o1" type="float" nodedef="ND_outer">
    <input name="oa" type="float" value="3.0"/>
    <input name="ob" type="float" value="6.0"/>
    <input name="oc" type="float" value="1.0"/>
  </node>
  <output name="root" type="float" nodename="o1"/>
</materialx>)";

const char* CONNECTED_PARAM_XML = R"(<materialx version="1.39">
  <constant name="c" type="float">
    <input name="value" type="float" value="1.0"/>
  </constant>
  <multiply name="m" type="float">
    <input name="in1" type="float" nodename="c"/>
    <input name="in2" type="float" value="2.0"/>
  </multiply>
  <output name="root" type="float" nodename="m"/>
</materialx>)";

const char* UNREACHABLE_XML = R"(<materialx version="1.39">
  <multiply name="m" type="float">
    <input name="in1" type="float" value="0.5"/>
    <input name="in2" type="float" value="2.0"/>
  </multiply>
  <multiply name="ghost" type="float">
    <input name="in1" type="float" value="9.0"/>
    <input name="in2" type="float" value="9.0"/>
  </multiply>
  <output name="root" type="float" nodename="m"/>
</materialx>)";

const char* UNSUPPORTED_XML = R"(<materialx version="1.39">
  <sqrt name="sq" type="float">
    <input name="in" type="float" value="1.5"/>
  </sqrt>
  <output name="root" type="float" nodename="sq"/>
</materialx>)";

const char* TWO_PARAM_XML = R"(<materialx version="1.39">
  <multiply name="m" type="float">
    <input name="in1" type="float" value="0.5"/>
    <input name="in2" type="float" value="2.0"/>
  </multiply>
  <output name="root" type="float" nodename="m"/>
</materialx>)";

// ---------------------------------------------------------------------------
// Cases
// ---------------------------------------------------------------------------

int case_adj_diamond()
{
    try
    {
        mx::ShaderGeneratorPtr generator;
        mx::GenContext context = makeContext(generator);
        mx::DocumentPtr doc = loadTaskDocument(DIAMOND_XML);
        Bridge bridge = buildBridge(doc, {"pnode/in1"}, context);
        TASK_CHECK(bridge.result.parameterUniforms == mx::StringVec{"pnode_in1"});
        TASK_CHECK(bridge.source.find("mx_sensitivity(") != std::string::npos);
        TASK_CHECK(verifyNumerics(bridge, 31.0, {10.0, 0.0, 0.0}, {3.0, 0.0, 0.0}));
        return 0;
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "case_adj_diamond exception: %s\n", e.what());
        return 1;
    }
}

int case_adj_same_edge()
{
    try
    {
        mx::ShaderGeneratorPtr generator;
        mx::GenContext context = makeContext(generator);
        mx::DocumentPtr doc = loadTaskDocument(SAME_EDGE_XML);
        Bridge bridge = buildBridge(doc, {"src/in1"}, context);
        TASK_CHECK(bridge.result.parameterUniforms == mx::StringVec{"src_in1"});
        TASK_CHECK(verifyNumerics(bridge, 56.25, {45.0, 0.0, 0.0}, {2.5, 0.0, 0.0}));
        return 0;
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "case_adj_same_edge exception: %s\n", e.what());
        return 1;
    }
}

int case_adj_broadcast()
{
    try
    {
        mx::ShaderGeneratorPtr generator;
        mx::GenContext context = makeContext(generator);
        mx::DocumentPtr doc = loadTaskDocument(BROADCAST_XML);
        Bridge bridge = buildBridge(doc, {"bm/in2", "cb/in1", "mx/mix"}, context);
        const mx::StringVec expectedBroadcastUniforms = {"bm_in2", "cb_in1", "mx_mix"};
        TASK_CHECK(bridge.result.parameterUniforms == expectedBroadcastUniforms);
        // r = k + (a - k) * t with k=4, a=1, t=0.25 -> 3.25
        // dr/dk = 1-t = 0.75; dr/da = t = 0.25; dr/dt = a-k = -3.
        TASK_CHECK(verifyNumerics(bridge, 3.25, {0.75, 0.25, -3.0}, {4.0, 1.0, 0.25}));
        return 0;
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "case_adj_broadcast exception: %s\n", e.what());
        return 1;
    }
}

int case_adj_ifgreater_float()
{
    try
    {
        mx::ShaderGeneratorPtr generator;
        mx::GenContext context = makeContext(generator);
        mx::DocumentPtr doc = loadTaskDocument(IFGT_FLOAT_XML);
        Bridge bridge = buildBridge(doc, {"px/in1", "py/in1", "pz/in1"}, context);
        const mx::StringVec expectedIfgtFloatUniforms = {"px_in1", "py_in1", "pz_in1"};
        TASK_CHECK(bridge.result.parameterUniforms == expectedIfgtFloatUniforms);
        // true side selects px = 2x (grad 2); false side selects py = y+1 (grad 1);
        // equality (3 > 3 false) follows the production routing to in2 = pz = 3z (grad 3).
        TASK_CHECK(verifyNumerics(bridge, 20.0, {2.0, 1.0, 3.0}, {3.0, 7.0, 2.0}));
        return 0;
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "case_adj_ifgreater_float exception: %s\n", e.what());
        return 1;
    }
}

int case_adj_ifgreater_vector3()
{
    try
    {
        mx::ShaderGeneratorPtr generator;
        mx::GenContext context = makeContext(generator);
        mx::DocumentPtr doc = loadTaskDocument(IFGT_V3_XML);
        Bridge bridge = buildBridge(doc, {"cb/in1", "cb/in2", "cb/in3"}, context);
        const mx::StringVec expectedIfgtV3Uniforms = {"cb_in1", "cb_in2", "cb_in3"};
        TASK_CHECK(bridge.result.parameterUniforms == expectedIfgtV3Uniforms);
        // (x,y,z) + (4,5,6) dot (1,1,1) = x+y+z+15 = 21; each gradient is 1.
        TASK_CHECK(verifyNumerics(bridge, 21.0, {1.0, 1.0, 1.0}, {1.0, 2.0, 3.0}));
        return 0;
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "case_adj_ifgreater_vector3 exception: %s\n", e.what());
        return 1;
    }
}

int case_adj_trig_math()
{
    try
    {
        mx::ShaderGeneratorPtr generator;
        mx::GenContext context = makeContext(generator);
        mx::DocumentPtr doc = loadTaskDocument(TRIG_XML);
        Bridge bridge = buildBridge(doc, {"sx/in", "cs/in", "dv/in1"}, context);
        const mx::StringVec expectedTrigUniforms = {"sx_in", "cs_in", "dv_in1"};
        TASK_CHECK(bridge.result.parameterUniforms == expectedTrigUniforms);
        double expectedValue = std::sin(0.7) + std::cos(0.4) + 5.0 / 2.0;
        std::array<double, 3> expectedGrad = {std::cos(0.7), -std::sin(0.4), 0.5};
        TASK_CHECK(verifyNumerics(bridge, expectedValue, expectedGrad, {0.7, 0.4, 5.0}));
        return 0;
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "case_adj_trig_math exception: %s\n", e.what());
        return 1;
    }
}

int case_adj_subtract_chain()
{
    try
    {
        mx::ShaderGeneratorPtr generator;
        mx::GenContext context = makeContext(generator);
        mx::DocumentPtr doc = loadTaskDocument(SUBTRACT_XML);
        Bridge bridge = buildBridge(doc, {"sb/in1", "sb/in2"}, context);
        const mx::StringVec expectedUniforms = {"sb_in1", "sb_in2"};
        TASK_CHECK(bridge.result.parameterUniforms == expectedUniforms);
        // r = ((a - b) * 2) - 1; at a=10,b=3 -> 13; dr/da = 2, dr/db = -2.
        TASK_CHECK(verifyNumerics(bridge, 13.0, {2.0, -2.0, 0.0}, {10.0, 3.0, 0.0}));
        return 0;
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "case_adj_subtract_chain exception: %s\n", e.what());
        return 1;
    }
}

int case_comp_dual_two_calls()
{
    try
    {
        mx::ShaderGeneratorPtr generator;
        mx::GenContext context = makeContext(generator);
        mx::DocumentPtr doc = loadTaskDocument(DUAL_TWO_XML);
        Bridge bridge = buildBridge(doc, {"dA/a", "dB/a", "dA/b"}, context);

        const mx::StringVec expectedDualUniforms = {"dA_a", "dB_a", "dA_b"};
        TASK_CHECK(bridge.result.parameterUniforms == expectedDualUniforms);
        TASK_CHECK(bridge.result.pullbackDefinitions == 1);
        TASK_CHECK(bridge.result.pullbackCalls == 2);
        TASK_CHECK(bridge.marker.find("void mx_pullback_dualGraph_0(") != std::string::npos);
        // One definition plus the two static root call sites.
        TASK_CHECK(countOccurrences(bridge.marker, "mx_pullback_dualGraph_0(") == 3);
        TASK_CHECK(bridge.source.find("void main()") != std::string::npos);
        TASK_CHECK(bridge.forwardNames.size() == 1 && bridge.forwardNames[0] == "dualGraph");

        // dA (a=3,b=4): o1=6, o2=(6,4,7), dot=17, sumA=23.
        // dB (a=5,b=6): o1=10, o2=(10,6,7), dot=23, sumB=33. root=56.
        // Both outputs of each call carry nonzero cotangents; dA/a contributes
        // through o1 (2) and o2/dot (2) => 4; dB/a => 4; dA/b => 1.
        TASK_CHECK(verifyNumerics(bridge, 56.0, {4.0, 4.0, 1.0}, {3.0, 5.0, 4.0}));
        return 0;
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "case_comp_dual_two_calls exception: %s\n", e.what());
        return 1;
    }
}

int case_comp_nested_reuse()
{
    try
    {
        mx::ShaderGeneratorPtr generator;
        mx::GenContext context = makeContext(generator);
        mx::DocumentPtr doc = loadTaskDocument(NESTED_XML);

        mx::GenOptions optionsBefore = context.getOptions();
        Bridge bridge = buildBridge(doc, {"o1/oa", "o1/ob", "o1/oc"}, context);
        TASK_CHECK(context.getOptions().shaderInterfaceType == optionsBefore.shaderInterfaceType);

        const mx::StringVec expectedNestedUniforms = {"o1_oa", "o1_ob", "o1_oc"};
        TASK_CHECK(bridge.result.parameterUniforms == expectedNestedUniforms);
        // Two distinct compound implementations: dualGraph and outerGraph.
        TASK_CHECK(bridge.result.pullbackDefinitions == 2);
        // Root has one outer call; the outer pullback body has two dual calls;
        // the dual pullback body has none. Total = 1 + 2 + 0 = 3.
        TASK_CHECK(bridge.result.pullbackCalls == 3);
        TASK_CHECK(bridge.marker.find("void mx_pullback_dualGraph_0(") != std::string::npos);
        TASK_CHECK(bridge.marker.find("void mx_pullback_outerGraph_1(") != std::string::npos);
        TASK_CHECK(countOccurrences(bridge.marker, "mx_pullback_dualGraph_0(") == 3); // def + 2 nested calls
        TASK_CHECK(countOccurrences(bridge.marker, "mx_pullback_outerGraph_1(") == 2); // def + root call
        TASK_CHECK(bridge.forwardNames.size() == 2);

        // Outer value 63; gradients oa=4 (through q1 both outputs), ob=2 (ym*2),
        // oc=1 (q2.b via o2.y).  Exercises two nesting layers and reuse of the
        // single dual pullback by q1 and q2 with independent per-call temps.
        TASK_CHECK(verifyNumerics(bridge, 63.0, {4.0, 2.0, 1.0}, {3.0, 6.0, 1.0}));
        return 0;
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "case_comp_nested_reuse exception: %s\n", e.what());
        return 1;
    }
}

bool expectShaderGenError(mx::DocumentPtr document, const mx::StringVec& paths,
                          mx::GenContext& context, const std::string& expectedFragment)
{
    try
    {
        (void)mx::GlslSensitivityGenerator::generate(
            "failure_probe", document->getOutput("root"), paths, context);
    }
    catch (const mx::ExceptionShaderGenError& e)
    {
        std::string message = e.what();
        if (!expectedFragment.empty() && message.find(expectedFragment) == std::string::npos)
        {
            std::fprintf(stderr, "expected error containing '%s' but got: %s\n",
                         expectedFragment.c_str(), message.c_str());
            return false;
        }
        return true;
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "expected ExceptionShaderGenError but got %s: %s\n",
                     typeid(e).name(), e.what());
        return false;
    }
    return false;
}

int case_compat_failure_reuse()
{
    try
    {
        mx::ShaderGeneratorPtr generator;
        mx::GenContext context = makeContext(generator);

        // Invalid node/input path.
        mx::DocumentPtr fixtureDoc = fixture();
        TASK_CHECK(expectShaderGenError(fixtureDoc, {"m/nope"}, context, "m/nope"));

        // Duplicate parameter path.
        TASK_CHECK(expectShaderGenError(fixtureDoc, {"m/in1", "m/in1"}, context, "duplicate"));

        // Too many parameters.
        TASK_CHECK(expectShaderGenError(fixtureDoc,
                                        {"m/in1", "m/in2", "m/in1", "m/in2"}, context,
                                        "1 to 3"));

        // Connected parameter input.
        mx::DocumentPtr connectedDoc = loadTaskDocument(CONNECTED_PARAM_XML);
        TASK_CHECK(expectShaderGenError(connectedDoc, {"m/in1"}, context, "connected"));

        // Reachable document but unreachable parameter node.
        mx::DocumentPtr unreachableDoc = loadTaskDocument(UNREACHABLE_XML);
        TASK_CHECK(expectShaderGenError(unreachableDoc, {"ghost/in1"}, context, "ghost/in1"));

        // Covered chain with an unsupported node (sqrt is not in the allowed set).
        mx::DocumentPtr unsupportedDoc = loadTaskDocument(UNSUPPORTED_XML);
        TASK_CHECK(expectShaderGenError(unsupportedDoc, {"sq/in"}, context, "sqrt"));

        // After all failures the same context still produces a valid request.
        Bridge bridge = buildBridge(fixtureDoc, {"m/in1"}, context, "reuse_after_failure");
        TASK_CHECK(bridge.result.shader != nullptr);
        TASK_CHECK(bridge.result.parameterUniforms == mx::StringVec{"m_in1"});
        TASK_CHECK(bridge.result.pullbackDefinitions == 0);
        TASK_CHECK(bridge.result.pullbackCalls == 0);
        GVal reused = bridge.evaluate({});
        TASK_CHECK(std::isfinite(reused.c[0]) && closeDouble(reused.c[0], 1.0, 1e-12));
        TASK_CHECK(closeDouble(reused.c[1], 2.0, 1e-12)); // d(m*in1=0.5)/d in1 = in2 = 2
        TASK_CHECK(reused.c[2] == 0.0 && reused.c[3] == 0.0);

        // Ordinary generation on the same context remains the production path
        // and is untouched by the sensitivity feature.
        mx::ShaderPtr normal = generator->generate(
            "ordinary_after_failures", fixtureDoc->getOutput("root"), context);
        const std::string& normalSource = normal->getStage(mx::Stage::PIXEL).getSourceCode();
        TASK_CHECK(normalSource.find("void main()") != std::string::npos);
        TASK_CHECK(normalSource.find("m_in1 * m_in2") != std::string::npos);
        TASK_CHECK(normalSource.find("mx_sensitivity") == std::string::npos);
        return 0;
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "case_compat_failure_reuse exception: %s\n", e.what());
        return 1;
    }
}

int case_compat_parameter_reorder()
{
    try
    {
        mx::ShaderGeneratorPtr generator;
        mx::GenContext context = makeContext(generator);
        mx::DocumentPtr doc = loadTaskDocument(TWO_PARAM_XML);

        Bridge first = buildBridge(doc, {"m/in1", "m/in2"}, context, "order_ab");
        const mx::StringVec expectedOrderAb = {"m_in1", "m_in2"};
        TASK_CHECK(first.result.parameterUniforms == expectedOrderAb);
        TASK_CHECK(verifyNumerics(first, 1.0, {2.0, 0.5, 0.0}, {0.5, 2.0, 0.0}));

        // Same document/context, swapped request order: binding names follow
        // request order and gradient channels follow the same order.
        Bridge second = buildBridge(doc, {"m/in2", "m/in1"}, context, "order_ba");
        const mx::StringVec expectedOrderBa = {"m_in2", "m_in1"};
        TASK_CHECK(second.result.parameterUniforms == expectedOrderBa);
        TASK_CHECK(verifyNumerics(second, 1.0, {0.5, 2.0, 0.0}, {2.0, 0.5, 0.0}));

        GVal swapped = second.evaluate({});
        TASK_CHECK(closeDouble(swapped.c[0], 1.0, 1e-12));
        TASK_CHECK(closeDouble(swapped.c[1], 0.5, 1e-12)); // d/d m_in2 = m_in1 = 0.5
        TASK_CHECK(closeDouble(swapped.c[2], 2.0, 1e-12)); // d/d m_in1 = m_in2 = 2.0
        return 0;
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "case_compat_parameter_reorder exception: %s\n", e.what());
        return 1;
    }
}

int case_compat_document_and_normal()
{
    try
    {
        mx::ShaderGeneratorPtr generator;
        mx::GenContext context = makeContext(generator);
        mx::DocumentPtr doc = loadTaskDocument(DUAL_TWO_XML);
        mx::OutputPtr root = doc->getOutput("root");

        std::string documentBefore = mx::writeToXmlString(doc);

        // Ordinary production generation before the sensitivity request.
        mx::ShaderPtr normalBefore = generator->generate("compat_normal_before", root, context);
        std::string normalSourceBefore =
            normalBefore->getStage(mx::Stage::PIXEL).getSourceCode();
        TASK_CHECK(normalSourceBefore.find("void main()") != std::string::npos);
        TASK_CHECK(normalSourceBefore.find("void dualGraph(") != std::string::npos);
        TASK_CHECK(normalSourceBefore.find("mx_sensitivity") == std::string::npos);

        Bridge bridge = buildBridge(doc, {"dA/a", "dB/a", "dA/b"}, context, "compat_doc");
        TASK_CHECK(bridge.result.shader != nullptr);

        // The document must be byte-for-byte unchanged by sensitivity generation.
        std::string documentAfter = mx::writeToXmlString(doc);
        TASK_CHECK(documentBefore == documentAfter);

        // Ordinary generation after sensitivity is identical to before and still
        // carries no sensitivity code.
        mx::ShaderPtr normalAfter = generator->generate("compat_normal_after", root, context);
        std::string normalSourceAfter =
            normalAfter->getStage(mx::Stage::PIXEL).getSourceCode();
        TASK_CHECK(normalSourceAfter == normalSourceBefore);
        TASK_CHECK(normalSourceAfter.find("mx_sensitivity") == std::string::npos);

        // The sensitivity shader keeps the production uniform block and output.
        const mx::VariableBlock& uniforms =
            bridge.result.shader->getStage(mx::Stage::PIXEL).getUniformBlock(mx::HW::PUBLIC_UNIFORMS);
        bool foundDAA = false;
        for (size_t i = 0; i < uniforms.size(); ++i)
        {
            if (uniforms[i]->getVariable() == "dA_a") foundDAA = true;
        }
        TASK_CHECK(foundDAA);
        const mx::VariableBlock& outputs =
            bridge.result.shader->getStage(mx::Stage::PIXEL).getOutputBlock(mx::HW::PIXEL_OUTPUTS);
        TASK_CHECK(outputs.size() == 1);
        return 0;
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "case_compat_document_and_normal exception: %s\n", e.what());
        return 1;
    }
}

} // namespace

// ---------------------------------------------------------------------------
// Registration (consumed by task_support/driver.c, compiled as C++).
// These definitions must live at global scope to match task_support/check.h.
// ---------------------------------------------------------------------------

const struct task_case task_cases[] = {
    {"adjoints", "diamond_shared", &case_adj_diamond},
    {"adjoints", "same_node_both_edges", &case_adj_same_edge},
    {"adjoints", "broadcast_reduction", &case_adj_broadcast},
    {"adjoints", "ifgreater_float_both_sides", &case_adj_ifgreater_float},
    {"adjoints", "ifgreater_vector3", &case_adj_ifgreater_vector3},
    {"adjoints", "trig_divide_math", &case_adj_trig_math},
    {"adjoints", "subtract_chain", &case_adj_subtract_chain},
    {"compounds", "dual_output_two_calls_reuse", &case_comp_dual_two_calls},
    {"compounds", "nested_two_layers_reuse_counts", &case_comp_nested_reuse},
    {"compat", "failure_then_context_reuse", &case_compat_failure_reuse},
    {"compat", "parameter_order_swap", &case_compat_parameter_reorder},
    {"compat", "document_unchanged_and_normal_generate", &case_compat_document_and_normal},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
