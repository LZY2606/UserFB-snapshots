// Minimal multi-invocation execution bridge for the shared-compaction tests
// and the example.  It parses the small GLSL subset emitted by the
// production library for the self-built sample shaders, then interprets one
// workgroup cooperatively: every invocation pauses at barrier() and only
// resumes once the whole group has arrived.  Different lane schedules make a
// wrong reuse that depends on interleaving observable.
//
// Verification scaffolding only, not a product feature.
#pragma once

#include "glsl_optimizer.h"

#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace task_bridge {

// ---------------------------------------------------------------------------
// lexer
// ---------------------------------------------------------------------------

enum TokKind { T_EOF, T_NUM, T_FLOAT, T_IDENT, T_PUNCT };

struct Tok {
   TokKind kind = T_EOF;
   std::string text;
   uint32_t uvalue = 0;
   double fvalue = 0.0;
};

struct Lexer {
   const std::string& src;
   size_t pos = 0;
   int line = 1;
   explicit Lexer(const std::string& s) : src(s) {}

   bool eof() const { return pos >= src.size(); }
   char peek(size_t k = 0) const { return pos + k < src.size() ? src[pos + k] : '\0'; }

   void skip_ws()
   {
      while (!eof()) {
         char c = peek();
         if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (c == '\n') ++line;
            ++pos;
         } else if (c == '/' && peek(1) == '/') {
            while (!eof() && peek() != '\n') ++pos;
         } else if (c == '/' && peek(1) == '*') {
            pos += 2;
            while (!eof() && !(peek() == '*' && peek(1) == '/')) {
               if (peek() == '\n') ++line;
               ++pos;
            }
            pos += 2;
         } else {
            break;
         }
      }
   }

   Tok next()
   {
      skip_ws();
      Tok t;
      if (eof()) return t;
      char c = peek();
      if (isalpha((unsigned char)c) || c == '_') {
         size_t start = pos;
         while (!eof() && (isalnum((unsigned char)peek()) || peek() == '_')) ++pos;
         t.kind = T_IDENT;
         t.text = src.substr(start, pos - start);
         return t;
      }
      if (isdigit((unsigned char)c)) {
         size_t start = pos;
         bool isFloat = false;
         while (!eof() && isdigit((unsigned char)peek())) ++pos;
         if (peek() == '.') {
            isFloat = true;
            ++pos;
            while (!eof() && isdigit((unsigned char)peek())) ++pos;
         }
         if (peek() == 'e' || peek() == 'E') {
            isFloat = true;
            ++pos;
            if (peek() == '+' || peek() == '-') ++pos;
            while (!eof() && isdigit((unsigned char)peek())) ++pos;
         }
         std::string num = src.substr(start, pos - start);
         if (peek() == 'u' || peek() == 'U') ++pos;
         if (peek() == 'f' || peek() == 'F') { isFloat = true; ++pos; }
         if (isFloat) {
            t.kind = T_FLOAT;
            t.fvalue = std::stod(num);
         } else {
            t.kind = T_NUM;
            t.uvalue = (uint32_t)std::stoul(num);
         }
         return t;
      }
      static const char* two[] = {"==", "!=", "<=", ">=", "&&", "||", "<<", ">>", "++", "--", nullptr};
      for (int i = 0; two[i]; ++i) {
         if (peek() == two[i][0] && peek(1) == two[i][1]) {
            t.kind = T_PUNCT;
            t.text = std::string(two[i], 2);
            pos += 2;
            return t;
         }
      }
      t.kind = T_PUNCT;
      t.text = std::string(1, c);
      ++pos;
      return t;
   }
};

// ---------------------------------------------------------------------------
// AST values
// ---------------------------------------------------------------------------

enum ValKind { V_UINT, V_INT, V_FLOAT, V_BOOL, V_VEC };

struct Val {
   ValKind kind = V_UINT;
   uint32_t u = 0;
   float f = 0.0f;
   std::vector<Val> vec;

   static Val of_uint(uint32_t x) { Val v; v.kind = V_UINT; v.u = x; return v; }
   static Val of_int(int32_t x) { Val v; v.kind = V_INT; v.u = (uint32_t)x; return v; }
   static Val of_float(float x) { Val v; v.kind = V_FLOAT; v.f = x; return v; }
   static Val of_bool(bool x) { Val v; v.kind = V_BOOL; v.u = x ? 1u : 0u; return v; }

