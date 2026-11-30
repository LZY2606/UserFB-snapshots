#include "exec_bridge.h"

#include <cctype>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace exec_bridge {

// ---------------------------------------------------------------------------
// tokenizer

struct Token {
   enum Kind {
      END, IDENT, NUMBER, ASSIGN, PLUS, MINUS, STAR, SLASH, PERCENT, AMP, PIPE,
      CARET, BANG, LT, GT, LE, GE, EQ, NEQ, AND, OR, SHL, SHR, INC, DEC,
      LPAREN, RPAREN, LBRACE, RBRACE, LBRACK, RBRACK, SEMI, COMMA, DOT, QUEST,
      COLON, HASH, TILDE
   } kind;
   std::string text;
};

struct Lexer {
   const std::string& s;
   size_t pos = 0;
   explicit Lexer(const std::string& src) : s(src) {}

   static bool is_id_start(char c) { return std::isalpha((unsigned char)c) || c == '_'; }
   static bool is_id(char c) { return std::isalnum((unsigned char)c) || c == '_'; }

   void skip_ws()
   {
      while (pos < s.size()) {
         char c = s[pos];
         if (std::isspace((unsigned char)c)) { pos++; continue; }
         if (c == '/' && pos + 1 < s.size() && s[pos + 1] == '/') {
            while (pos < s.size() && s[pos] != '\n') pos++;
            continue;
         }
         if (c == '/' && pos + 1 < s.size() && s[pos + 1] == '*') {
            pos += 2;
            while (pos + 1 < s.size() && !(s[pos] == '*' && s[pos + 1] == '/')) pos++;
            pos += 2;
            continue;
         }
         break;
      }
   }

   Token next()
   {
      skip_ws();
      if (pos >= s.size()) return {Token::END, ""};
      char c = s[pos];
      if (c == '#') { pos++; return {Token::HASH, "#"}; }
      if (is_id_start(c)) {
         size_t a = pos;
         while (pos < s.size() && is_id(s[pos])) pos++;
         return {Token::IDENT, s.substr(a, pos - a)};
      }
      if (std::isdigit((unsigned char)c) || (c == '.' && pos + 1 < s.size() &&
                                              std::isdigit((unsigned char)s[pos + 1]))) {
         size_t a = pos;
         bool is_float = false;
         if (c == '0' && pos + 1 < s.size() && (s[pos + 1] == 'x' || s[pos + 1] == 'X')) {
            pos += 2;
            while (pos < s.size() && std::isxdigit((unsigned char)s[pos])) pos++;
         } else {
            while (pos < s.size() && std::isdigit((unsigned char)s[pos])) pos++;
            if (pos < s.size() && s[pos] == '.') {
               is_float = true;
               pos++;
               while (pos < s.size() && std::isdigit((unsigned char)s[pos])) pos++;
            }
            if (pos < s.size() && (s[pos] == 'e' || s[pos] == 'E')) {
               is_float = true;
               pos++;
               if (pos < s.size() && (s[pos] == '+' || s[pos] == '-')) pos++;
               while (pos < s.size() && std::isdigit((unsigned char)s[pos])) pos++;
            }
         }
         if (pos < s.size() && (s[pos] == 'u' || s[pos] == 'U')) { pos++; }
         else if (pos < s.size() && (s[pos] == 'f' || s[pos] == 'F')) { is_float = true; pos++; }
         return {Token::NUMBER, s.substr(a, pos - a)};
      }
      auto two = [&](const char* p, Token::Kind k) {
         if (pos + 1 < s.size() && s[pos] == p[0] && s[pos + 1] == p[1]) {
            pos += 2; return k;
         }
         return Token::END;
      };
      Token::Kind k;
      if ((k = two("<=", Token::LE)) != Token::END) return {k, "<="};
      if ((k = two(">=", Token::GE)) != Token::END) return {k, ">="};
      if ((k = two("==", Token::EQ)) != Token::END) return {k, "=="};
      if ((k = two("!=", Token::NEQ)) != Token::END) return {k, "!="};
      if ((k = two("&&", Token::AND)) != Token::END) return {k, "&&"};
      if ((k = two("||", Token::OR)) != Token::END) return {k, "||"};
      if ((k = two("<<", Token::SHL)) != Token::END) return {k, "<<"};
      if ((k = two(">>", Token::SHR)) != Token::END) return {k, ">>"};
      if ((k = two("++", Token::INC)) != Token::END) return {k, "++"};
      if ((k = two("--", Token::DEC)) != Token::END) return {k, "--"};
      pos++;
      switch (c) {
      case '=': return {Token::ASSIGN, "="};
      case '+': return {Token::PLUS, "+"};
      case '-': return {Token::MINUS, "-"};
      case '*': return {Token::STAR, "*"};
      case '/': return {Token::SLASH, "/"};
      case '%': return {Token::PERCENT, "%"};
      case '&': return {Token::AMP, "&"};
      case '|': return {Token::PIPE, "|"};
      case '^': return {Token::CARET, "^"};
      case '!': return {Token::BANG, "!"};
      case '<': return {Token::LT, "<"};
      case '>': return {Token::GT, ">"};
      case '(': return {Token::LPAREN, "("};
      case ')': return {Token::RPAREN, ")"};
      case '{': return {Token::LBRACE, "{"};
      case '}': return {Token::RBRACE, "}"};
      case '[': return {Token::LBRACK, "["};
      case ']': return {Token::RBRACK, "]"};
      case ';': return {Token::SEMI, ";"};
      case ',': return {Token::COMMA, ","};
      case '.': return {Token::DOT, "."};
      case '?': return {Token::QUEST, "?"};
      case ':': return {Token::COLON, ":"};
      case '~': return {Token::TILDE, "~"};
      }
      return {Token::END, ""};
   }
};

