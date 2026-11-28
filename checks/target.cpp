#include "HLSLParser.h"
#include "GLSLGenerator.h"
#include "HLSLGenerator.h"
#include "task_support/check.h"

#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace M4;

namespace {

// ===========================================================================
// Front-end helpers
// ===========================================================================

bool ParseHLSL(const char* source, Allocator& allocator, HLSLTree& tree)
{
    HLSLParser parser(&allocator, "shape.hlsl", source, std::strlen(source));
    return parser.Parse(&tree);
}

bool ParseOK(const char* source)
{
    Allocator allocator;
    HLSLTree tree(&allocator);
    return ParseHLSL(source, allocator, tree);
}

std::string GenerateGLSL(const char* source, unsigned flags, bool& ok)
{
    ok = false;
    Allocator allocator;
    HLSLTree tree(&allocator);
    if (!ParseHLSL(source, allocator, tree))
        return std::string();
    GLSLGenerator::Options options;
    options.flags = flags;
    GLSLGenerator generator;
    if (!generator.Generate(&tree, GLSLGenerator::Target_FragmentShader,
                            GLSLGenerator::Version_140, "main", options))
        return std::string();
    ok = true;
    return std::string(generator.GetResult());
}

std::string GenerateHLSL(const char* source, bool& ok)
{
    ok = false;
    Allocator allocator;
    HLSLTree tree(&allocator);
    if (!ParseHLSL(source, allocator, tree))
        return std::string();
    HLSLGenerator generator;
    if (!generator.Generate(&tree, HLSLGenerator::Target_PixelShader, "main", false))
        return std::string();
    ok = true;
    return std::string(generator.GetResult());
}

// Extract the single "return <expr>;" expression emitted for the user main.
std::string ExtractReturnExpression(const std::string& glsl)
{
    const std::string marker = "return ";
    std::string::size_type pos = glsl.rfind(marker);
    if (pos == std::string::npos)
        return std::string();
    pos += marker.size();
    std::string::size_type end = glsl.find(';', pos);
    if (end == std::string::npos)
        return std::string();
    return glsl.substr(pos, end - pos);
}

// ===========================================================================
// Bounded execution adapter for the GLSL fragments we emit.
//
// It evaluates a single self-contained expression built only from floating
// literals and the constructs the rectangular-matrix lowering produces:
// vecN(...), matCxR(...), transpose(...), dot(...), indexing [k], the binary
// '+' and '*' operators and parentheses. Values follow GLSL semantics, with
// matrices stored column major (data[column][row]).
// ===========================================================================

struct Value
{
    enum Kind { Scalar, Vector, Matrix } kind;
    int rows;       // vector length, or matrix row count
    int cols;       // matrix column count (0 for scalar/vector)
    double data[16];

    Value() : kind(Scalar), rows(1), cols(0) { std::memset(data, 0, sizeof(data)); }

    double  scalarAt(int r) const { return data[r]; }
    double  matrixAt(int col, int row) const { return data[col * rows + row]; }
};

class GlslExprInterpreter
{
public:
    explicit GlslExprInterpreter(const std::string& text) : m_text(text), m_pos(0), m_error(false) {}

    bool Evaluate(Value& out)
    {
        SkipSpaces();
        if (!ParseExpression(out))
            return false;
        SkipSpaces();
        return !m_error && m_pos == m_text.size();
    }

    bool Failed() const { return m_error; }

private:
    const std::string& m_text;
    size_t m_pos;
    bool m_error;

    void Fail() { m_error = true; }

    void SkipSpaces()
    {
        while (m_pos < m_text.size() && std::isspace((unsigned char)m_text[m_pos]))
            ++m_pos;
    }

    bool Match(char c)
    {
        SkipSpaces();
        if (m_pos < m_text.size() && m_text[m_pos] == c) { ++m_pos; return true; }
        return false;
    }

    bool ParseWord(std::string& word)
    {
        SkipSpaces();
        size_t start = m_pos;
        while (m_pos < m_text.size() &&
               (std::isalnum((unsigned char)m_text[m_pos]) || m_text[m_pos] == '_'))
            ++m_pos;
        if (m_pos == start)
            return false;
        word = m_text.substr(start, m_pos - start);
        return true;
    }

    // expression := term (('+' | '-') term)*
    bool ParseExpression(Value& out)
    {
        if (!ParseTerm(out))
            return false;
        for (;;)
        {
            SkipSpaces();
            char op = 0;
            if (m_pos < m_text.size() && (m_text[m_pos] == '+' || m_text[m_pos] == '-'))
                op = m_text[m_pos];
            else
                return true;
            ++m_pos;
            Value rhs;
            if (!ParseTerm(rhs))
                return false;
            if (!ApplyAdd(out, rhs, op == '-'))
                return false;
        }
    }

    // term := factor ('*' factor)*
    bool ParseTerm(Value& out)
    {
        if (!ParseFactor(out))
            return false;
        for (;;)
        {
            SkipSpaces();
            if (m_pos >= m_text.size() || m_text[m_pos] != '*')
                return true;
            ++m_pos;
            Value rhs;
            if (!ParseFactor(rhs))
                return false;
            if (!ApplyMultiply(out, rhs))
                return false;
        }
    }