   bool truth() const
   {
      switch (kind) {
      case V_BOOL: case V_UINT: case V_INT: return u != 0;
      case V_FLOAT: return f != 0.0f;
      default: return false;
      }
   }
   int32_t as_int() const
   {
      switch (kind) {
      case V_INT: case V_UINT: case V_BOOL: return (int32_t)u;
      case V_FLOAT: return (int32_t)f;
      default: return 0;
      }
   }
   uint32_t as_uint() const
   {
      switch (kind) {
      case V_UINT: case V_INT: case V_BOOL: return u;
      case V_FLOAT: return (uint32_t)f;
      default: return 0;
      }
   }
   float as_float() const
   {
      switch (kind) {
      case V_FLOAT: return f;
      case V_UINT: return (float)u;
      case V_INT: return (float)(int32_t)u;
      case V_BOOL: return u ? 1.0f : 0.0f;
      default: return 0.0f;
      }
   }
};

struct Expr {
   enum Op { LITERAL, VAR, INDEX, CALL, UNARY, BINARY, SWIZZLE } op = LITERAL;
   Tok token;
   std::string name;
   std::vector<Expr> args;
   std::string binop;
   Val literal;
};

struct Stmt {
   enum Kind {
      BLOCK, DECL, ASSIGN_LOCAL, ASSIGN_INDEX, BARRIER, MEM_FENCE,
      IF_STMT, FOR_STMT, IMAGE_STORE, EXPR_STMT
   } kind = BLOCK;
   std::string type;
   std::string var;
   Expr value;
   Expr index;
   Expr cond;
   std::unique_ptr<Stmt> init, update; // FOR_STMT components
   std::vector<Stmt> body;
   std::vector<Stmt> elseBody;
   Expr imgCoordX, imgCoordY;
   std::vector<Expr> imgValues;
};

// ---------------------------------------------------------------------------
// parser
// ---------------------------------------------------------------------------

struct Parser {
   Lexer lex;
   Tok cur;
   explicit Parser(const std::string& s) : lex(s) { advance(); }
   void advance() { cur = lex.next(); }
   bool accept_punct(const char* p)
   {
      if (cur.kind == T_PUNCT && cur.text == p) { advance(); return true; }
      return false;
   }
   void expect_punct(const char* p)
   {
      if (!accept_punct(p))
         throw std::string("expected '") + p + "' near line " + std::to_string(lex.line);
   }
   bool is_ident(const char* p) const { return cur.kind == T_IDENT && cur.text == p; }
   bool accept_ident(const char* p)
   {
      if (is_ident(p)) { advance(); return true; }
      return false;
   }
   static bool is_type_name(const std::string& n)
   {
      static const std::set<std::string> types = {
         "uint", "int", "float", "bool", "uvec2", "uvec3", "uvec4",
         "ivec2", "ivec3", "ivec4", "vec2", "vec3", "vec4"
      };
      return types.count(n) != 0;
   }

   Expr parse_expr() { return parse_logic_or(); }