// ---------------------------------------------------------------------------
// AST

struct Value;

struct Expr {
   enum Kind {
      LITERAL, VAR, LANE_ID, SHARED, SSBO, UNARY, BINARY, CAST, CTOR, SWIZZLE,
      ATOMIC, TERNARY, UNIFORM
   } kind;
   std::string text;                 // literal text / var name / cast target / swizzle
   std::string lit_suffix;           // u / f / none
   int op = 0;                       // BINARY/UNARY token kind
   std::vector<std::shared_ptr<Expr>> args;
};

struct Stmt {
   enum Kind { DECL, ASSIGN, ARRAY_COPY, IF, FOR, BARRIER, MEMFENCE, IMAGE_STORE, BREAK, EMPTY } kind;
   std::string varName;                                  // DECL / ASSIGN target
   std::string copyDst, copySrc;                         // ARRAY_COPY names
   std::shared_ptr<Expr> value;                          // DECL init / ASSIGN rhs / IF cond / FOR cond
   std::shared_ptr<Expr> target;                         // ASSIGN lvalue / image args
   std::vector<std::shared_ptr<Expr>> callArgs;         // imageStore / for init handled separately
   std::shared_ptr<Stmt> init;                           // FOR init
   std::shared_ptr<Expr> update;                         // FOR update expression
   std::vector<std::shared_ptr<Stmt>> thenStmts, elseStmts, body;
};

// ---------------------------------------------------------------------------
// parser

struct Parser {
   Lexer lex;
   Token tok;
   std::string err;
   std::set<std::string> sharedNames;
   explicit Parser(const std::string& src) : lex(src), tok(lex.next()) {}

   bool sharedArrayExists(const std::string& n) const { return sharedNames.count(n) != 0; }

   bool accept(Token::Kind k)
   {
      if (tok.kind != k) return false;
      tok = lex.next();
      return true;
   }
   bool expect(Token::Kind k, const char* what)
   {
      if (tok.kind != k) { err = std::string("expected ") + what + " got '" + tok.text + "'"; return false; }
      tok = lex.next();
      return true;
   }
   bool is_ident(const char* w) const { return tok.kind == Token::IDENT && tok.text == w; }
   bool accept_ident(const char* w)
   {
      if (!is_ident(w)) return false;
      tok = lex.next();
      return true;
   }

   static bool is_type_name(const std::string& n)
   {
      return n == "uint" || n == "int" || n == "float" || n == "bool" ||
             n == "uvec2" || n == "uvec3" || n == "uvec4" ||
             n == "ivec2" || n == "ivec3" || n == "ivec4" ||
             n == "vec2" || n == "vec3" || n == "vec4" || n == "bvec2" ||
             n == "bvec3" || n == "bvec4";
   }

   std::shared_ptr<Expr> parse_expr() { return parse_ternary(); }

   std::shared_ptr<Expr> parse_ternary()
   {
      auto c = parse_binary(0);
      if (!c) return nullptr;
      if (tok.kind == Token::QUEST) {
         tok = lex.next();
         auto a = parse_ternary();
         if (!expect(Token::COLON, ":")) return nullptr;
         auto b = parse_ternary();
         auto e = std::make_shared<Expr>();
         e->kind = Expr::TERNARY; e->args = {c, a, b};
         return e;
      }
      return c;
   }

   static int bin_prec(Token::Kind k)
   {
      switch (k) {
      case Token::OR: return 1;
      case Token::AND: return 2;
      case Token::PIPE: return 3;
      case Token::CARET: return 4;
      case Token::AMP: return 5;
      case Token::EQ: case Token::NEQ: return 6;
      case Token::LT: case Token::GT: case Token::LE: case Token::GE: return 7;
      case Token::SHL: case Token::SHR: return 8;
      case Token::PLUS: case Token::MINUS: return 9;
      case Token::STAR: case Token::SLASH: case Token::PERCENT: return 10;
      default: return 0;
      }
   }

   std::shared_ptr<Expr> parse_binary(int min_prec)
   {
      auto left = parse_unary();
      if (!left) return nullptr;
      while (true) {
         int prec = bin_prec(tok.kind);
         if (prec == 0 || prec < min_prec) break;
         Token::Kind op = tok.kind;
         tok = lex.next();
         auto right = parse_binary(prec + 1);
         if (!right) return nullptr;
         auto e = std::make_shared<Expr>();
         e->kind = Expr::BINARY; e->op = op; e->args = {left, right};
         left = e;
      }
      return left;
   }

   std::shared_ptr<Expr> parse_unary()
   {
      if (tok.kind == Token::MINUS || tok.kind == Token::BANG || tok.kind == Token::TILDE ||
          tok.kind == Token::PLUS) {
         Token::Kind op = tok.kind;
         tok = lex.next();
         auto inner = parse_unary();
         auto e = std::make_shared<Expr>();
         e->kind = Expr::UNARY; e->op = op; e->args = {inner};
         return e;
      }
      return parse_postfix();
   }