    // factor := number | call | name | '(' expression ')'  followed by any [k]
    bool ParseFactor(Value& out)
    {
        SkipSpaces();
        if (m_pos >= m_text.size()) { Fail(); return false; }

        if (m_text[m_pos] == '(')
        {
            ++m_pos;
            if (!ParseExpression(out))
                return false;
            if (!Match(')')) { Fail(); return false; }
        }
        else if (std::isdigit((unsigned char)m_text[m_pos]))
        {
            out = Value();
            out.kind = Value::Scalar;
            out.rows = 1;
            out.cols = 0;
            char* end = NULL;
            out.data[0] = std::strtod(m_text.c_str() + m_pos, &end);
            if (end == NULL) { Fail(); return false; }
            m_pos = end - m_text.c_str();
        }
        else
        {
            std::string word;
            if (!ParseWord(word)) { Fail(); return false; }
            SkipSpaces();
            if (m_pos < m_text.size() && m_text[m_pos] == '(')
            {
                if (!ParseCall(word, out))
                    return false;
            }
            else
            {
                // No free identifiers are expected in the self-contained fragments.
                Fail();
                return false;
            }
        }

        // Postfix indexing.
        while (Match('['))
        {
            Value index;
            if (!ParseExpression(index) || index.kind != Value::Scalar) { Fail(); return false; }
            if (!Match(']')) { Fail(); return false; }
            if (!ApplyIndex(out, (int)index.data[0]))
                return false;
        }
        return true;
    }

    bool ParseCall(const std::string& name, Value& out)
    {
        if (!Match('(')) { Fail(); return false; }
        std::vector<Value> args;
        SkipSpaces();
        if (m_pos < m_text.size() && m_text[m_pos] != ')')
        {
            for (;;)
            {
                Value arg;
                if (!ParseExpression(arg))
                    return false;
                args.push_back(arg);
                if (Match(','))
                    continue;
                break;
            }
        }
        if (!Match(')')) { Fail(); return false; }

        if (name == "transpose")
        {
            if (args.size() != 1 || args[0].kind != Value::Matrix) { Fail(); return false; }
            const Value& a = args[0];
            out.kind = Value::Matrix;
            out.rows = a.cols;
            out.cols = a.rows;
            for (int c = 0; c < out.cols; ++c)
                for (int r = 0; r < out.rows; ++r)
                    out.data[c * out.rows + r] = a.matrixAt(r, c);
            return true;
        }
        if (name == "dot")
        {
            if (args.size() != 2 || args[0].kind != Value::Vector || args[1].kind != Value::Vector ||
                args[0].rows != args[1].rows) { Fail(); return false; }
            out = Value();
            double sum = 0;
            for (int i = 0; i < args[0].rows; ++i)
                sum += args[0].data[i] * args[1].data[i];
            out.data[0] = sum;
            return true;
        }
        if (name.compare(0, 3, "vec") == 0)
        {
            int length = std::atoi(name.c_str() + 3);
            if (length < 2 || length > 4) { Fail(); return false; }
            out.kind = Value::Vector;
            out.rows = length;
            out.cols = 0;
            int idx = 0;
            for (size_t a = 0; a < args.size(); ++a)
            {
                if (args[a].kind == Value::Scalar)
                {
                    if (idx >= length) { Fail(); return false; }
                    out.data[idx++] = args[a].data[0];
                }
                else if (args[a].kind == Value::Vector)
                {
                    for (int i = 0; i < args[a].rows; ++i)
                    {
                        if (idx >= length) { Fail(); return false; }
                        out.data[idx++] = args[a].data[i];
                    }
                }
                else { Fail(); return false; }
            }
            if (idx != length) { Fail(); return false; }
            return true;
        }
        if (name.compare(0, 3, "mat") == 0)
        {
            int xpos = (int)name.find('x');
            if (xpos < 0) { Fail(); return false; }
            int cols = std::atoi(name.c_str() + 3);
            int rows = std::atoi(name.c_str() + xpos + 1);
            if (rows < 2 || rows > 4 || cols < 2 || cols > 4) { Fail(); return false; }
            out.kind = Value::Matrix;
            out.rows = rows;
            out.cols = cols;
            int idx = 0;
            const int total = rows * cols;
            for (size_t a = 0; a < args.size(); ++a)
            {
                if (args[a].kind == Value::Scalar)
                {
                    if (idx >= total) { Fail(); return false; }
                    out.data[idx++] = args[a].data[0];
                }
                else if (args[a].kind == Value::Vector)
                {
                    for (int i = 0; i < args[a].rows; ++i)
                    {
                        if (idx >= total) { Fail(); return false; }
                        out.data[idx++] = args[a].data[i];
                    }
                }
                else { Fail(); return false; }
            }
            if (idx != total) { Fail(); return false; }
            return true;
        }
        Fail();
        return false;
    }

    bool ApplyIndex(Value& value, int index)
    {
        if (value.kind == Value::Vector)
        {
            if (index < 0 || index >= value.rows) { Fail(); return false; }
            double v = value.data[index];
            value = Value();
            value.data[0] = v;
            return true;
        }
        if (value.kind == Value::Matrix)
        {
            if (index < 0 || index >= value.cols) { Fail(); return false; }
            Value result;
            result.kind = Value::Vector;
            result.rows = value.rows;
            for (int r = 0; r < value.rows; ++r)
                result.data[r] = value.matrixAt(index, r);
            value = result;
            return true;
        }
        Fail();
        return false;
    }