   Expr parse_logic_or()
   {
      Expr e = parse_logic_and();
      while (cur.kind == T_PUNCT && cur.text == "||") {
         std::string op = cur.text; advance();
         Expr r = parse_logic_and();
         Expr n; n.op = Expr::BINARY; n.binop = op; n.args = {std::move(e), std::move(r)};
         e = std::move(n);
      }
      return e;
   }
   Expr parse_logic_and()
   {
      Expr e = parse_bitor();
      while (cur.kind == T_PUNCT && cur.text == "&&") {
         std::string op = cur.text; advance();
         Expr r = parse_bitor();
         Expr n; n.op = Expr::BINARY; n.binop = op; n.args = {std::move(e), std::move(r)};
         e = std::move(n);
      }
      return e;
   }
   Expr parse_bitor()
   {
      Expr e = parse_bitand();
      while (cur.kind == T_PUNCT && cur.text == "|") {
         std::string op = cur.text; advance();
         Expr r = parse_bitand();
         Expr n; n.op = Expr::BINARY; n.binop = op; n.args = {std::move(e), std::move(r)};
         e = std::move(n);
      }
      return e;
   }
   Expr parse_bitand()
   {
      Expr e = parse_equality();
      while (cur.kind == T_PUNCT && cur.text == "&") {
         std::string op = cur.text; advance();
         Expr r = parse_equality();
         Expr n; n.op = Expr::BINARY; n.binop = op; n.args = {std::move(e), std::move(r)};
         e = std::move(n);
      }
      return e;
   }
   Expr parse_equality()
   {
      Expr e = parse_relational();
      while (cur.kind == T_PUNCT && (cur.text == "==" || cur.text == "!=")) {
         std::string op = cur.text; advance();
         Expr r = parse_relational();
         Expr n; n.op = Expr::BINARY; n.binop = op; n.args = {std::move(e), std::move(r)};
         e = std::move(n);
      }
      return e;
   }
   Expr parse_relational()
   {
      Expr e = parse_additive();
      while (cur.kind == T_PUNCT &&
             (cur.text == "<" || cur.text == ">" || cur.text == "<=" || cur.text == ">=")) {
         std::string op = cur.text; advance();
         Expr r = parse_additive();
         Expr n; n.op = Expr::BINARY; n.binop = op; n.args = {std::move(e), std::move(r)};
         e = std::move(n);
      }
      return e;
   }
   Expr parse_additive()
   {
      Expr e = parse_shift();
      while (cur.kind == T_PUNCT && (cur.text == "+" || cur.text == "-")) {
         std::string op = cur.text; advance();
         Expr r = parse_shift();
         Expr n; n.op = Expr::BINARY; n.binop = op; n.args = {std::move(e), std::move(r)};
         e = std::move(n);
      }
      return e;
   }
   Expr parse_shift()
   {
      Expr e = parse_multiplicative();
      while (cur.kind == T_PUNCT && (cur.text == "<<" || cur.text == ">>")) {
         std::string op = cur.text; advance();
         Expr r = parse_multiplicative();
         Expr n; n.op = Expr::BINARY; n.binop = op; n.args = {std::move(e), std::move(r)};
         e = std::move(n);
      }
      return e;
   }
   Expr parse_multiplicative()
   {
      Expr e = parse_unary();
      while (cur.kind == T_PUNCT &&
             (cur.text == "*" || cur.text == "/" || cur.text == "%")) {
         std::string op = cur.text; advance();
         Expr r = parse_unary();
         Expr n; n.op = Expr::BINARY; n.binop = op; n.args = {std::move(e), std::move(r)};
         e = std::move(n);
      }
      return e;
   }
   Expr parse_unary()
   {
      if (cur.kind == T_PUNCT && (cur.text == "-" || cur.text == "!" || cur.text == "~")) {
         std::string op = cur.text; advance();
         Expr n; n.op = Expr::UNARY; n.name = op; n.args.push_back(parse_unary());
         return n;
      }
      return parse_postfix();
   }
   Expr parse_postfix()
   {
      Expr e = parse_primary();
      for (;;) {
         if (accept_punct("[")) {
            Expr idx = parse_expr();
            expect_punct("]");
            Expr n; n.op = Expr::INDEX; n.name = e.name; n.args = {std::move(e), std::move(idx)};
            e = std::move(n);
         } else if (cur.kind == T_PUNCT && cur.text == ".") {
            advance();
            if (cur.kind != T_IDENT) throw std::string("bad swizzle at line ") + std::to_string(lex.line);
            Expr n; n.op = Expr::SWIZZLE; n.name = cur.text; n.args = {std::move(e)};
            advance();
            e = std::move(n);
         } else {
            break;
         }
      }
      return e;
   }
   Expr parse_primary()
   {
      if (accept_punct("(")) {
         Expr e = parse_expr();
         expect_punct(")");
         return e;
      }
      if (cur.kind == T_NUM) {
         Expr e; e.op = Expr::LITERAL; e.token = cur; e.literal = Val::of_uint(cur.uvalue);
         advance();
         return e;
      }
      if (cur.kind == T_FLOAT) {
         Expr e; e.op = Expr::LITERAL; e.token = cur; e.literal = Val::of_float((float)cur.fvalue);
         advance();
         return e;
      }
      if (cur.kind != T_IDENT)
         throw std::string("unexpected token at line ") + std::to_string(lex.line);
      Tok id = cur;
      advance();
      if (accept_punct("(")) {
         Expr e; e.op = Expr::CALL; e.name = id.text; e.token = id;
         if (!accept_punct(")")) {
            for (;;) {
               e.args.push_back(parse_expr());
               if (accept_punct(",")) continue;
               expect_punct(")");
               break;
            }
         }
         return e;
      }
      Expr e; e.op = Expr::VAR; e.name = id.text; e.token = id;
      return e;
   }