   std::shared_ptr<Expr> parse_primary()
   {
      if (tok.kind == Token::NUMBER) {
         auto e = std::make_shared<Expr>();
         e->kind = Expr::LITERAL;
         std::string n = tok.text;
         if (!n.empty() && (n.back() == 'u' || n.back() == 'U')) {
            e->lit_suffix = "u"; n.pop_back();
         } else if (!n.empty() && (n.back() == 'f' || n.back() == 'F')) {
            e->lit_suffix = "f"; n.pop_back();
         } else if (n.find('.') != std::string::npos || n.find('e') != std::string::npos ||
                    n.find('E') != std::string::npos) {
            e->lit_suffix = "f";
         }
         e->text = n;
         tok = lex.next();
         return e;
      }
      if (tok.kind == Token::LPAREN) {
         tok = lex.next();
         auto e = parse_ternary();
         if (!expect(Token::RPAREN, ")")) return nullptr;
         return e;
      }
      if (tok.kind != Token::IDENT) {
         err = "unexpected token '" + tok.text + "'";
         return nullptr;
      }
      std::string name = tok.text;
      tok = lex.next();

      if (name == "gl_LocalInvocationIndex" || name == "gl_LocalInvocationID") {
         auto e = std::make_shared<Expr>();
         e->kind = Expr::LANE_ID;
         // GLSL .x if present is the linear x index
         if (tok.kind == Token::DOT) { tok = lex.next(); tok = lex.next(); }
         return e;
      }
      // constructor / cast
      if (tok.kind == Token::LPAREN && is_type_name(name)) {
         tok = lex.next();
         auto e = std::make_shared<Expr>();
         bool multi = name.find("vec") != std::string::npos; // scalar uint/int/float/bool are casts
         e->kind = multi ? Expr::CTOR : Expr::CAST;
         e->text = name;
         while (tok.kind != Token::RPAREN) {
            auto a = parse_expr();
            if (!a) return nullptr;
            e->args.push_back(a);
            if (!accept(Token::COMMA)) break;
         }
         if (!expect(Token::RPAREN, ")")) return nullptr;
         return e;
      }
      auto e = std::make_shared<Expr>();
      e->kind = Expr::VAR;
      e->text = name;
      return e;
   }

   std::shared_ptr<Expr> parse_postfix()
   {
      // atomics
      if (tok.kind == Token::IDENT &&
          (tok.text == "atomicAdd" || tok.text == "atomicExchange" ||
           tok.text == "atomicCompSwap" || tok.text == "atomicMin" ||
           tok.text == "atomicMax" || tok.text == "atomicOr" ||
           tok.text == "atomicAnd" || tok.text == "atomicXor")) {
         std::string op = tok.text;
         tok = lex.next();
         if (!expect(Token::LPAREN, "(")) return nullptr;
         auto e = std::make_shared<Expr>();
         e->kind = Expr::ATOMIC; e->text = op;
         while (tok.kind != Token::RPAREN) {
            auto a = parse_expr();
            if (!a) return nullptr;
            e->args.push_back(a);
            if (!accept(Token::COMMA)) break;
         }
         if (!expect(Token::RPAREN, ")")) return nullptr;
         return parse_swizzle_tail(e);
      }
      auto e = parse_primary();
      return parse_swizzle_tail(e);
   }

   std::shared_ptr<Expr> parse_swizzle_tail(std::shared_ptr<Expr> e)
   {
      while (true) {
         if (tok.kind == Token::DOT) {
            tok = lex.next();
            if (tok.kind != Token::IDENT) { err = "expected member name"; return nullptr; }
            // SSBO member access bb.data
            if (tok.text == "data") {
               tok = lex.next();
               e->kind = (e->kind == Expr::VAR && e->text == "bb") ? Expr::SSBO : e->kind;
               continue;
            }
            auto sw = std::make_shared<Expr>();
            sw->kind = Expr::SWIZZLE; sw->text = tok.text; sw->args = {e};
            tok = lex.next();
            e = sw;
            continue;
         }
         if (tok.kind == Token::LBRACK) {
            tok = lex.next();
            auto idx = parse_expr();
            if (!expect(Token::RBRACK, "]")) return nullptr;
            auto arr = std::make_shared<Expr>();
            arr->kind = (e->kind == Expr::SSBO) ? Expr::SSBO : Expr::SHARED;
            arr->text = e->kind == Expr::VAR ? e->text : e->text;
            arr->args = {e, idx};
            e = arr;
            continue;
         }
         break;
      }
      return e;
   }