    bool ApplyAdd(Value& a, const Value& b, bool subtract)
    {
        if (a.kind != b.kind) { Fail(); return false; }
        if (a.kind == Value::Scalar)
        {
            a.data[0] = subtract ? a.data[0] - b.data[0] : a.data[0] + b.data[0];
            return true;
        }
        if (a.kind == Value::Vector)
        {
            if (a.rows != b.rows) { Fail(); return false; }
            for (int i = 0; i < a.rows; ++i)
                a.data[i] = subtract ? a.data[i] - b.data[i] : a.data[i] + b.data[i];
            return true;
        }
        if (a.rows != b.rows || a.cols != b.cols) { Fail(); return false; }
        for (int i = 0; i < a.rows * a.cols; ++i)
            a.data[i] = subtract ? a.data[i] - b.data[i] : a.data[i] + b.data[i];
        return true;
    }

    bool ApplyMultiply(Value& a, const Value& b)
    {
        // scalar broadcasts
        if (a.kind == Value::Scalar && b.kind == Value::Scalar)
        {
            a.data[0] *= b.data[0];
            return true;
        }
        if (a.kind == Value::Scalar)
        {
            Value result = b;
            int count = (b.kind == Value::Vector) ? b.rows : b.rows * b.cols;
            for (int i = 0; i < count; ++i)
                result.data[i] *= a.data[0];
            a = result;
            return true;
        }
        if (b.kind == Value::Scalar)
        {
            int count = (a.kind == Value::Vector) ? a.rows : a.rows * a.cols;
            for (int i = 0; i < count; ++i)
                a.data[i] *= b.data[0];
            return true;
        }

        // matrix * vector (GLSL): vector length = column count, result length = rows
        if (a.kind == Value::Matrix && b.kind == Value::Vector)
        {
            if (a.cols != b.rows) { Fail(); return false; }
            Value result;
            result.kind = Value::Vector;
            result.rows = a.rows;
            for (int r = 0; r < a.rows; ++r)
            {
                double sum = 0;
                for (int c = 0; c < a.cols; ++c)
                    sum += a.matrixAt(c, r) * b.data[c];
                result.data[r] = sum;
            }
            a = result;
            return true;
        }
        // vector * matrix (GLSL): vector length = rows, result length = cols
        if (a.kind == Value::Vector && b.kind == Value::Matrix)
        {
            if (a.rows != b.rows) { Fail(); return false; }
            Value result;
            result.kind = Value::Vector;
            result.rows = b.cols;
            for (int c = 0; c < b.cols; ++c)
            {
                double sum = 0;
                for (int r = 0; r < b.rows; ++r)
                    sum += a.data[r] * b.matrixAt(c, r);
                result.data[c] = sum;
            }
            a = result;
            return true;
        }
        // matrix * matrix (GLSL): a(rows x cols) * b(cols x bcols)
        if (a.kind == Value::Matrix && b.kind == Value::Matrix)
        {
            if (a.cols != b.rows) { Fail(); return false; }
            Value result;
            result.kind = Value::Matrix;
            result.rows = a.rows;
            result.cols = b.cols;
            for (int c = 0; c < result.cols; ++c)
                for (int r = 0; r < result.rows; ++r)
                {
                    double sum = 0;
                    for (int k = 0; k < a.cols; ++k)
                        sum += a.matrixAt(k, r) * b.matrixAt(c, k);
                    result.data[c * result.rows + r] = sum;
                }
            a = result;
            return true;
        }
        Fail();
        return false;
    }
};

bool EvaluateGlslExpr(const std::string& expr, Value& out)
{
    GlslExprInterpreter interpreter(expr);
    return interpreter.Evaluate(out) && !interpreter.Failed();
}

bool CloseEnough(double a, double b)
{
    return std::fabs(a - b) <= 1e-9 + 1e-6 * std::fabs(b);
}

} // namespace

// ===========================================================================
// AST inspection helpers (shape group)
// ===========================================================================

const HLSLFunction* FindParsedFunction(HLSLTree& tree, const char* name)
{
    return tree.FindFunction(name);
}

// Returns the first return expression in a function body.
HLSLExpression* FirstReturnExpression(const HLSLFunction* function)
{
    for (HLSLStatement* st = function->statement; st != NULL; st = st->nextStatement)
    {
        if (st->nodeType == HLSLNodeType_ReturnStatement)
            return static_cast<HLSLReturnStatement*>(st)->expression;
    }
    return NULL;
}

// Finds a local/global declaration by name within the function or root.
const HLSLDeclaration* FindDeclaration(HLSLTree& tree, const char* name)
{
    return tree.FindGlobalDeclaration(name);
}

// Walks a function body and returns the first declaration with the given name.
const HLSLDeclaration* FindLocalDeclaration(const HLSLFunction* function, const char* name)
{
    struct V : HLSLTreeVisitor
    {
        const char* wanted;
        const HLSLDeclaration* found;
        V() : wanted(NULL), found(NULL) {}
        virtual void VisitDeclaration(HLSLDeclaration* node)
        {
            if (found == NULL && node->name && std::strcmp(node->name, wanted) == 0)
                found = node;
            HLSLTreeVisitor::VisitDeclaration(node);
        }
    } v;
    v.wanted = name;
    v.VisitStatements(function->statement);
    return v.found;
}

// Returns the first function-call expression with the given intrinsic name.
const HLSLFunctionCall* FindCall(const HLSLFunction* function, const char* name)
{
    struct V : HLSLTreeVisitor
    {
        const char* wanted;
        const HLSLFunctionCall* found;
        V() : wanted(NULL), found(NULL) {}
        virtual void VisitFunctionCall(HLSLFunctionCall* node)
        {
            if (found == NULL && node->function && std::strcmp(node->function->name, wanted) == 0)
                found = node;
            HLSLTreeVisitor::VisitFunctionCall(node);
        }
    } v;
    v.wanted = name;
    v.VisitStatements(function->statement);
    return v.found;
}