   Stmt parse_stmt()
   {
      if (accept_punct("{")) {
         Stmt s; s.kind = Stmt::BLOCK;
         while (!accept_punct("}")) s.body.push_back(parse_stmt());
         return s;
      }
      if (accept_punct(";")) { Stmt s; s.kind = Stmt::EXPR_STMT; return s; }
      if (is_ident("barrier")) {
         advance(); expect_punct("("); expect_punct(")"); expect_punct(";");
         Stmt s; s.kind = Stmt::BARRIER; return s;
      }
      if (is_ident("memoryBarrierShared")) {
         advance(); expect_punct("("); expect_punct(")"); expect_punct(";");
         Stmt s; s.kind = Stmt::MEM_FENCE; return s;
      }
      if (is_ident("if")) {
         advance(); expect_punct("(");
         Stmt s; s.kind = Stmt::IF_STMT; s.cond = parse_expr();
         expect_punct(")");
         Stmt then = parse_stmt();
         if (then.kind == Stmt::BLOCK) s.body = std::move(then.body);
         else s.body.push_back(std::move(then));
         if (accept_ident("else")) {
            Stmt el = parse_stmt();
            if (el.kind == Stmt::BLOCK) s.elseBody = std::move(el.body);
            else s.elseBody.push_back(std::move(el));
         }
         return s;
      }
      if (is_ident("for")) {
         advance(); expect_punct("(");
         Stmt s; s.kind = Stmt::FOR_STMT;
         s.init = std::make_unique<Stmt>(parse_stmt());
         s.cond = parse_expr(); expect_punct(";");
         s.update = std::make_unique<Stmt>(parse_simple_assign());
         expect_punct(")");
         Stmt body = parse_stmt();
         if (body.kind == Stmt::BLOCK) s.body = std::move(body.body);
         else s.body.push_back(std::move(body));
         return s;
      }
      if (is_ident("imageStore")) {
         advance(); expect_punct("(");
         Stmt s; s.kind = Stmt::IMAGE_STORE;
         accept_ident("dst"); expect_punct(",");
         if (!accept_ident("ivec2")) throw std::string("expected ivec2 at line ") + std::to_string(lex.line);
         expect_punct("(");
         std::vector<Expr> coords;
         coords.push_back(parse_expr());
         while (accept_punct(",")) coords.push_back(parse_expr());
         expect_punct(")");
         if (coords.size() == 2) {
            s.imgCoordX = coords[0];
            s.imgCoordY = coords[1];
         } else {
            // ivec2(someVec.xy): take the first two components.
            Expr sx; sx.op = Expr::SWIZZLE; sx.name = "x"; sx.args = coords;
            Expr sy; sy.op = Expr::SWIZZLE; sy.name = "y"; sy.args = coords;
            s.imgCoordX = sx;
            s.imgCoordY = sy;
         }
         expect_punct(",");
         Expr vec = parse_expr();
         flatten_vec(vec, s.imgValues, 4);
         expect_punct(")"); expect_punct(";");
         return s;
      }
      if (cur.kind == T_IDENT && is_type_name(cur.text)) {
         Stmt s; s.kind = Stmt::DECL; s.type = cur.text; advance();
         if (cur.kind != T_IDENT) throw std::string("expected declaration name");
         s.var = cur.text; advance();
         expect_punct("=");
         s.value = parse_expr();
         expect_punct(";");
         return s;
      }
      return parse_simple_assign();
   }

   Stmt parse_simple_assign()
   {
      if (cur.kind == T_PUNCT && (cur.text == "++" || cur.text == "--")) {
         std::string op = cur.text; advance();
         Expr lhs = parse_expr();
         expect_punct(";");
         return inc_assign(lhs, op);
      }
      Expr lhs = parse_expr();
      if (cur.kind == T_PUNCT && (cur.text == "++" || cur.text == "--")) {
         std::string op = cur.text; advance();
         expect_punct(";");
         return inc_assign(lhs, op);
      }
      if (accept_punct("=")) {
         Stmt s;
         Expr rhs = parse_expr();
         expect_punct(";");
         if (lhs.op == Expr::INDEX) {
            s.kind = Stmt::ASSIGN_INDEX;
            s.var = lhs.args[0].op == Expr::VAR ? lhs.args[0].name : "";
            s.index = lhs.args[1];
            s.value = rhs;
            return s;
         }
         s.kind = Stmt::ASSIGN_LOCAL;
         s.var = lhs.name;
         s.value = rhs;
         return s;
      }
      expect_punct(";");
      Stmt s; s.kind = Stmt::EXPR_STMT; s.value = lhs;
      return s;
   }