   std::shared_ptr<Stmt> parse_stmt()
   {
      if (accept(Token::LBRACE)) {
         // block wrapped as a synthetic IF-less sequence is handled by caller;
         // here return an EMPTY marker is unsuitable, so parse into first stmt
         auto st = std::make_shared<Stmt>();
         st->kind = Stmt::EMPTY;
         return st;
      }
      if (tok.kind == Token::SEMI) { tok = lex.next(); auto s = std::make_shared<Stmt>(); s->kind = Stmt::EMPTY; return s; }
      if (is_ident("barrier")) {
         tok = lex.next();
         if (!expect(Token::LPAREN, "(") || !expect(Token::RPAREN, ")") || !expect(Token::SEMI, ";"))
            return nullptr;
         auto s = std::make_shared<Stmt>(); s->kind = Stmt::BARRIER; return s;
      }
      if (is_ident("memoryBarrierShared")) {
         tok = lex.next();
         if (!expect(Token::LPAREN, "(") || !expect(Token::RPAREN, ")") || !expect(Token::SEMI, ";"))
            return nullptr;
         auto s = std::make_shared<Stmt>(); s->kind = Stmt::MEMFENCE; return s;
      }
      if (is_ident("break")) {
         tok = lex.next();
         if (!expect(Token::SEMI, ";")) return nullptr;
         auto s = std::make_shared<Stmt>(); s->kind = Stmt::BREAK; return s;
      }
      if (is_ident("if")) {
         tok = lex.next();
         if (!expect(Token::LPAREN, "(")) return nullptr;
         auto cond = parse_expr();
         if (!expect(Token::RPAREN, ")")) return nullptr;
         auto s = std::make_shared<Stmt>(); s->kind = Stmt::IF; s->value = cond;
         if (!expect(Token::LBRACE, "{")) return nullptr;
         while (tok.kind != Token::RBRACE) {
            auto b = parse_stmt();
            if (!b) return nullptr;
            s->thenStmts.push_back(b);
         }
         if (!expect(Token::RBRACE, "}")) return nullptr;
         if (is_ident("else")) {
            tok = lex.next();
            if (!expect(Token::LBRACE, "{")) return nullptr;
            while (tok.kind != Token::RBRACE) {
               auto b = parse_stmt();
               if (!b) return nullptr;
               s->elseStmts.push_back(b);
            }
            if (!expect(Token::RBRACE, "}")) return nullptr;
         }
         return s;
      }
      if (is_ident("for")) {
         tok = lex.next();
         if (!expect(Token::LPAREN, "(")) return nullptr;
         auto s = std::make_shared<Stmt>(); s->kind = Stmt::FOR;
         // init: `type name = expr;` or `name = expr;` or empty
         if (tok.kind != Token::SEMI) {
            if (is_type_name(tok.text)) {
               tok = lex.next();
               auto init = std::make_shared<Stmt>(); init->kind = Stmt::DECL;
               init->varName = tok.text; tok = lex.next();
               if (accept(Token::ASSIGN)) init->value = parse_expr();
               if (!expect(Token::SEMI, ";")) return nullptr;
               s->init = init;
            } else {
               auto lv = parse_postfix();
               if (!expect(Token::ASSIGN, "=")) return nullptr;
               auto rhs = parse_expr();
               if (!expect(Token::SEMI, ";")) return nullptr;
               auto init = std::make_shared<Stmt>(); init->kind = Stmt::ASSIGN;
               init->target = lv; init->value = rhs;
               s->init = init;
            }
         } else tok = lex.next();
         if (tok.kind != Token::SEMI) s->value = parse_expr();
         if (!expect(Token::SEMI, ";")) return nullptr;
         if (tok.kind != Token::RPAREN) {
            // update like `r0++` or `name = name + 1`
            if (tok.kind == Token::IDENT) {
               auto u = std::make_shared<Expr>();
               std::string nm = tok.text; tok = lex.next();
               if (accept(Token::INC) || accept(Token::DEC)) {
                  u->kind = Expr::UNARY; u->op = Token::INC;
                  auto v = std::make_shared<Expr>(); v->kind = Expr::VAR; v->text = nm;
                  u->args = {v};
                  s->update = u;
               } else {
                  if (!expect(Token::ASSIGN, "=")) return nullptr;
                  auto rhs = parse_expr();
                  auto lv = std::make_shared<Expr>(); lv->kind = Expr::VAR; lv->text = nm;
                  auto asn = std::make_shared<Expr>();
                  asn->kind = Expr::BINARY; asn->op = Token::ASSIGN; asn->args = {lv, rhs};
                  s->update = asn;
               }
            }
         }
         if (!expect(Token::RPAREN, ")")) return nullptr;
         if (!expect(Token::LBRACE, "{")) return nullptr;
         while (tok.kind != Token::RBRACE) {
            auto b = parse_stmt();
            if (!b) return nullptr;
            s->body.push_back(b);
         }
         if (!expect(Token::RBRACE, "}")) return nullptr;
         return s;
      }
      if (is_ident("imageStore")) {
         tok = lex.next();
         if (!expect(Token::LPAREN, "(")) return nullptr;
         auto s = std::make_shared<Stmt>(); s->kind = Stmt::IMAGE_STORE;
         while (tok.kind != Token::RPAREN) {
            auto a = parse_expr();
            if (!a) return nullptr;
            s->callArgs.push_back(a);
            if (!accept(Token::COMMA)) break;
         }
         if (!expect(Token::RPAREN, ")") || !expect(Token::SEMI, ";")) return nullptr;
         return s;
      }
      if (is_type_name(tok.text)) {
         std::string ty = tok.text; tok = lex.next();
         auto s = std::make_shared<Stmt>(); s->kind = Stmt::DECL;
         s->varName = tok.text;
         if (tok.kind != Token::IDENT) { err = "expected declared name"; return nullptr; }
         tok = lex.next();
         if (accept(Token::ASSIGN)) s->value = parse_expr();
         if (!expect(Token::SEMI, ";")) return nullptr;
         (void)ty;
         return s;
      }
      // assignment or expression statement
      auto lv = parse_postfix();
      if (!lv) return nullptr;
      if (accept(Token::ASSIGN)) {
         auto rhs = parse_expr();
         if (!expect(Token::SEMI, ";")) return nullptr;
         // whole-array copy `dst = src;` where both are bare shared names
         if (lv->kind == Expr::VAR && rhs->kind == Expr::VAR &&
             sharedArrayExists(lv->text) && sharedArrayExists(rhs->text)) {
            auto s = std::make_shared<Stmt>();
            s->kind = Stmt::ARRAY_COPY;
            s->copyDst = lv->text;
            s->copySrc = rhs->text;
            return s;
         }
         auto s = std::make_shared<Stmt>(); s->kind = Stmt::ASSIGN; s->target = lv; s->value = rhs;
         return s;
      }
      if (!expect(Token::SEMI, ";")) return nullptr;
      auto s = std::make_shared<Stmt>(); s->kind = Stmt::EMPTY; s->value = lv;
      return s;
   }
};

// ---------------------------------------------------------------------------
// values and evaluation

struct Value {
   enum Kind { U, I, F, VEC } kind = U;
   uint32_t u = 0;
   int32_t i = 0;
   float f = 0;
   std::vector<Value> v;

   static Value mk_u(uint32_t x) { Value r; r.kind = U; r.u = x; return r; }
   static Value mk_i(int32_t x) { Value r; r.kind = I; r.i = x; return r; }
   static Value mk_f(float x) { Value r; r.kind = F; r.f = x; return r; }
   uint32_t as_u() const
   {
      if (kind == U) return u;
      if (kind == I) return (uint32_t)i;
      return (uint32_t)f;
   }
   int32_t as_i() const
   {
      if (kind == I) return i;
      if (kind == U) return (int32_t)u;
      return (int32_t)f;
   }
   float as_f() const
   {
      if (kind == F) return f;
      if (kind == I) return (float)i;
      return (float)u;
   }
   bool truthy() const { return as_u() != 0; }
};