// Returns the first array-access expression (matrix row read) in the function.
const HLSLArrayAccess* FirstArrayAccess(const HLSLFunction* function)
{
    struct V : HLSLTreeVisitor
    {
        const HLSLArrayAccess* found;
        V() : found(NULL) {}
        virtual void VisitArrayAccess(HLSLArrayAccess* node)
        {
            if (found == NULL) found = node;
            HLSLTreeVisitor::VisitArrayAccess(node);
        }
    } v;
    v.VisitStatements(function->statement);
    return v.found;
}

// First constructor expression of a given matrix base type.
const HLSLConstructorExpression* FindConstructor(const HLSLFunction* function, HLSLBaseType baseType)
{
    struct V : HLSLTreeVisitor
    {
        HLSLBaseType wanted;
        const HLSLConstructorExpression* found;
        V() : wanted(HLSLBaseType_Unknown), found(NULL) {}
        virtual void VisitConstructorExpression(HLSLConstructorExpression* node)
        {
            if (found == NULL && node->type.baseType == wanted)
                found = node;
            HLSLTreeVisitor::VisitConstructorExpression(node);
        }
    } v;
    v.wanted = baseType;
    v.VisitStatements(function->statement);
    return v.found;
}

// ===========================================================================
// shape group: result types in the real AST and rejection of illegal calls
// ===========================================================================

int shape_local_and_row()
{
    const char* src =
        "void test(float2 uv:TEXCOORD0) {\n"
        "  float2x3 m = float2x3(1,2,3,4,5,6);\n"
        "  float3 row = m[0];\n"
        "}\n"
        "float4 main(float2 uv:TEXCOORD0):COLOR0 { return float4(0,0,0,1); }\n";
    Allocator allocator; HLSLTree tree(&allocator);
    TASK_CHECK(ParseHLSL(src, allocator, tree));
    const HLSLFunction* fn = FindParsedFunction(tree, "test");
    TASK_CHECK(fn != NULL);
    const HLSLDeclaration* m = FindLocalDeclaration(fn, "m");
    TASK_CHECK(m != NULL && m->type.baseType == HLSLBaseType_Float2x3);
    const HLSLArrayAccess* access = FirstArrayAccess(fn);
    TASK_CHECK(access != NULL && access->expressionType.baseType == HLSLBaseType_Float3);
    return 0;
}

int shape_array_element()
{
    const char* src =
        "void test() {\n"
        "  float3x4 arr[2];\n"
        "  float3x4 v = arr[1];\n"
        "}\n"
        "float4 main(float2 uv:TEXCOORD0):COLOR0 { return float4(0,0,0,1); }\n";
    Allocator allocator; HLSLTree tree(&allocator);
    TASK_CHECK(ParseHLSL(src, allocator, tree));
    const HLSLFunction* fn = FindParsedFunction(tree, "test");
    TASK_CHECK(fn != NULL);
    const HLSLArrayAccess* access = FirstArrayAccess(fn);
    TASK_CHECK(access != NULL && access->expressionType.baseType == HLSLBaseType_Float3x4);
    TASK_CHECK(!access->array->expressionType.array ? false : true);
    return 0;
}

int shape_struct_field()
{
    const char* src =
        "struct S { float2x4 m; float3x2 n; };\n"
        "float4 main(float2 uv:TEXCOORD0):COLOR0 { return float4(0,0,0,1); }\n";
    Allocator allocator; HLSLTree tree(&allocator);
    TASK_CHECK(ParseHLSL(src, allocator, tree));
    const HLSLStruct* st = tree.FindGlobalStruct("S");
    TASK_CHECK(st != NULL && st->field != NULL);
    TASK_CHECK(st->field->type.baseType == HLSLBaseType_Float2x4);
    TASK_CHECK(st->field->nextField != NULL &&
               st->field->nextField->type.baseType == HLSLBaseType_Float3x2);
    return 0;
}

int shape_helper_signature()
{
    const char* src =
        "float2x3 helper(float3x2 inmat, float3 v) { return transpose(inmat); }\n"
        "float4 main(float2 uv:TEXCOORD0):COLOR0 { return float4(0,0,0,1); }\n";
    Allocator allocator; HLSLTree tree(&allocator);
    TASK_CHECK(ParseHLSL(src, allocator, tree));
    const HLSLFunction* fn = FindParsedFunction(tree, "helper");
    TASK_CHECK(fn != NULL);
    TASK_CHECK(fn->returnType.baseType == HLSLBaseType_Float2x3);
    TASK_CHECK(fn->argument != NULL && fn->argument->type.baseType == HLSLBaseType_Float3x2);
    TASK_CHECK(fn->argument->nextArgument != NULL &&
               fn->argument->nextArgument->type.baseType == HLSLBaseType_Float3);
    const HLSLFunctionCall* tp = FindCall(fn, "transpose");
    TASK_CHECK(tp != NULL && tp->expressionType.baseType == HLSLBaseType_Float2x3);
    return 0;
}