   static Stmt inc_assign(const Expr& lhs, const std::string& op)
   {
      Stmt s; s.kind = Stmt::ASSIGN_LOCAL; s.var = lhs.name;
      Expr one; one.op = Expr::LITERAL; one.literal = Val::of_uint(1);
      s.value.op = Expr::BINARY;
      s.value.binop = op == "++" ? "+" : "-";
      s.value.args = {lhs, one};
      return s;
   }

   static void flatten_vec(const Expr& e, std::vector<Expr>& out, unsigned want)
   {
      if (e.op == Expr::CALL &&
          (e.name == "vec4" || e.name == "vec3" || e.name == "vec2" ||
           e.name == "ivec4" || e.name == "ivec3" || e.name == "ivec2" ||
           e.name == "uvec4" || e.name == "uvec3" || e.name == "uvec2")) {
         unsigned dim = (unsigned)(e.name.back() - '0');
         std::vector<Expr> flat;
         for (const Expr& a : e.args)
            flatten_vec(a, flat, dim);
         // GLSL construction rule: a trailing scalar fills every remaining
         // component, e.g. vec2(x) means vec2(x, x).
         while (flat.size() < dim && !flat.empty())
            flat.push_back(flat.back());
         for (const Expr& c : flat) out.push_back(c);
         return;
      }
      if (e.op == Expr::SWIZZLE) {
         for (char c : e.name) {
            Expr m; m.op = Expr::SWIZZLE; m.name = std::string(1, c); m.args = e.args;
            out.push_back(m);
         }
         return;
      }
      out.push_back(e);
   }
};

// ---------------------------------------------------------------------------
// interpreter
// ---------------------------------------------------------------------------

struct SharedDecl {
   std::string name;
   unsigned size = 0;
};

struct RunResult {
   float image[2][4] = {};
   std::map<uint32_t, uint32_t> ssbo;
   std::vector<std::vector<uint32_t>> atomicReturns;
};

struct Frame {
   bool loop = false;
   const std::vector<Stmt>* stmts = nullptr;
   size_t pc = 0;
   const Stmt* loopStmt = nullptr;
   bool condChecked = false;
};

struct Interpreter {
   std::vector<SharedDecl> sharedDecls;
   std::map<std::string, std::vector<uint32_t>> shared;
   std::vector<Stmt> mainBody;
   unsigned lanes = 0;

   std::vector<std::map<std::string, Val>> locals;
   std::vector<std::vector<Frame>> stacks;
   std::vector<bool> waiting;
   std::vector<bool> done;
   RunResult result;

   explicit Interpreter(unsigned laneCount) : lanes(laneCount) {}

   void parse_program(const std::string& glsl)
   {
      Parser p(glsl);
      for (;;) {
         if (p.cur.kind == T_EOF) throw std::string("main not found");
         if (p.is_ident("shared")) {
            p.advance();
            // `layout(shared, ...)` names a buffer packing mode; a real
            // shared declaration is `shared uint name[N];`.
            if (!(p.cur.kind == T_IDENT && p.cur.text == "uint"))
               continue;
            p.advance();
            if (p.cur.kind != T_IDENT) throw std::string("shared name expected");
            SharedDecl d; d.name = p.cur.text; p.advance();
            p.expect_punct("[");
            if (p.cur.kind != T_NUM) throw std::string("fixed shared size expected");
            d.size = p.cur.uvalue; p.advance();
            p.expect_punct("]"); p.expect_punct(";");
            sharedDecls.push_back(d);
            shared[d.name].assign(d.size, 0u);
            continue;
         }
         if (p.is_ident("void")) {
            p.advance();
            if (p.accept_ident("main")) {
               p.expect_punct("("); p.expect_punct(")");
               Stmt block = p.parse_stmt();
               mainBody = std::move(block.body);
               break;
            }
            continue;
         }
         p.advance();
      }
      locals.assign(lanes, {});
      stacks.assign(lanes, {});
      waiting.assign(lanes, false);
      done.assign(lanes, false);
      result.atomicReturns.assign(lanes, {});
      Frame f; f.stmts = &mainBody;
      for (unsigned i = 0; i < lanes; ++i)
         stacks[i].push_back(f);
   }