struct Machine {
   const Config& cfg;
   Result& result;
   std::map<std::string, std::vector<uint32_t>> sharedArrays;
   std::vector<uint32_t> ssbo;
   std::set<std::string> uniformNames;
   std::vector<std::shared_ptr<Stmt>> program;
   unsigned laneCount;

   struct Frame {
      enum { SEQ, LOOP } kind = SEQ;
      const std::vector<std::shared_ptr<Stmt>>* stmts = nullptr;
      size_t idx = 0;
      const Stmt* loop = nullptr;
      bool initDone = false;
      bool broken = false;
   };
   struct Lane {
      std::vector<Frame> stack;
      std::map<std::string, Value> vars;
      bool done = false;
      bool parked = false;
   };

   Machine(const Config& c, Result& r) : cfg(c), result(r), laneCount(c.localSize) {}

   Value uniform_value(const std::string& name)
   {
      for (auto& uv : cfg.uniforms)
         if (uv.name == name) return Value::mk_u(uv.value);
      return Value::mk_u(0);
   }

   Value eval(Lane& lane, unsigned laneId, const Expr& e)
   {
      switch (e.kind) {
      case Expr::LITERAL: {
         if (e.lit_suffix == "u") return Value::mk_u((uint32_t)std::stoul(e.text, nullptr,
                                                                           e.text.rfind("0x", 0) == 0 ? 16 : 10));
         if (e.lit_suffix == "f") return Value::mk_f(std::stof(e.text));
         return Value::mk_i((int32_t)std::stol(e.text, nullptr,
                                               e.text.rfind("0x", 0) == 0 ? 16 : 10));
      }
      case Expr::LANE_ID:
         return Value::mk_u(laneId);
      case Expr::UNIFORM:
      case Expr::VAR: {
         if (uniformNames.count(e.text)) return uniform_value(e.text);
         auto it = lane.vars.find(e.text);
         if (it != lane.vars.end()) return it->second;
         result.ok = false;
         result.error = "unknown variable '" + e.text + "'";
         return Value::mk_u(0);
      }
      case Expr::UNARY: {
         Value x = eval(lane, laneId, *e.args[0]);
         if (e.op == Token::MINUS) {
            if (x.kind == Value::F) return Value::mk_f(-x.f);
            if (x.kind == Value::I) return Value::mk_i(-x.i);
            return Value::mk_u(0u - x.u);
         }
         if (e.op == Token::BANG) return Value::mk_u(x.truthy() ? 0u : 1u);
         if (e.op == Token::TILDE) return Value::mk_u(~x.as_u());
         if (e.op == Token::INC) {
            // post-increment as a for update: x = x + 1
            Value nv = x.kind == Value::I ? Value::mk_i(x.i + 1) : Value::mk_u(x.u + 1);
            assign_var(lane, laneId, *e.args[0], nv);
            return nv;
         }
         return x;
      }
      case Expr::BINARY: {
         Value a = eval(lane, laneId, *e.args[0]);
         Value b = eval(lane, laneId, *e.args[1]);
         return binary(e.op, a, b);
      }
      case Expr::CAST: {
         Value x = eval(lane, laneId, *e.args[0]);
         if (e.text == "uint") return Value::mk_u(x.as_u());
         if (e.text == "int") return Value::mk_i(x.as_i());
         if (e.text == "float") return Value::mk_f(x.as_f());
         if (e.text == "bool") return Value::mk_u(x.truthy() ? 1u : 0u);
         return x;
      }
      case Expr::CTOR: {
         Value out; out.kind = Value::VEC;
         for (auto& a : e.args) {
            Value x = eval(lane, laneId, *a);
            if (x.kind == Value::VEC)
               for (auto& c : x.v) out.v.push_back(c);
            else
               out.v.push_back(x);
         }
         return out;
      }
      case Expr::SWIZZLE: {
         Value x = eval(lane, laneId, *e.args[0]);
         if (x.kind != Value::VEC) {
            // swizzle on scalar (.x)
            return x;
         }
         if (e.text.size() == 1) {
            const char* axes = "xyzw";
            size_t k = std::strchr(axes, e.text[0]) - axes;
            return k < x.v.size() ? x.v[k] : x.v[0];
         }
         Value out; out.kind = Value::VEC;
         const char* axes = "xyzw";
         for (char c : e.text) {
            size_t k = std::strchr(axes, c) - axes;
            out.v.push_back(k < x.v.size() ? x.v[k] : x.v[0]);
         }
         return out;
      }
      case Expr::SHARED: {
         const Expr& base = *e.args[0];
         std::string nm = base.kind == Expr::VAR ? base.text : base.text;
         uint32_t idx = eval(lane, laneId, *e.args[1]).as_u();
         auto it = sharedArrays.find(nm);
         if (it == sharedArrays.end() || idx >= it->second.size()) {
            result.ok = false; result.error = "shared array index out of range: " + nm;
            return Value::mk_u(0);
         }
         return Value::mk_u(it->second[idx]);
      }
      case Expr::SSBO: {
         uint32_t idx = eval(lane, laneId, *e.args[1]).as_u();
         if (idx >= ssbo.size()) { result.ok = false; result.error = "ssbo index out of range"; return Value::mk_u(0); }
         return Value::mk_u(ssbo[idx]);
      }
      case Expr::ATOMIC:
         return atomic(lane, laneId, e);
      case Expr::TERNARY: {
         Value c = eval(lane, laneId, *e.args[0]);
         return eval(lane, laneId, c.truthy() ? *e.args[1] : *e.args[2]);
      }
      }
      return Value::mk_u(0);
   }