int shape_mul_results()
{
    const char* src =
        "void test() {\n"
        "  float2 r1 = mul(float2x3(1,2,3,4,5,6), float3(1,2,3));\n"
        "  float2 r2 = mul(float3(1,2,3), float3x2(1,2,3,4,5,6));\n"
        "  float2x4 r3 = mul(float2x3(1,2,3,4,5,6), float3x4(1,2,3,4,5,6,7,8,9,10,11,12));\n"
        "}\n"
        "float4 main(float2 uv:TEXCOORD0):COLOR0 { return float4(0,0,0,1); }\n";
    Allocator allocator; HLSLTree tree(&allocator);
    TASK_CHECK(ParseHLSL(src, allocator, tree));
    const HLSLFunction* fn = FindParsedFunction(tree, "test");
    TASK_CHECK(fn != NULL);
    const HLSLDeclaration* r1 = FindLocalDeclaration(fn, "r1");
    const HLSLDeclaration* r2 = FindLocalDeclaration(fn, "r2");
    const HLSLDeclaration* r3 = FindLocalDeclaration(fn, "r3");
    TASK_CHECK(r1 && r1->type.baseType == HLSLBaseType_Float2);
    TASK_CHECK(r2 && r2->type.baseType == HLSLBaseType_Float2);
    TASK_CHECK(r3 && r3->type.baseType == HLSLBaseType_Float2x4);
    return 0;
}

int shape_transpose()
{
    const char* src =
        "void test() {\n"
        "  float3x2 t = transpose(float2x3(1,2,3,4,5,6));\n"
        "  float4x2 t2 = transpose(float2x4(1,2,3,4,5,6,7,8));\n"
        "}\n"
        "float4 main(float2 uv:TEXCOORD0):COLOR0 { return float4(0,0,0,1); }\n";
    Allocator allocator; HLSLTree tree(&allocator);
    TASK_CHECK(ParseHLSL(src, allocator, tree));
    const HLSLFunction* fn = FindParsedFunction(tree, "test");
    TASK_CHECK(fn != NULL);
    const HLSLDeclaration* t = FindLocalDeclaration(fn, "t");
    const HLSLDeclaration* t2 = FindLocalDeclaration(fn, "t2");
    TASK_CHECK(t && t->type.baseType == HLSLBaseType_Float3x2);
    TASK_CHECK(t2 && t2->type.baseType == HLSLBaseType_Float4x2);
    return 0;
}

int shape_constructor_type()
{
    const char* src =
        "void test() {\n"
        "  float3x4 m = float3x4(float3(1,2,3), float3(4,5,6), float3(7,8,9), float3(10,11,12));\n"
        "}\n"
        "float4 main(float2 uv:TEXCOORD0):COLOR0 { return float4(0,0,0,1); }\n";
    Allocator allocator; HLSLTree tree(&allocator);
    TASK_CHECK(ParseHLSL(src, allocator, tree));
    const HLSLFunction* fn = FindParsedFunction(tree, "test");
    const HLSLConstructorExpression* ctor = FindConstructor(fn, HLSLBaseType_Float3x4);
    TASK_CHECK(ctor != NULL && ctor->expressionType.baseType == HLSLBaseType_Float3x4);
    return 0;
}

int shape_illegal_mul_length()
{
    // float2x3 * float2: inner dimensions 3 vs 2 do not match; must fail.
    const char* src =
        "float4 main(float2 uv:TEXCOORD0):COLOR0 {\n"
        "  float2 bad = mul(float2x3(1,2,3,4,5,6), float2(1,2));\n"
        "  return float4(bad, 0, 1);\n"
        "}\n";
    TASK_CHECK(!ParseOK(src));
    return 0;
}

int shape_illegal_constructor_count()
{
    const char* tooFew =
        "float4 main(float2 uv:TEXCOORD0):COLOR0 {\n"
        "  float2x3 m = float2x3(1,2,3,4,5);\n"
        "  return float4(m[0], 1);\n"
        "}\n";
    const char* tooMany =
        "float4 main(float2 uv:TEXCOORD0):COLOR0 {\n"
        "  float2x3 m = float2x3(1,2,3,4,5,6,7);\n"
        "  return float4(m[0], 1);\n"
        "}\n";
    TASK_CHECK(!ParseOK(tooFew));
    TASK_CHECK(!ParseOK(tooMany));
    return 0;
}

int shape_illegal_row_index()
{
    const char* outOfRange =
        "float4 main(float2 uv:TEXCOORD0):COLOR0 {\n"
        "  float2x3 m = float2x3(1,2,3,4,5,6);\n"
        "  return float4(m[5], 1);\n"
        "}\n";
    const char* sideEffect =
        "float4 main(float2 uv:TEXCOORD0):COLOR0 {\n"
        "  float2x3 m = float2x3(1,2,3,4,5,6);\n"
        "  int i = 0;\n"
        "  return float4(m[i++], 1);\n"
        "}\n";
    const char* validDynamic =
        "float4 main(float2 uv:TEXCOORD0):COLOR0 {\n"
        "  float2x3 m = float2x3(1,2,3,4,5,6);\n"
        "  int i = 1;\n"
        "  return float4(m[i], 1);\n"
        "}\n";
    TASK_CHECK(!ParseOK(outOfRange));
    TASK_CHECK(!ParseOK(sideEffect));
    TASK_CHECK(ParseOK(validDynamic));
    return 0;
}

int shape_no_truncation_acceptance()
{
    // A long vector must not be truncated to satisfy a mismatched mul: float4 vs 3.
    const char* src =
        "float4 main(float2 uv:TEXCOORD0):COLOR0 {\n"
        "  float2 bad = mul(float2x3(1,2,3,4,5,6), float4(1,2,3,4));\n"
        "  return float4(bad, 0, 1);\n"
        "}\n";
    TASK_CHECK(!ParseOK(src));
    return 0;
}