   Val eval(const Expr& e, unsigned lane)
   {
      switch (e.op) {
      case Expr::LITERAL:
         return e.literal;
      case Expr::VAR:
         if (e.name == "gl_LocalInvocationIndex" || e.name == "gl_LocalInvocationID")
            return Val::of_uint(lane);
         if (e.name == "true") return Val::of_bool(true);
         if (e.name == "false") return Val::of_bool(false);
         return locals[lane][e.name];
      case Expr::INDEX: {
         uint32_t i = eval(e.args[1], lane).as_uint();
         const Expr& base = e.args[0];
         std::string nm = base.op == Expr::VAR ? base.name : base.name;
         auto it = shared.find(nm);
         if (it != shared.end())
            return Val::of_uint(it->second[i]);
         return Val::of_uint(result.ssbo[i]);
      }
      case Expr::SWIZZLE: {
         Val v = eval(e.args[0], lane);
         if (v.kind != V_VEC)
            throw std::string("swizzle on scalar");
         static const char xyzw[] = "xyzw";
         if (e.name.size() == 1) {
            for (unsigned i = 0; i < 4; ++i)
               if (e.name[0] == xyzw[i]) return v.vec[i];
            throw std::string("bad swizzle");
         }
         Val out; out.kind = V_VEC;
         for (char c : e.name) {
            for (unsigned i = 0; i < 4; ++i)
               if (c == xyzw[i]) out.vec.push_back(v.vec[i]);
         }
         return out;
      }
      case Expr::UNARY: {
         Val a = eval(e.args[0], lane);
         if (e.name == "-") {
            if (a.kind == V_FLOAT) return Val::of_float(-a.as_float());
            if (a.kind == V_INT) return Val::of_int(-a.as_int());
            return Val::of_uint(0u - a.as_uint());
         }
         if (e.name == "!") return Val::of_bool(!a.truth());
         if (e.name == "~") return Val::of_uint(~a.as_uint());
         throw std::string("bad unary");
      }
      case Expr::CALL:
         return eval_call(e, lane);
      case Expr::BINARY:
         return eval_binary(e, lane);
      }
      throw std::string("bad expression");
   }

   Val make_vec_call(const Expr& e, unsigned lane, ValKind elementKind)
   {
      Val v; v.kind = V_VEC;
      for (const Expr& a : e.args) {
         Val av = eval(a, lane);
         if (av.kind == V_VEC)
            for (auto& c : av.vec) v.vec.push_back(c);
         else
            v.vec.push_back(av);
      }
      for (auto& c : v.vec) c.kind = elementKind;
      return v;
   }

   Val eval_call(const Expr& e, unsigned lane)
   {
      const std::string& fn = e.name;
      if (fn == "uint") {
         Val a = eval(e.args[0], lane);
         return Val::of_uint(a.as_uint());
      }
      if (fn == "int") {
         Val a = eval(e.args[0], lane);
         return Val::of_int(a.as_int());
      }
      if (fn == "float") {
         Val a = eval(e.args[0], lane);
         return Val::of_float(a.as_float());
      }
      if (fn == "vec2" || fn == "vec3" || fn == "vec4")
         return make_vec_call(e, lane, V_FLOAT);
      if (fn == "ivec2" || fn == "ivec3" || fn == "ivec4")
         return make_vec_call(e, lane, V_INT);
      if (fn == "uvec2" || fn == "uvec3" || fn == "uvec4")
         return make_vec_call(e, lane, V_UINT);
      if (fn == "atomicAdd" || fn == "atomicExchange" || fn == "atomicCompSwap") {
         if (e.args[0].op != Expr::INDEX) throw std::string("bad atomic target");
         const Expr& target = e.args[0];
         std::string nm = target.args[0].name;
         uint32_t idx = eval(target.args[1], lane).as_uint();
         uint32_t old = shared[nm][idx];
         uint32_t a = eval(e.args[1], lane).as_uint();
         uint32_t nv = old;
         if (fn == "atomicAdd") nv = old + a;
         else if (fn == "atomicExchange") nv = a;
         else {
            uint32_t cmp = eval(e.args[2], lane).as_uint();
            if (old == cmp) nv = a;
         }
         shared[nm][idx] = nv;
         result.atomicReturns[lane].push_back(old);
         return Val::of_uint(old);
      }
      throw std::string("unsupported call: ") + fn;
   }