   Value binary(int op, const Value& a, const Value& b)
   {
      if (op == Token::AND) return Value::mk_u(a.truthy() && b.truthy() ? 1u : 0u);
      if (op == Token::OR) return Value::mk_u(a.truthy() || b.truthy() ? 1u : 0u);
      if (op == Token::EQ || op == Token::NEQ) {
         bool eq;
         if (a.kind == Value::F || b.kind == Value::F) eq = a.as_f() == b.as_f();
         else if (a.kind == Value::I && b.kind == Value::I) eq = a.i == b.i;
         else eq = a.as_u() == b.as_u();
         return Value::mk_u((eq == (op == Token::EQ)) ? 1u : 0u);
      }
      auto cmp = [&](bool r) { return Value::mk_u(r ? 1u : 0u); };
      switch (op) {
      case Token::LT: case Token::GT: case Token::LE: case Token::GE: {
         bool r;
         if (a.kind == Value::F || b.kind == Value::F) {
            float x = a.as_f(), y = b.as_f();
            r = op == Token::LT ? x < y : op == Token::GT ? x > y : op == Token::LE ? x <= y : x >= y;
         } else if (a.kind == Value::I && b.kind == Value::I) {
            r = op == Token::LT ? a.i < b.i : op == Token::GT ? a.i > b.i :
                op == Token::LE ? a.i <= b.i : a.i >= b.i;
         } else {
            uint32_t x = a.as_u(), y = b.as_u();
            r = op == Token::LT ? x < y : op == Token::GT ? x > y :
                op == Token::LE ? x <= y : x >= y;
         }
         return cmp(r);
      }
      default: break;
      }
      if (a.kind == Value::F || b.kind == Value::F) {
         float x = a.as_f(), y = b.as_f();
         switch (op) {
         case Token::PLUS: return Value::mk_f(x + y);
         case Token::MINUS: return Value::mk_f(x - y);
         case Token::STAR: return Value::mk_f(x * y);
         case Token::SLASH: return Value::mk_f(x / y);
         default: break;
         }
      }
      if (a.kind == Value::I && b.kind == Value::I) {
         switch (op) {
         case Token::PLUS: return Value::mk_i(a.i + b.i);
         case Token::MINUS: return Value::mk_i(a.i - b.i);
         case Token::STAR: return Value::mk_i(a.i * b.i);
         case Token::SLASH: return Value::mk_i(b.i == 0 ? 0 : a.i / b.i);
         case Token::PERCENT: return Value::mk_i(b.i == 0 ? 0 : a.i % b.i);
         default: break;
         }
      }
      uint32_t x = a.as_u(), y = b.as_u();
      switch (op) {
      case Token::PLUS: return Value::mk_u(x + y);
      case Token::MINUS: return Value::mk_u(x - y);
      case Token::STAR: return Value::mk_u(x * y);
      case Token::SLASH: return Value::mk_u(y == 0 ? 0 : x / y);
      case Token::PERCENT: return Value::mk_u(y == 0 ? 0 : x % y);
      case Token::AMP: return Value::mk_u(x & y);
      case Token::PIPE: return Value::mk_u(x | y);
      case Token::CARET: return Value::mk_u(x ^ y);
      case Token::SHL: return Value::mk_u(x << (y & 31));
      case Token::SHR: return Value::mk_u(x >> (y & 31));
      }
      result.ok = false; result.error = "unsupported binary operator";
      return Value::mk_u(0);
   }

   uint32_t& lvalue_storage(Lane& lane, unsigned laneId, const Expr& e)
   {
      if (e.kind == Expr::SHARED) {
         const Expr& base = *e.args[0];
         std::string nm = base.text;
         uint32_t idx = eval(lane, laneId, *e.args[1]).as_u();
         return sharedArrays[nm][idx];
      }
      if (e.kind == Expr::SSBO) {
         uint32_t idx = eval(lane, laneId, *e.args[1]).as_u();
         return ssbo[idx];
      }
      result.ok = false; result.error = "unsupported assignment target";
      static uint32_t dummy;
      return dummy;
   }

   void assign_var(Lane& lane, unsigned laneId, const Expr& e, Value nv)
   {
      if (e.kind == Expr::VAR) {
         lane.vars[e.text] = nv;
         return;
      }
      if (e.kind == Expr::SHARED || e.kind == Expr::SSBO) {
         lvalue_storage(lane, laneId, e) = nv.as_u();
         return;
      }
      result.ok = false; result.error = "unsupported lvalue";
   }

   Value atomic(Lane& lane, unsigned laneId, const Expr& e)
   {
      uint32_t& cell = lvalue_storage(lane, laneId, *e.args[0]);
      uint32_t old = cell;
      uint32_t x = eval(lane, laneId, *e.args[1]).as_u();
      if (e.text == "atomicAdd") cell = old + x;
      else if (e.text == "atomicExchange") cell = x;
      else if (e.text == "atomicOr") cell = old | x;
      else if (e.text == "atomicAnd") cell = old & x;
      else if (e.text == "atomicXor") cell = old ^ x;
      else if (e.text == "atomicMin") cell = std::min(old, x);
      else if (e.text == "atomicMax") cell = std::max(old, x);
      else if (e.text == "atomicCompSwap") {
         uint32_t cmp = eval(lane, laneId, *e.args[1]).as_u();
         uint32_t with = eval(lane, laneId, *e.args[2]).as_u();
         if (old == cmp) cell = with;
      }
      return Value::mk_u(old);
   }

   void push_seq(Lane& lane, const std::vector<std::shared_ptr<Stmt>>& stmts)
   {
      Frame f; f.kind = Frame::SEQ; f.stmts = &stmts;
      lane.stack.push_back(f);
   }