// ===========================================================================
// algebra group: numeric construction, row read, transpose and chained
// multiplication, verified against reference math in both output paths.
// ===========================================================================

struct RefMat
{
    int rows, cols;
    double e[16]; // row major
    double at(int r, int c) const { return e[r * cols + c]; }
};

RefMat MakeRef(int rows, int cols, const double values[])
{
    RefMat m; m.rows = rows; m.cols = cols;
    for (int i = 0; i < rows * cols; ++i) m.e[i] = values[i];
    return m;
}

// Reference HLSL operations.
RefMat RefTranspose(const RefMat& m)
{
    RefMat t; t.rows = m.cols; t.cols = m.rows;
    for (int r = 0; r < m.rows; ++r)
        for (int c = 0; c < m.cols; ++c)
            t.e[c * t.cols + r] = m.at(r, c);
    return t;
}

RefMat RefMulMM(const RefMat& a, const RefMat& b)
{
    RefMat r; r.rows = a.rows; r.cols = b.cols;
    for (int i = 0; i < r.rows; ++i)
        for (int j = 0; j < r.cols; ++j)
        {
            double s = 0;
            for (int k = 0; k < a.cols; ++k) s += a.at(i, k) * b.at(k, j);
            r.e[i * r.cols + j] = s;
        }
    return r;
}

void RefMulMV(const RefMat& a, const double v[], double out[])
{
    for (int r = 0; r < a.rows; ++r)
    {
        double s = 0;
        for (int c = 0; c < a.cols; ++c) s += a.at(r, c) * v[c];
        out[r] = s;
    }
}

void RefMulVM(const double v[], const RefMat& a, double out[])
{
    for (int c = 0; c < a.cols; ++c)
    {
        double s = 0;
        for (int r = 0; r < a.rows; ++r) s += v[r] * a.at(r, c);
        out[c] = s;
    }
}

// Builds a self-contained fragment shader whose return expression is expr.
std::string AlgebraShader(const std::string& expr)
{
    return std::string("float4 main(float2 uv:TEXCOORD0):COLOR0 { return ") + expr + "; }\n";
}

bool CheckExprBothPaths(const std::string& hlslExpr, const double expected[], int count)
{
    const std::string shader = AlgebraShader(hlslExpr);
    bool okNormal = false, okLower = false;
    const std::string normal = GenerateGLSL(shader.c_str(), 0, okNormal);
    const std::string lower = GenerateGLSL(shader.c_str(), GLSLGenerator::Flag_LowerMatrixMultiplication, okLower);
    if (!okNormal || !okLower)
        return false;

    const std::string en = ExtractReturnExpression(normal);
    const std::string el = ExtractReturnExpression(lower);
    if (en.empty() || el.empty())
        return false;

    Value vn, vl;
    if (!EvaluateGlslExpr(en, vn) || !EvaluateGlslExpr(el, vl))
        return false;
    if (vn.kind != Value::Vector || vn.rows < count || vl.kind != Value::Vector || vl.rows < count)
        return false;

    for (int i = 0; i < count; ++i)
    {
        if (!CloseEnough(vn.data[i], expected[i])) return false;
        if (!CloseEnough(vl.data[i], expected[i])) return false;
        // Both output paths must agree bit-for-bit numerically.
        if (vn.data[i] != vl.data[i]) return false;
    }
    return true;
}

int algebra_constructor_and_row()
{
    // float2x3 with distinct values, read both rows.
    const double vals[6] = {1, 2, 3, 4, 5, 6};
    RefMat m = MakeRef(2, 3, vals);
    // Return both rows packed into a float4 (m[0], m[1] truncated to first comp
    // would lose data), so instead return float4(m[0], m[1][0]).
    std::string expr =
        "float4(float2x3(1.0,2.0,3.0,4.0,5.0,6.0)[0], float2x3(1.0,2.0,3.0,4.0,5.0,6.0)[1][0])";
    double expected[4] = { m.at(0,0), m.at(0,1), m.at(0,2), m.at(1,0) };
    TASK_CHECK(CheckExprBothPaths(expr, expected, 4));
    return 0;
}

int algebra_row_full_vectors()
{
    // Return the two length-3 rows via two independent checks packed as vec3.
    const double vals[6] = {1.5, 2.5, 3.5, 4.5, 5.5, 6.5};
    RefMat m = MakeRef(2, 3, vals);
    std::string row0 = "float2x3(1.5,2.5,3.5,4.5,5.5,6.5)[0]";
    std::string row1 = "float2x3(1.5,2.5,3.5,4.5,5.5,6.5)[1]";
    TASK_CHECK(CheckExprBothPaths("float4(" + row0 + ", 1.0)",
                                  (const double[]){ m.at(0,0), m.at(0,1), m.at(0,2), 1.0 }, 4));
    TASK_CHECK(CheckExprBothPaths("float4(" + row1 + ", 1.0)",
                                  (const double[]){ m.at(1,0), m.at(1,1), m.at(1,2), 1.0 }, 4));
    return 0;
}

int algebra_transpose_order()
{
    // transpose(float2x3) is float3x2; row 0 of the transpose is column 0 of m.
    const double vals[6] = {1, 2, 3, 4, 5, 6};
    RefMat m = MakeRef(2, 3, vals);
    RefMat t = RefTranspose(m);
    std::string expr = "float4(transpose(float2x3(1.0,2.0,3.0,4.0,5.0,6.0))[0], transpose(float2x3(1.0,2.0,3.0,4.0,5.0,6.0))[1])";
    // transpose[0] is length 2, transpose[1] is length 2 -> 4 components.
    double expected[4] = { t.at(0,0), t.at(0,1), t.at(1,0), t.at(1,1) };
    TASK_CHECK(CheckExprBothPaths(expr, expected, 4));
    return 0;
}