   Val eval_binary(const Expr& e, unsigned lane)
   {
      const std::string& op = e.binop;
      if (op == "&&") return Val::of_bool(eval(e.args[0], lane).truth() && eval(e.args[1], lane).truth());
      if (op == "||") return Val::of_bool(eval(e.args[0], lane).truth() || eval(e.args[1], lane).truth());
      Val a = eval(e.args[0], lane);
      Val b = eval(e.args[1], lane);
      bool floatOp = a.kind == V_FLOAT || b.kind == V_FLOAT;
      if (floatOp) {
         float x = a.as_float(), y = b.as_float();
         if (op == "+") return Val::of_float(x + y);
         if (op == "-") return Val::of_float(x - y);
         if (op == "*") return Val::of_float(x * y);
         if (op == "/") return Val::of_float(x / y);
         if (op == "==") return Val::of_bool(x == y);
         if (op == "!=") return Val::of_bool(x != y);
         if (op == "<") return Val::of_bool(x < y);
         if (op == ">") return Val::of_bool(x > y);
         if (op == "<=") return Val::of_bool(x <= y);
         if (op == ">=") return Val::of_bool(x >= y);
      }
      bool signedOp = a.kind == V_INT || b.kind == V_INT;
      uint32_t x = a.as_uint(), y = b.as_uint();
      if (op == "+") return Val::of_uint(x + y);
      if (op == "-") return Val::of_uint(x - y);
      if (op == "*") return Val::of_uint(x * y);
      if (op == "&") return Val::of_uint(x & y);
      if (op == "|") return Val::of_uint(x | y);
      if (op == "<<") return Val::of_uint(x << (y & 31u));
      if (op == ">>") {
         return signedOp ? Val::of_int(a.as_int() >> (y & 31u))
                         : Val::of_uint(x >> (y & 31u));
      }
      if (op == "/") return signedOp ? Val::of_int(a.as_int() / b.as_int()) : Val::of_uint(x / y);
      if (op == "%") return signedOp ? Val::of_int(a.as_int() % b.as_int()) : Val::of_uint(x % y);
      if (op == "==") return Val::of_bool(x == y);
      if (op == "!=") return Val::of_bool(x != y);
      if (op == "<") return Val::of_bool(signedOp ? a.as_int() < b.as_int() : x < y);
      if (op == ">") return Val::of_bool(signedOp ? a.as_int() > b.as_int() : x > y);
      if (op == "<=") return Val::of_bool(signedOp ? a.as_int() <= b.as_int() : x <= y);
      if (op == ">=") return Val::of_bool(signedOp ? a.as_int() >= b.as_int() : x >= y);
      throw std::string("bad binary op ") + op;
   }