   // Run one lane until it parks at a barrier or finishes.
   void step(Lane& lane, unsigned laneId)
   {
      while (!lane.stack.empty() && result.ok) {
         Frame& f = lane.stack.back();
         if (f.kind == Frame::LOOP) {
            const Stmt* lp = f.loop;
            if (!f.initDone) {
               f.initDone = true;
               if (lp->init) exec_stmt(lane, laneId, *lp->init);
            }
            if (f.broken) { lane.stack.pop_back(); continue; }
            bool enter = true;
            if (lp->value) enter = eval(lane, laneId, *lp->value).truthy();
            if (!enter) { lane.stack.pop_back(); continue; }
            Frame body; body.kind = Frame::SEQ; body.stmts = &lp->body;
            lane.stack.push_back(body);
            continue;
         }
         if (f.idx >= f.stmts->size()) {
            // sequence exhausted
            const Stmt* ownerLoop = nullptr;
            if (lane.stack.size() >= 2 && lane.stack[lane.stack.size() - 2].kind == Frame::LOOP)
               ownerLoop = lane.stack[lane.stack.size() - 2].loop;
            lane.stack.pop_back();
            if (ownerLoop) {
               Frame& lf = lane.stack.back();
               if (lf.broken) { lane.stack.pop_back(); continue; }
               if (ownerLoop->update) eval(lane, laneId, *ownerLoop->update);
            }
            continue;
         }
         const Stmt& st = *(*f.stmts)[f.idx++];
         if (st.kind == Stmt::BREAK) {
            // unwind to nearest loop
            while (!lane.stack.empty() && lane.stack.back().kind != Frame::LOOP)
               lane.stack.pop_back();
            if (!lane.stack.empty()) lane.stack.back().broken = true;
            continue;
         }
         if (st.kind == Stmt::BARRIER) {
            lane.parked = true;
            return;
         }
         exec_stmt(lane, laneId, st);
      }
      lane.done = true;
   }

   void exec_stmt(Lane& lane, unsigned laneId, const Stmt& st)
   {
      switch (st.kind) {
      case Stmt::EMPTY:
         if (st.value) eval(lane, laneId, *st.value);
         return;
      case Stmt::DECL:
         lane.vars[st.varName] = st.value ? eval(lane, laneId, *st.value) : Value::mk_u(0);
         return;
      case Stmt::ASSIGN:
         assign_var(lane, laneId, *st.target, eval(lane, laneId, *st.value));
         return;
      case Stmt::ARRAY_COPY: {
         auto& dst = sharedArrays[st.copyDst];
         auto& src = sharedArrays[st.copySrc];
         for (size_t k = 0; k < dst.size() && k < src.size(); k++)
            dst[k] = src[k];
         return;
      }
      case Stmt::MEMFENCE:
         return; // ordering is already exact in the interpreter
      case Stmt::IF:
         if (eval(lane, laneId, *st.value).truthy())
            push_seq(lane, st.thenStmts);
         else if (!st.elseStmts.empty())
            push_seq(lane, st.elseStmts);
         return;
      case Stmt::FOR: {
         Frame f; f.kind = Frame::LOOP; f.loop = &st;
         lane.stack.push_back(f);
         return;
      }
      case Stmt::IMAGE_STORE: {
         // args: image ref (ignored), ivec2 coord, vec4 value
         Value coord = eval(lane, laneId, *st.callArgs[1]);
         Value px = eval(lane, laneId, *st.callArgs[2]);
         int x = coord.kind == Value::VEC ? coord.v[0].as_i() : coord.as_i();
         int y = coord.kind == Value::VEC && coord.v.size() > 1 ? coord.v[1].as_i() : 0;
         if (x < 0 || y < 0 || (unsigned)x >= cfg.imageWidth || (unsigned)y >= cfg.imageHeight) {
            result.ok = false; result.error = "imageStore out of bounds"; return;
         }
         Pixel& p = result.image[(size_t)y * cfg.imageWidth + x];
         if (px.kind == Value::VEC && px.v.size() >= 4) {
            p = {px.v[0].as_f(), px.v[1].as_f(), px.v[2].as_f(), px.v[3].as_f()};
         }
         return;
      }
      case Stmt::BARRIER:
      case Stmt::BREAK:
         return; // handled in step()
      }
   }
};

// ---------------------------------------------------------------------------
// preamble parsing and scheduling