int algebra_mul_matrix_vector()
{
    const double vals[6] = {1, 2, 3, 4, 5, 6};
    RefMat m = MakeRef(2, 3, vals);
    const double v[3] = {7, 8, 9};
    double ref[2];
    RefMulMV(m, v, ref);
    std::string expr = "float4(mul(float2x3(1.0,2.0,3.0,4.0,5.0,6.0), float3(7.0,8.0,9.0)), 1.0, 1.0)";
    TASK_CHECK(CheckExprBothPaths(expr, (const double[]){ ref[0], ref[1], 1.0, 1.0 }, 4));
    return 0;
}

int algebra_mul_vector_matrix()
{
    const double vals[6] = {1, 2, 3, 4, 5, 6};
    RefMat m = MakeRef(3, 2, vals);
    const double v[3] = {7, 8, 9};
    double ref[2];
    RefMulVM(v, m, ref);
    std::string expr = "float4(mul(float3(7.0,8.0,9.0), float3x2(1.0,2.0,3.0,4.0,5.0,6.0)), 1.0, 1.0)";
    TASK_CHECK(CheckExprBothPaths(expr, (const double[]){ ref[0], ref[1], 1.0, 1.0 }, 4));
    return 0;
}

int algebra_mul_matrix_matrix()
{
    const double av[6] = {1, 2, 3, 4, 5, 6};          // 2x3
    const double bv[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12}; // 3x4
    RefMat a = MakeRef(2, 3, av);
    RefMat b = MakeRef(3, 4, bv);
    RefMat r = RefMulMM(a, b);                          // 2x4
    // Return row 0 (4 components).
    std::string expr = "mul(float2x3(1.0,2.0,3.0,4.0,5.0,6.0), float3x4(1.0,2.0,3.0,4.0,5.0,6.0,7.0,8.0,9.0,10.0,11.0,12.0))[0]";
    TASK_CHECK(CheckExprBothPaths(expr, (const double[]){ r.at(0,0), r.at(0,1), r.at(0,2), r.at(0,3) }, 4));
    // Row 1.
    std::string expr1 = "mul(float2x3(1.0,2.0,3.0,4.0,5.0,6.0), float3x4(1.0,2.0,3.0,4.0,5.0,6.0,7.0,8.0,9.0,10.0,11.0,12.0))[1]";
    TASK_CHECK(CheckExprBothPaths(expr1, (const double[]){ r.at(1,0), r.at(1,1), r.at(1,2), r.at(1,3) }, 4));
    return 0;
}

int algebra_chained_mul()
{
    // (float2x3 * float3x4) * float4 -> float2, exercises chained products.
    const double av[6] = {1, 0, 2, 0, 1, 1};           // 2x3
    const double bv[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12}; // 3x4
    RefMat a = MakeRef(2, 3, av);
    RefMat b = MakeRef(3, 4, bv);
    RefMat ab = RefMulMM(a, b);                         // 2x4
    const double v[4] = {2, 3, 4, 5};
    double ref[2];
    RefMulMV(ab, v, ref);
    std::string expr =
        "float4(mul(mul(float2x3(1.0,0.0,2.0,0.0,1.0,1.0), float3x4(1.0,2.0,3.0,4.0,5.0,6.0,7.0,8.0,9.0,10.0,11.0,12.0)), float4(2.0,3.0,4.0,5.0)), 1.0, 1.0)";
    TASK_CHECK(CheckExprBothPaths(expr, (const double[]){ ref[0], ref[1], 1.0, 1.0 }, 4));
    return 0;
}

int algebra_mixed_constructor_components()
{
    // Constructor built from vector + scalars, row order must be preserved.
    const double vals[6] = {1, 2, 3, 4, 5, 6};
    RefMat m = MakeRef(2, 3, vals);
    std::string expr = "float4(float2x3(float3(1.0,2.0,3.0), 4.0,5.0,6.0)[0], 1.0)";
    TASK_CHECK(CheckExprBothPaths(expr, (const double[]){ m.at(0,0), m.at(0,1), m.at(0,2), 1.0 }, 4));
    return 0;
}

// ===========================================================================
// compat group: legacy square/half shaders, HLSL round-trip, repeated gen
// ===========================================================================

int compat_legacy_square_shader()
{
    const char* src =
        "float4 main(float2 uv:TEXCOORD0):COLOR0 {\n"
        "  float3x3 m = float3x3(1,2,3,4,5,6,7,8,9);\n"
        "  return float4(mul(float3(1,2,3), m), 1);\n"
        "}\n";
    bool okNormal = false, okLower = false;
    std::string normal = GenerateGLSL(src, 0, okNormal);
    std::string lower = GenerateGLSL(src, GLSLGenerator::Flag_LowerMatrixMultiplication, okLower);
    TASK_CHECK(okNormal && okLower);
    TASK_CHECK(normal.find("mat3") != std::string::npos);
    TASK_CHECK(normal.find("void main") != std::string::npos);
    TASK_CHECK(lower.find("matrix_mul") != std::string::npos);
    return 0;
}