   bool step(unsigned lane)
   {
      std::vector<Frame>& st = stacks[lane];
      if (st.empty()) { done[lane] = true; return false; }
      Frame& fr = st.back();
      if (fr.loop) {
         const Stmt* ls = fr.loopStmt;
         if (!fr.condChecked) {
            fr.condChecked = true;
            if (!eval(ls->cond, lane).truth()) { st.pop_back(); return false; }
         }
      }
      if (fr.pc >= fr.stmts->size()) {
         if (fr.loop) {
            exec_simple(*fr.loopStmt->update, lane);
            fr.pc = 0;
            fr.condChecked = false;
            return false;
         }
         st.pop_back();
         return false;
      }
      const Stmt& s = (*fr.stmts)[fr.pc++];
      switch (s.kind) {
      case Stmt::BLOCK: {
         Frame nf; nf.stmts = &s.body; st.push_back(nf);
         return false;
      }
      case Stmt::DECL:
         locals[lane][s.var] = eval(s.value, lane);
         return false;
      case Stmt::ASSIGN_LOCAL:
         locals[lane][s.var] = eval(s.value, lane);
         return false;
      case Stmt::ASSIGN_INDEX: {
         uint32_t idx = eval(s.index, lane).as_uint();
         uint32_t val = eval(s.value, lane).as_uint();
         auto it = shared.find(s.var);
         if (it != shared.end()) it->second[idx] = val;
         else result.ssbo[idx] = val;
         return false;
      }
      case Stmt::BARRIER:
         waiting[lane] = true;
         return true;
      case Stmt::MEM_FENCE:
         return false;
      case Stmt::IF_STMT: {
         Frame nf;
         nf.stmts = eval(s.cond, lane).truth() ? &s.body : &s.elseBody;
         st.push_back(nf);
         return false;
      }
      case Stmt::FOR_STMT: {
         exec_simple(*s.init, lane);
         Frame nf; nf.loop = true; nf.loopStmt = &s; nf.stmts = &s.body;
         st.push_back(nf);
         return false;
      }
      case Stmt::IMAGE_STORE: {
         uint32_t px = eval(s.imgCoordX, lane).as_uint();
         uint32_t py = eval(s.imgCoordY, lane).as_uint();
         if (py != 0 || px >= 2) throw std::string("bridge only supports a 2x1 image");
         if (s.imgValues.size() < 4) throw std::string("imageStore value has fewer than 4 components");
         for (unsigned k = 0; k < 4; ++k)
            result.image[px][k] = eval(s.imgValues[k], lane).as_float();
         return false;
      }
      case Stmt::EXPR_STMT:
         eval(s.value, lane);
         return false;
      }
      return false;
   }

   void exec_simple(const Stmt& s, unsigned lane)
   {
      if (s.kind == Stmt::DECL) locals[lane][s.var] = eval(s.value, lane);
      else if (s.kind == Stmt::ASSIGN_LOCAL) locals[lane][s.var] = eval(s.value, lane);
      else if (s.kind == Stmt::ASSIGN_INDEX) {
         uint32_t idx = eval(s.index, lane).as_uint();
         uint32_t val = eval(s.value, lane).as_uint();
         auto it = shared.find(s.var);
         if (it != shared.end()) it->second[idx] = val;
         else result.ssbo[idx] = val;
      }
   }

   // schedule: 0 forward, 1 reverse, 2 round-robin lane order per round.
   RunResult run(int schedule)
   {
      unsigned round = 0;
      for (;;) {
         for (unsigned k = 0; k < lanes; ++k) {
            unsigned lane = k;
            if (schedule == 1) lane = lanes - 1 - k;
            if (schedule == 2) lane = (k + round) % lanes;
            if (done[lane] || waiting[lane]) continue;
            step(lane);
            if (stacks[lane].empty()) done[lane] = true;
         }
         unsigned finished = 0;
         for (unsigned lane = 0; lane < lanes; ++lane) if (done[lane]) ++finished;
         if (finished == lanes) break;
         unsigned blocked = 0;
         for (unsigned lane = 0; lane < lanes; ++lane)
            if (waiting[lane] || done[lane]) ++blocked;
         if (blocked == lanes) {
            for (unsigned lane = 0; lane < lanes; ++lane) waiting[lane] = false;
         }
         ++round;
         if (round > 10000000u) throw std::string("interpreter runaway");
      }
      return result;
   }
};

inline std::string
compile(glslopt_ctx* ctx, const std::string& source, unsigned options)
{
   glslopt_shader* sh = glslopt_optimize(ctx, kGlslOptShaderCompute, source.c_str(), options);
   if (!glslopt_get_status(sh))
      throw std::string("compile failed: ") + glslopt_get_log(sh);
   std::string out = glslopt_get_output(sh);
   glslopt_shader_delete(sh);
   return out;
}

inline RunResult
interpret(const std::string& glsl, unsigned lanes, int schedule)
{
   Interpreter interp(lanes);
   interp.parse_program(glsl);
   return interp.run(schedule);
}

inline bool
same_image(const RunResult& a, const RunResult& b)
{
   return std::memcmp(a.image, b.image, sizeof(a.image)) == 0;
}

inline bool
same_ssbo(const RunResult& a, const RunResult& b)
{
   return a.ssbo == b.ssbo;
}

inline bool
same_atomics(const RunResult& a, const RunResult& b)
{
   return a.atomicReturns == b.atomicReturns;
}

} // namespace task_bridge