static bool
parse_preamble(Parser& p, Machine& m, unsigned& localSize)
{
   // Skip tokens until `void main`, collecting shared arrays, uniforms, SSBO.
   while (p.tok.kind != Token::END) {
      if (p.tok.kind == Token::IDENT && p.tok.text == "void") {
         p.tok = p.lex.next();
         if (p.tok.kind == Token::IDENT && p.tok.text == "main") {
            p.tok = p.lex.next();
            if (!p.expect(Token::LPAREN, "(") || !p.expect(Token::RPAREN, ")") ||
                !p.expect(Token::LBRACE, "{"))
               return false;
            return true;
         }
         continue;
      }
      if (p.tok.kind == Token::IDENT && p.tok.text == "layout") {
         // capture local_size_x if present before discarding the clause
         std::string layout_text;
         p.tok = p.lex.next(); // layout
         if (p.accept(Token::LPAREN)) {
            int depth = 1;
            while (depth > 0 && p.tok.kind != Token::END) {
               layout_text += p.tok.text + " ";
               if (p.tok.kind == Token::LPAREN) depth++;
               if (p.tok.kind == Token::RPAREN) depth--;
               p.tok = p.lex.next();
            }
            const char* key = "local_size_x";
            size_t k = layout_text.find(key);
            if (k != std::string::npos) {
               size_t eq = layout_text.find('=', k);
               if (eq != std::string::npos) localSize = (unsigned)std::stoul(layout_text.substr(eq + 1));
            }
         }
         continue;
      }
      if (p.tok.kind == Token::IDENT && p.tok.text == "shared") {
         p.tok = p.lex.next();
         if (p.tok.kind != Token::IDENT || p.tok.text != "uint") { p.err = "only shared uint arrays supported"; return false; }
         p.tok = p.lex.next();
         std::string nm = p.tok.text;
         if (p.tok.kind != Token::IDENT) { p.err = "expected shared name"; return false; }
         p.tok = p.lex.next();
         if (!p.expect(Token::LBRACK, "[")) return false;
         unsigned len = 0;
         if (p.tok.kind == Token::NUMBER) { len = (unsigned)std::stoul(p.tok.text); p.tok = p.lex.next(); }
         if (!p.expect(Token::RBRACK, "]") || !p.expect(Token::SEMI, ";")) return false;
         m.sharedArrays[nm].assign(len, 0);
         p.sharedNames.insert(nm);
         continue;
      }
      if (p.tok.kind == Token::IDENT && p.tok.text == "uniform") {
         p.tok = p.lex.next();
         if (p.tok.kind == Token::IDENT &&
             (p.tok.text == "uint" || p.tok.text == "int" || p.tok.text == "bool" ||
              p.tok.text == "float")) {
            std::string ty = p.tok.text;
            p.tok = p.lex.next();
            if (p.tok.kind == Token::IDENT) {
               m.uniformNames.insert(p.tok.text);
               (void)ty;
               p.tok = p.lex.next();
            }
            p.accept(Token::SEMI);
            continue;
         }
         // other uniform forms (images, ...): skip to semicolon, respecting parens
         int depth = 0;
         while (p.tok.kind != Token::END && (p.tok.kind != Token::SEMI || depth > 0)) {
            if (p.tok.kind == Token::LPAREN) depth++;
            if (p.tok.kind == Token::RPAREN) depth--;
            p.tok = p.lex.next();
         }
         p.accept(Token::SEMI);
         continue;
      }
      if (p.tok.kind == Token::IDENT && p.tok.text == "buffer") {
         // skip the whole block declaration (it contains inner semicolons);
         // SSBO element access uses the instance name bb.data[]
         p.tok = p.lex.next();
         int brace = 0;
         while (p.tok.kind != Token::END && (brace > 0 || p.tok.kind != Token::SEMI)) {
            if (p.tok.kind == Token::LBRACE) brace++;
            if (p.tok.kind == Token::RBRACE) brace--;
            p.tok = p.lex.next();
         }
         p.accept(Token::SEMI);
         continue;
      }
      // #version line and anything else: discard one token
      p.tok = p.lex.next();
   }
   p.err = "main() not found";
   return false;
}

Result
run(const std::string& glsl, const Config& config)
{
   Result r;
   Parser parser(glsl);
   unsigned localSize = config.localSize;
   Machine machine(config, r);
   if (!parse_preamble(parser, machine, localSize)) {
      r.error = "bridge preamble: " + parser.err;
      return r;
   }
   if (localSize == 0) localSize = config.localSize;
   machine.laneCount = localSize;
   while (parser.tok.kind != Token::RBRACE && parser.tok.kind != Token::END) {
      auto st = parser.parse_stmt();
      if (!st) { r.error = "bridge parse: " + parser.err; return r; }
      machine.program.push_back(st);
   }
   if (!parser.err.empty()) { r.error = "bridge parse: " + parser.err; return r; }

   machine.ssbo = config.ssboInit;
   r.image.assign((size_t)config.imageWidth * config.imageHeight, Pixel{});
   r.ok = true;

   // Rotating schedules: each run advances lanes from a different start so a
   // barrier that fails to rendezvous would expose a wrong reuse.
   unsigned N = localSize;
   std::vector<Pixel> reference;
   std::vector<uint32_t> refSsbo;
   for (unsigned shift = 0; shift < N && N <= 64; shift++) {
      for (auto& kv : machine.sharedArrays)
         std::fill(kv.second.begin(), kv.second.end(), 0u);
      machine.ssbo = config.ssboInit;
      std::fill(r.image.begin(), r.image.end(), Pixel{});

      std::vector<Machine::Lane> lanes(N);
      for (unsigned li = 0; li < N; li++)
         machine.push_seq(lanes[li], machine.program);

      unsigned done = 0;
      unsigned cursor = shift;
      unsigned guard = 0;
      while (done < N) {
         if (++guard > 100000) { r.ok = false; r.error = "scheduler stuck"; return r; }
         unsigned li = cursor % N;
         cursor++;
         Machine::Lane& lane = lanes[li];
         if (lane.done)
            continue;
         if (lane.parked) {
            // Rendezvous: wait until every lane that is still running has
            // arrived at this same barrier, then release the whole group.
            bool all_in = true;
            for (auto& l : lanes)
               if (!l.parked && !l.done) { all_in = false; break; }
            if (all_in)
               for (auto& l : lanes) l.parked = false;
            continue;
         }
         machine.step(lane, li);
         if (!r.ok) return r;
         if (lane.done)
            done++;
      }
      if (shift == 0) {
         reference = r.image;
         refSsbo = machine.ssbo;
      } else {
         if (r.image != reference) { r.ok = false; r.error = "nondeterministic image across lane schedules"; return r; }
         if (machine.ssbo != refSsbo) { r.ok = false; r.error = "nondeterministic SSBO across lane schedules"; return r; }
      }
   }
   r.ok = true;
   r.ssbo = refSsbo.empty() ? machine.ssbo : refSsbo;
   return r;
}

} // namespace exec_bridge