int compat_half_matrix()
{
    const char* src =
        "float4 main(float2 uv:TEXCOORD0):COLOR0 {\n"
        "  half4x3 m = half4x3(1,2,3,4,5,6,7,8,9,10,11,12);\n"
        "  return float4(mul(float4(1,2,3,4), m), 1);\n"
        "}\n";
    bool ok = false;
    std::string glsl = GenerateGLSL(src, 0, ok);
    TASK_CHECK(ok);
    TASK_CHECK(glsl.find("mat3x4") != std::string::npos);
    return 0;
}

int compat_hlsl_roundtrip_reparse()
{
    const char* src =
        "float4 main(float2 uv:TEXCOORD0):COLOR0 {\n"
        "  float2x3 m = float2x3(1,2,3,4,5,6);\n"
        "  float3x2 t = transpose(m);\n"
        "  float2 r = mul(m, float3(1,2,3));\n"
        "  return float4(r, t[0]);\n"
        "}\n";
    bool okWrite = false;
    std::string hlsl = GenerateHLSL(src, okWrite);
    TASK_CHECK(okWrite);
    TASK_CHECK(hlsl.find("float2x3") != std::string::npos);
    TASK_CHECK(hlsl.find("float3x2") != std::string::npos);
    // The HLSL generator emits a fixed engine texture/sampler preamble that this
    // parser does not model. The matrix round-trip lives in the user code, which
    // begins at the first #line marker; reparse just that portion.
    std::string::size_type linePos = hlsl.find("#line");
    TASK_CHECK(linePos != std::string::npos);
    std::string body = hlsl.substr(linePos);
    // The written-back HLSL must parse again and generate GLSL.
    bool okReparse = false;
    std::string glsl = GenerateGLSL(body.c_str(), 0, okReparse);
    TASK_CHECK(okReparse);
    TASK_CHECK(glsl.find("mat3x2") != std::string::npos);
    return 0;
}

int compat_repeated_generation_stable()
{
    const char* src =
        "float4 main(float2 uv:TEXCOORD0):COLOR0 {\n"
        "  float2x3 m = float2x3(1,2,3,4,5,6);\n"
        "  float3x2 t = transpose(m);\n"
        "  return float4(mul(m, float3(1,2,3)), t[0]);\n"
        "}\n";
    Allocator allocator;
    HLSLTree tree(&allocator);
    TASK_CHECK(ParseHLSL(src, allocator, tree));

    std::string first, second;
    {
        GLSLGenerator generator;
        TASK_CHECK(generator.Generate(&tree, GLSLGenerator::Target_FragmentShader,
                                      GLSLGenerator::Version_140, "main"));
        first = generator.GetResult();
    }
    {
        GLSLGenerator generator;
        TASK_CHECK(generator.Generate(&tree, GLSLGenerator::Target_FragmentShader,
                                      GLSLGenerator::Version_140, "main"));
        second = generator.GetResult();
    }
    TASK_CHECK(first == second);
    TASK_CHECK(!first.empty());

    // The tree types must be intact after generation.
    const HLSLFunction* fn = tree.FindFunction("main");
    TASK_CHECK(fn != NULL && fn->returnType.baseType == HLSLBaseType_Float4);
    return 0;
}

int compat_reject_rowmajor_packing()
{
    const char* src =
        "float4 main(float2 uv:TEXCOORD0):COLOR0 {\n"
        "  float2x3 m = float2x3(1,2,3,4,5,6);\n"
        "  return float4(mul(m, float3(1,2,3)), 1);\n"
        "}\n";
    bool ok = true;
    (void)GenerateGLSL(src, GLSLGenerator::Flag_PackMatrixRowMajor, ok);
    TASK_CHECK(!ok);
    return 0;
}

int compat_reject_constant_buffer_emulation()
{
    const char* src =
        "cbuffer cb { float2x3 m; };\n"
        "float4 main(float2 uv:TEXCOORD0):COLOR0 {\n"
        "  return float4(mul(m, float3(1,2,3)), 1);\n"
        "}\n";
    bool ok = true;
    (void)GenerateGLSL(src, GLSLGenerator::Flag_EmulateConstantBuffer, ok);
    TASK_CHECK(!ok);
    return 0;
}

// ===========================================================================
// Registry
// ===========================================================================

#define TASK(group, name) { group, #name, name }

const struct task_case task_cases[] =
{
    TASK("shape", shape_local_and_row),
    TASK("shape", shape_array_element),
    TASK("shape", shape_struct_field),
    TASK("shape", shape_helper_signature),
    TASK("shape", shape_mul_results),
    TASK("shape", shape_transpose),
    TASK("shape", shape_constructor_type),
    TASK("shape", shape_illegal_mul_length),
    TASK("shape", shape_illegal_constructor_count),
    TASK("shape", shape_illegal_row_index),
    TASK("shape", shape_no_truncation_acceptance),

    TASK("algebra", algebra_constructor_and_row),
    TASK("algebra", algebra_row_full_vectors),
    TASK("algebra", algebra_transpose_order),
    TASK("algebra", algebra_mul_matrix_vector),
    TASK("algebra", algebra_mul_vector_matrix),
    TASK("algebra", algebra_mul_matrix_matrix),
    TASK("algebra", algebra_chained_mul),
    TASK("algebra", algebra_mixed_constructor_components),

    TASK("compat", compat_legacy_square_shader),
    TASK("compat", compat_half_matrix),
    TASK("compat", compat_hlsl_roundtrip_reparse),
    TASK("compat", compat_repeated_generation_stable),
    TASK("compat", compat_reject_rowmajor_packing),
    TASK("compat", compat_reject_constant_buffer_emulation),
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
