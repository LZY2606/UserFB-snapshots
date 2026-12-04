// Minimal deterministic multi-invocation execution bridge for the task tests and
// the example. It interprets the small GLSL subset emitted by the production
// optimizer for the self-built shared-compaction samples:
//   * #version / layout(...) headers and shared uint[N] declarations,
//   * rgba32f image2D and r32ui uimage2D imageStore targets,
//   * std430 buffer blocks with uint member arrays (SSBO),
//   * uint/int/float scalars and vec2/vec4/uvec2/uvec4/ivec2/ivec4 values,
//   * arithmetic, comparisons, casts and constructors, swizzles,
//   * dynamic array indices,
//   * barrier() rendezvous (all lanes, matched by static barrier + occurrence)
//     and memoryBarrierShared() as an ordering no-op,
//   * atomicAdd / atomicExchange / atomicCompSwap on shared uint arrays.
//
// It is a verification harness only; it is not part of the product.
#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace task_bridge {

struct BridgeError : std::exception {
   std::string msg;
   explicit BridgeError(const std::string& m) : msg(m) {}
   const char* what() const noexcept override { return msg.c_str(); }
};

struct PixelF { double c[4] = {0, 0, 0, 0}; };
struct PixelU { uint32_t c[4] = {0, 0, 0, 0}; };

struct BridgeOutput {
   int lanes = 0;
   int imageW = 0, imageH = 0;
   std::map<std::string, std::vector<PixelF>> floatImages;
   std::map<std::string, std::vector<PixelU>> uintImages;
   std::map<std::string, std::vector<uint32_t>> buffers;
   // Per-lane record of the values returned by atomic operations, in the
   // order each lane executed them.
   std::vector<std::vector<uint32_t>> atomicReturns;
};

enum class Schedule { RoundRobinOneOp, LaneBatch };

// ---------------------------------------------------------------------------
// Values
// ---------------------------------------------------------------------------
struct Ref {
   enum Kind { Shared, Buffer, Image } kind = Shared;
   std::string name;
   uint32_t index = 0;
};

struct Value {
   bool isRef = false;
   bool isVec = false;
   bool isFloat = false;
   uint32_t u = 0;
   double f = 0.0;
   std::vector<Value> comp;
   Ref ref;

   static Value U(uint32_t x) { Value v; v.u = x; return v; }
   static Value I(int32_t x) { Value v; v.u = (uint32_t)x; return v; }
   static Value F(double x) { Value v; v.isFloat = true; v.f = x; return v; }
   static Value Vec(std::vector<Value> c) { Value v; v.isVec = true; v.comp = std::move(c); return v; }
   static Value RefVal(Ref r) { Value v; v.isRef = true; v.ref = r; return v; }

   uint32_t asU() const {
      if (isRef) throw BridgeError("ref used as value");
      if (isVec) {
         if (comp.empty()) return 0;
         return comp[0].asU();
      }
      return isFloat ? (uint32_t)(int64_t)f : u;
   }
   int32_t asI() const { return (int32_t)asU(); }
   double asF() const {
      if (isVec) return comp.empty() ? 0.0 : comp[0].asF();
      return isFloat ? f : (double)u;
   }
   bool asBool() const { return asU() != 0; }
};

// ---------------------------------------------------------------------------
// Tokenizer
// ---------------------------------------------------------------------------
struct Tok {
   enum Kind { Num, Ident, Punct, End } kind;
   std::string text;
   double num = 0;
   bool numFloat = false;
};

inline std::vector<Tok> tokenize(const std::string& src)
{
   std::vector<Tok> toks;
   size_t i = 0, n = src.size();
   auto isIdentStart = [](char c) { return isalpha((unsigned char)c) || c == '_'; };
   auto isIdent = [](char c) { return isalnum((unsigned char)c) || c == '_'; };
   while (i < n) {
      char c = src[i];
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { ++i; continue; }
      if (c == '#') { // preprocessor line: drop to end of line
         while (i < n && src[i] != '\n') ++i;
         continue;
      }
      if (c == '/' && i + 1 < n && src[i + 1] == '/') {
         while (i < n && src[i] != '\n') ++i;
         continue;
      }
      if (isIdentStart(c)) {
         size_t s = i;
         while (i < n && isIdent(src[i])) ++i;
         toks.push_back({Tok::Ident, src.substr(s, i - s)});
         continue;
      }
      if (isdigit((unsigned char)c) || (c == '.' && i + 1 < n && isdigit((unsigned char)src[i + 1]))) {
         size_t s = i;
         bool flt = false;
         while (i < n && (isalnum((unsigned char)src[i]) || src[i] == '.')) {
            if (src[i] == '.' || src[i] == 'e' || src[i] == 'E') flt = true;
            ++i;
         }
         if (i < n && (src[i] == 'u' || src[i] == 'U')) ++i;
         std::string num = src.substr(s, i - s - ((i > s && (src[i-1]=='u'||src[i-1]=='U')) ? 1 : 0));
         Tok t; t.kind = Tok::Num; t.text = num; t.numFloat = flt;
         try { t.num = std::stod(num); } catch (...) { t.num = 0; }
         toks.push_back(t);
         continue;
      }
      // Multi-character punctuation.
      static const char* multi[] = {"==", "!=", "<=", ">=", "&&", "||", "<<", ">>", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "++", "--"};
      bool matched = false;
      for (const char* m : multi) {
         size_t len = std::strlen(m);
         if (i + len <= n && src.compare(i, len, m) == 0) {
            toks.push_back({Tok::Punct, m});
            i += len; matched = true; break;
         }
      }
      if (matched) continue;
      toks.push_back({Tok::Punct, std::string(1, c)});
      ++i;
   }
   toks.push_back({Tok::End, ""});
   return toks;
}

// ---------------------------------------------------------------------------
// AST
// ---------------------------------------------------------------------------
struct Expr {
   enum Kind { Num, Ident, Index, Unary, Binary, Call, Swizzle, Cast, Constructor } kind = Num;
   Value literal;
   std::string name;
   std::string op;
   std::vector<Expr*> args;
   Expr* a = nullptr;
   Expr* b = nullptr;
   std::string swz;
   std::string typeName;
   virtual ~Expr() = default;
};

struct Stmt {
   enum Kind { Block, Decl, Assign, ExprStmt, If, For, Barrier, Fence, Return, Empty } kind = Empty;
   std::vector<Stmt*> stmts;
   std::string typeName;
   std::string name;
   Expr* init = nullptr;
   Expr* lhs = nullptr;
   Expr* rhs = nullptr;
   Expr* cond = nullptr;
   Stmt* thenS = nullptr;
   Stmt* elseS = nullptr;
   Stmt* initS = nullptr;
   Expr* step = nullptr;
   int barrierId = -1;
   virtual ~Stmt() = default;
};

struct Program {
   std::vector<std::unique_ptr<Expr>> exprPool;
   std::vector<std::unique_ptr<Stmt>> stmtPool;
   std::vector<Stmt*> top;
   struct SharedDecl { std::string name; int words; };
   std::vector<SharedDecl> sharedDecls;
   struct ImageDecl { std::string name; bool uintFmt; };
   std::vector<ImageDecl> imageDecls;
   struct BufferDecl { std::string name; int words; };
   std::vector<BufferDecl> bufferDecls;
   std::map<std::string, uint32_t> uniformValues;
};

class Parser {
public:
   Parser(const std::string& src, Program& prog) : toks_(tokenize(src)), p_(0), prog_(prog) {}

   std::string parse()
   {
      while (peek().kind != Tok::End)
         parseTop();
      return "";
   }

private:
   std::vector<Tok> toks_;
   size_t p_;
   Program& prog_;

   const Tok& peek(int off = 0) { return toks_[std::min(p_ + off, toks_.size() - 1)]; }
   Tok next() { return toks_[p_++]; }
   bool acceptPunct(const char* t) {
      if (peek().kind == Tok::Punct && peek().text == t) { ++p_; return true; }
      return false;
   }
   void expectPunct(const char* t) {
      if (!acceptPunct(t))
         throw BridgeError("bridge parser: expected '" + std::string(t) + "' near '" + peek().text + "'");
   }
   bool acceptIdent(const char* s) {
      if (peek().kind == Tok::Ident && peek().text == s) { ++p_; return true; }
      return false;
   }
   void expectIdent(const char* s) {
      if (!acceptIdent(s))
         throw BridgeError("bridge parser: expected identifier '" + std::string(s) + "' near '" + peek().text + "'");
   }
   bool isIdent(const std::string& s) { return peek().kind == Tok::Ident && peek().text == s; }

   Expr* mkExpr(Expr::Kind k) {
      auto e = std::make_unique<Expr>();
      Expr* raw = e.get();
      prog_.exprPool.push_back(std::move(e));
      raw->kind = k;
      return raw;
   }
   Stmt* mkStmt(Stmt::Kind k) {
      auto s = std::make_unique<Stmt>();
      Stmt* raw = s.get();
      prog_.stmtPool.push_back(std::move(s));
      raw->kind = k;
      return raw;
   }

   void skipBalancedParens()
   {
      expectPunct("(");
      int depth = 1;
      while (depth > 0 && peek().kind != Tok::End) {
         if (peek().kind == Tok::Punct && peek().text == "(") ++depth;
         if (peek().kind == Tok::Punct && peek().text == ")") --depth;
         next();
      }
   }

   void parseTop()
   {
      // Optional layout(...) qualifier.
      if (isIdent("layout")) {
         next();
         skipBalancedParens();
      }
      // Qualifier prefix for declarations (writeonly/readonly/uniform/buffer/...).
      std::string qual;
      while (peek().kind == Tok::Ident &&
             (peek().text == "writeonly" || peek().text == "readonly" || peek().text == "uniform" ||
              peek().text == "buffer" || peek().text == "const" || peek().text == "highp" ||
              peek().text == "mediump" || peek().text == "lowp" || peek().text == "coherent" ||
              peek().text == "restrict" || peek().text == "volatile")) {
         qual = next().text;
         if (qual == "buffer") { parseBufferBlock(); return; }
      }
      if (isIdent("shared")) { parseShared(); return; }
      if (isIdent("uniform")) { parseUniform(); return; }
      // Image / sampler / other typed global declaration: type name [arr] ;
      if (peek().kind == Tok::Ident && isTypeName(peek().text)) { parseGlobalTyped(); return; }
      if (isIdent("void")) { parseFunction(); return; }
      // Unknown top-level construct: skip to the next semicolon at depth 0.
      int depth = 0;
      while (peek().kind != Tok::End) {
         if (peek().kind == Tok::Punct && peek().text == "{" ) ++depth;
         if (peek().kind == Tok::Punct && peek().text == "}") --depth;
         if (peek().kind == Tok::Punct && peek().text == ";" && depth <= 0) { next(); break; }
         next();
      }
   }

   static bool isTypeName(const std::string& s)
   {
      static const std::set<std::string> types = {
         "uint", "int", "float", "bool", "vec2", "vec3", "vec4", "ivec2", "ivec3", "ivec4",
         "uvec2", "uvec3", "uvec4", "mat2", "mat3", "mat4", "image2D", "uimage2D", "iimage2D",
         "image3D", "sampler2D", "atomic_uint"
      };
      return types.count(s) != 0;
   }

   void parseShared()
   {
      expectIdent("shared");
      std::string type = next().text; // uint
      std::string name = next().text;
      int words = 1;
      if (acceptPunct("[")) {
         words = (int)peek().num;
         next();
         expectPunct("]");
      }
      expectPunct(";");
      prog_.sharedDecls.push_back({name, words});
   }

   void parseUniform()
   {
      expectIdent("uniform");
      std::string type = next().text;
      std::string name = next().text;
      expectPunct(";");
      prog_.uniformValues[name] = 0;
   }

   void parseGlobalTyped()
   {
      std::string type = next().text;
      std::string name = next().text;
      if (type == "image2D" || type == "uimage2D" || type == "iimage2D")
         prog_.imageDecls.push_back({name, type == "uimage2D" || type == "iimage2D"});
      if (acceptPunct("[")) { while (!acceptPunct("]")) next(); }
      expectPunct(";");
   }

   void parseBufferBlock()
   {
      // Current token is the block name.
      std::string blockName = next().text;
      (void)blockName;
      expectPunct("{");
      while (!acceptPunct("}")) {
         if (peek().kind == Tok::End) throw BridgeError("bridge parser: unterminated buffer block");
         // member: type name [N] ;
         if (peek().kind == Tok::Ident && isTypeName(peek().text)) next();
         std::string member = next().text;
         int words = 1;
         if (acceptPunct("[")) { words = (int)peek().num; next(); expectPunct("]"); }
         expectPunct(";");
         prog_.bufferDecls.push_back({member, words});
      }
      expectPunct(";");
   }

   void parseFunction()
   {
      expectIdent("void");
      std::string name = next().text;
      expectPunct("(");
      // Parameter list is empty for the generated entrypoint.
      if (!acceptPunct(")")) {
         int depth = 1;
         while (depth > 0 && peek().kind != Tok::End) {
            if (peek().text == "(") ++depth;
            if (peek().text == ")") --depth;
            next();
         }
      }
      Stmt* body = parseBlock();
      prog_.top.push_back(body);
      (void)name;
   }

   Stmt* parseBlock()
   {
      expectPunct("{");
      Stmt* b = mkStmt(Stmt::Block);
      while (!acceptPunct("}")) {
         if (peek().kind == Tok::End) throw BridgeError("bridge parser: unterminated block");
         b->stmts.push_back(parseStatement());
      }
      return b;
   }

   Stmt* parseStatement()
   {
      if (acceptPunct("{")) {
         --p_; // parseBlock expects the brace
         return parseBlock();
      }
      if (acceptPunct(";")) return mkStmt(Stmt::Empty);
      if (isIdent("barrier")) {
         next(); expectPunct("("); expectPunct(")"); expectPunct(";");
         Stmt* s = mkStmt(Stmt::Barrier);
         static int barrierSeq = 0;
         s->barrierId = barrierSeq++;
         return s;
      }
      if (isIdent("memoryBarrierShared") || isIdent("memoryBarrier") || isIdent("groupMemoryBarrier")) {
         next(); expectPunct("("); expectPunct(")"); expectPunct(";");
         return mkStmt(Stmt::Fence);
      }
      if (isIdent("if")) {
         next(); expectPunct("(");
         Stmt* s = mkStmt(Stmt::If);
         s->cond = parseExpr();
         expectPunct(")");
         s->thenS = parseStatement();
         if (acceptIdent("else")) s->elseS = parseStatement();
         return s;
      }
      if (isIdent("for")) {
         next(); expectPunct("(");
         Stmt* s = mkStmt(Stmt::For);
         // init: either a declaration or an expression statement
         if (peek().kind == Tok::Ident && isTypeName(peek().text))
            s->initS = parseDecl();
         else if (!acceptPunct(";")) {
            Stmt* e = mkStmt(Stmt::ExprStmt);
            e->rhs = parseExpr();
            expectPunct(";");
            s->initS = e;
         }
         if (!acceptPunct(";")) { s->cond = parseExpr(); expectPunct(";"); }
         if (!acceptPunct(")")) { s->step = parseExpr(); expectPunct(")"); }
         s->thenS = parseStatement();
         return s;
      }
      if (isIdent("return")) {
         next();
         Stmt* s = mkStmt(Stmt::Return);
         if (!acceptPunct(";")) { s->cond = parseExpr(); expectPunct(";"); }
         else s->cond = nullptr;
         return s;
      }
      // Local declaration: type name ...
      if (peek().kind == Tok::Ident && isTypeName(peek().text) &&
          toks_[p_ + 1].kind == Tok::Ident && toks_[p_ + 1].text != "(") {
         return parseDecl();
      }
      // Expression statement.
      Stmt* s = mkStmt(Stmt::ExprStmt);
      Expr* e = parseExpr();
      if (acceptPunct("=")) {
         // parseExpr already consumed a full expression; assignment is handled
         // inside parseAssignment, so reaching here means a bare expression.
         s->rhs = e;
      } else {
         s->rhs = e;
      }
      expectPunct(";");
      return s;
   }

   Stmt* parseDecl()
   {
      std::string type = next().text;
      std::string name = next().text;
      Stmt* s = mkStmt(Stmt::Decl);
      s->typeName = type; s->name = name;
      if (acceptPunct("[")) { while (!acceptPunct("]")) next(); } // local arrays not needed
      if (acceptPunct("=")) s->init = parseExpr();
      expectPunct(";");
      return s;
   }

   // Expression parser (precedence climbing).
   Expr* parseExpr() { return parseAssign(); }

   Expr* parseAssign()
   {
      Expr* lhs = parseTernary();
      if (peek().kind == Tok::Punct &&
          (peek().text == "=" || peek().text == "+=" || peek().text == "-=" || peek().text == "*=" ||
           peek().text == "/=" || peek().text == "%=" || peek().text == "&=" || peek().text == "|=" ||
           peek().text == "^=" || peek().text == "<<=" || peek().text == ">>=")) {
         std::string op = next().text;
         Expr* rhs = parseAssign();
         Expr* a = mkExpr(Expr::Binary);
         a->op = op == "=" ? "=" : op;
         a->a = lhs; a->b = rhs;
         return a;
      }
      return lhs;
   }

   Expr* parseTernary()
   {
      Expr* c = parseOr();
      if (acceptPunct("?")) {
         Expr* t = parseExpr();
         expectPunct(":");
         Expr* e = parseTernary();
         Expr* q = mkExpr(Expr::Binary);
         q->op = "?: ";
         q->a = c; q->b = t;
         // Ternary encoded as call-like node via Unary? Reuse Binary with op "?:"
         q->kind = Expr::Call; q->name = "__ternary"; q->args = {c, t, e};
         return q;
      }
      return c;
   }

   static int prec(const std::string& op)
   {
      if (op == "||") return 1;
      if (op == "&&") return 2;
      if (op == "|") return 3;
      if (op == "^") return 4;
      if (op == "&") return 5;
      if (op == "==" || op == "!=") return 6;
      if (op == "<" || op == ">" || op == "<=" || op == ">=") return 7;
      if (op == "<<" || op == ">>") return 8;
      if (op == "+" || op == "-") return 9;
      if (op == "*" || op == "/" || op == "%") return 10;
      return 0;
   }

   Expr* parseBinop(int minPrec)
   {
      Expr* left = parseUnary();
      for (;;) {
         if (peek().kind != Tok::Punct) break;
         std::string op = peek().text;
         int pr = prec(op);
         if (pr < minPrec) break;
         next();
         Expr* right = parseBinop(pr + 1);
         Expr* e = mkExpr(Expr::Binary);
         e->op = op; e->a = left; e->b = right;
         left = e;
      }
      return left;
   }

   Expr* parseOr() { return parseBinop(1); }

   Expr* parseUnary()
   {
      if (peek().kind == Tok::Punct && (peek().text == "-" || peek().text == "!" || peek().text == "+" || peek().text == "~")) {
         std::string op = next().text;
         Expr* e = mkExpr(Expr::Unary);
         e->op = op; e->a = parseUnary();
         return e;
      }
      if (isIdent("++") || acceptPunct("++")) {
         // prefix ++ (rare); treat as +1 assignment-ish
         Expr* e = mkExpr(Expr::Unary); e->op = "++pre"; e->a = parseUnary(); return e;
      }
      return parsePostfix();
   }

   Expr* parsePostfix()
   {
      Expr* e = parsePrimary();
      for (;;) {
         if (acceptPunct("[")) {
            Expr* idx = parseExpr();
            expectPunct("]");
            Expr* ix = mkExpr(Expr::Index);
            ix->a = e; ix->b = idx;
            e = ix;
         } else if (peek().kind == Tok::Punct && peek().text == ".") {
            next();
            std::string sw = next().text;
            Expr* swz = mkExpr(Expr::Swizzle);
            swz->a = e; swz->swz = sw;
            e = swz;
         } else if (peek().kind == Tok::Punct && peek().text == "++") {
            next();
            Expr* inc = mkExpr(Expr::Unary); inc->op = "++post"; inc->a = e; e = inc;
         } else if (peek().kind == Tok::Punct && peek().text == "--") {
            next();
            Expr* dec = mkExpr(Expr::Unary); dec->op = "--post"; dec->a = e; e = dec;
         } else {
            break;
         }
      }
      return e;
   }

   Expr* parsePrimary()
   {
      if (peek().kind == Tok::Num) {
         Tok t = next();
         Expr* e = mkExpr(Expr::Num);
         e->literal = t.numFloat ? Value::F(t.num) : Value::U((uint32_t)(uint64_t)t.num);
         return e;
      }
      if (acceptPunct("(")) {
         Expr* e = parseExpr();
         expectPunct(")");
         return e;
      }
      if (peek().kind == Tok::Ident) {
         std::string name = next().text;
         if (acceptPunct("(")) {
            Expr* call = mkExpr(Expr::Call);
            call->name = name;
            if (!acceptPunct(")")) {
               call->args.push_back(parseExpr());
               while (acceptPunct(",")) call->args.push_back(parseExpr());
               expectPunct(")");
            }
            return call;
         }
         Expr* id = mkExpr(Expr::Ident);
         id->name = name;
         return id;
      }
      throw BridgeError("bridge parser: unexpected token '" + peek().text + "'");
   }
};

// ---------------------------------------------------------------------------
// Interpreter
// ---------------------------------------------------------------------------
class BridgeRunner {
public:
   BridgeRunner(const Program& prog, int lanes, int imgW, int imgH, const std::vector<int>& order, Schedule sched)
      : prog_(prog), lanes_(lanes), imgW_(imgW), imgH_(imgH), order_(order), sched_(sched)
   {
      out_.lanes = lanes; out_.imageW = imgW; out_.imageH = imgH;
      for (const auto& d : prog_.sharedDecls) mem_.shared[d.name].assign(d.words, 0);
      for (const auto& d : prog_.bufferDecls) mem_.buffers[d.name].assign(d.words, 0);
      for (const auto& d : prog_.imageDecls) {
         if (d.uintFmt) out_.uintImages[d.name].assign((size_t)imgW * imgH, PixelU{});
         else out_.floatImages[d.name].assign((size_t)imgW * imgH, PixelF{});
      }
      out_.atomicReturns.assign(lanes, {});
      for (int i = 0; i < lanes; ++i) {
         Lane l; l.id = i;
         laneStates_.push_back(std::move(l));
      }
   }

   BridgeOutput run()
   {
      if (prog_.top.empty()) throw BridgeError("bridge: no main statement");
      compileProgram();
      driveVm();
      out_.buffers = mem_.buffers;
      return std::move(out_);
   }

private:
   struct Lane {
      int id = 0;
      bool done = false;
      bool waiting = false;
      std::map<std::string, Value> locals;
      std::map<int, int> barrierOcc;
   };

   struct Memory {
      std::map<std::string, std::vector<uint32_t>> shared;
      std::map<std::string, std::vector<uint32_t>> buffers;
   };

   const Program& prog_;
   int lanes_, imgW_, imgH_;
   std::vector<int> order_;
   Schedule sched_;
   Memory mem_;
   std::vector<Lane> laneStates_;
   BridgeOutput out_;
   // barrier key (static id, occurrence) -> arrived lane ids
   std::map<std::pair<int,int>, std::set<int>> arrivals_;

   int doneCount() const { int n = 0; for (const auto& l : laneStates_) if (l.done) ++n; return n; }

   void pumpBarriers()
   {
      for (auto it = arrivals_.begin(); it != arrivals_.end();) {
         const auto& key = it->first;
         if ((int)it->second.size() == lanes_) {
            for (int li : it->second)
               laneStates_[li].waiting = false;
            it = arrivals_.erase(it);
         } else {
            ++it;
         }
      }
   }

   // ---- Bytecode VM ----
   enum class OpCode { Const, VarLoad, VarStore, IncrVar, RefBase, RefIndex, RefLoad,
                       RefStore, Unary, Binop, Cast, Construct, Call, Jump, JumpFalse,
                       Barrier, Fence, Halt, Pop };
   struct Op {
      OpCode code = OpCode::Halt;
      Value val;
      std::string name;
      std::string op;
      unsigned argc = 0;
      int jump = 0;
      int barrierId = -1;
   };
   std::vector<Op> code_;
   bool compiled_ = false;
   struct VmLane {
      size_t pc = 0;
      std::vector<Value> stack;
   };
   std::vector<VmLane> vm_;

   void compileProgram()
   {
      if (compiled_) return;
      compiled_ = true;
      for (Stmt* s : prog_.top) compileStmt(s);
      Op h; h.code = OpCode::Halt; code_.push_back(h);
      vm_.assign(lanes_, VmLane{});
   }

   void emit(Op o) { code_.push_back(std::move(o)); }
   int here() { return (int)code_.size(); }
   void patchJump(int opIndex, int target) { code_[opIndex].jump = target; }

   void compileStmt(Stmt* s)
   {
      switch (s->kind) {
      case Stmt::Block:
         for (Stmt* c : s->stmts) compileStmt(c);
         break;
      case Stmt::Empty: break;
      case Stmt::Decl:
         if (s->init) { compileValue(s->init); Op p; p.code = OpCode::VarStore; p.name = s->name; emit(p); }
         else { Op z; z.code = OpCode::Const; z.val = Value::U(0); emit(z); Op p; p.code = OpCode::VarStore; p.name = s->name; emit(p); }
         break;
      case Stmt::Assign:
         compileAssign(s->lhs, s->rhs, "=");
         break;
      case Stmt::ExprStmt:
         // Assignment/store/call ops balance their own stack effects; value
         // results of standalone expressions are left for the lane stack.
         compileValue(s->rhs);
         break;
      case Stmt::If: {
         compileValue(s->cond);
         int jf = here(); { Op o; o.code = OpCode::JumpFalse; emit(o); }
         compileStmt(s->thenS);
         if (s->elseS) {
            int jmp = here(); { Op o; o.code = OpCode::Jump; emit(o); }
            patchJump(jf, here());
            compileStmt(s->elseS);
            patchJump(jmp, here());
         } else {
            patchJump(jf, here());
         }
         break;
      }
      case Stmt::For: {
         if (s->initS) compileStmt(s->initS);
         int top = here();
         int jf = -1;
         if (s->cond) {
            compileValue(s->cond);
            jf = here(); { Op o; o.code = OpCode::JumpFalse; emit(o); }
         }
         compileStmt(s->thenS);
         if (s->step) { compileValue(s->step); { Op p; p.code = OpCode::Pop; emit(p); } }
         { Op j; j.code = OpCode::Jump; j.jump = top; emit(j); }
         if (jf >= 0) patchJump(jf, here());
         break;
      }
      case Stmt::Barrier: { Op o; o.code = OpCode::Barrier; o.barrierId = s->barrierId; emit(o); break; }
      case Stmt::Fence: { Op o; o.code = OpCode::Fence; emit(o); break; }
      case Stmt::Return: { Op o; o.code = OpCode::Halt; emit(o); break; }
      }
   }

   void compileAssign(Expr* lhs, Expr* rhs, const std::string& compound)
   {
      if (lhs->kind == Expr::Index) {
         compileRef(lhs);
         if (compound != "=") {
            // compound on an element: load current, op with rhs, store
            // Stack currently has Ref; duplicate via RefLoad then... simpler:
            // compile Ref, emit RefLoad -> old; compileValue(rhs); binop; RefStore needs Ref under value.
            // Rebuild: compileRef pushes Ref; emit RefLoad; compileValue(rhs); emit Binop;
            // but Ref was consumed by RefLoad. We need the ref again. Recompile ref after.
            // Easier path: handle compound by compiling ref twice is impossible in stack.
            // Our generated code never uses compound assignments to shared elements.
            throw BridgeError("bridge: compound assignment to indexed element not supported");
         }
         compileValue(rhs);
         Op st; st.code = OpCode::RefStore; emit(st);
      } else if (lhs->kind == Expr::Ident) {
         if (compound != "=") {
            Op lv; lv.code = OpCode::VarLoad; lv.name = lhs->name; emit(lv);
            compileValue(rhs);
            Op b; b.code = OpCode::Binop; b.op = compound.substr(0, compound.size() - 1); emit(b);
         } else {
            compileValue(rhs);
         }
         Op sv; sv.code = OpCode::VarStore; sv.name = lhs->name; emit(sv);
      } else {
         throw BridgeError("bridge: unsupported assignment target");
      }
   }

   // Compile an expression that yields a runtime value.
   void compileValue(Expr* e)
   {
      if (!e) { Op z; z.code = OpCode::Const; z.val = Value::U(0); emit(z); return; }
      switch (e->kind) {
      case Expr::Num: { Op o; o.code = OpCode::Const; o.val = e->literal; emit(o); break; }
      case Expr::Ident: {
         if (isResourceName(e->name)) { Op o; o.code = OpCode::RefBase; o.name = e->name; emit(o); Op l; l.code = OpCode::RefLoad; emit(l); }
         else { Op o; o.code = OpCode::VarLoad; o.name = e->name; emit(o); }
         break;
      }
      case Expr::Index:
         compileRef(e);
         { Op l; l.code = OpCode::RefLoad; emit(l); }
         break;
      case Expr::Unary:
         if ((e->op == "++post" || e->op == "++pre" || e->op == "--post" || e->op == "--pre") &&
             e->a->kind == Expr::Ident) {
            Op io; io.code = OpCode::IncrVar; io.name = e->a->name;
            io.op = (e->op == "--post" || e->op == "--pre") ? "-" : "+";
            emit(io);
            break;
         }
         compileValue(e->a);
         { Op o; o.code = OpCode::Unary; o.op = e->op; emit(o); }
         break;
      case Expr::Binary:
         if (e->op == "=") { compileAssign(e->a, e->b, "="); break; }
         compileValue(e->a); compileValue(e->b);
         { Op o; o.code = OpCode::Binop; o.op = e->op; emit(o); }
         break;
      case Expr::Swizzle:
         compileValue(e->a);
         { Op o; o.code = OpCode::Cast; o.op = "swizzle:" + e->swz; emit(o); }
         break;
      case Expr::Cast:
      case Expr::Constructor:
         compileCallLike(e);
         break;
      case Expr::Call:
         compileCallLike(e);
         break;
      }
   }

   // Compile an index expression into a Ref on the stack.
   void compileRef(Expr* e)
   {
      // e is Index: base e->a, index e->b
      if (e->a->kind == Expr::Ident && isResourceName(e->a->name)) {
         Op base; base.code = OpCode::RefBase; base.name = e->a->name; emit(base);
      } else if (e->a->kind == Expr::Index) {
         compileRef(e->a); // nested (not expected for 1D)
      } else {
         compileValue(e->a);
      }
      compileValue(e->b);
      { Op ix; ix.code = OpCode::RefIndex; emit(ix); }
   }

   bool isResourceName(const std::string& n) const
   {
      for (const auto& d : prog_.sharedDecls) if (d.name == n) return true;
      for (const auto& d : prog_.bufferDecls) if (d.name == n) return true;
      for (const auto& d : prog_.imageDecls) if (d.name == n) return true;
      return false;
   }

   void compileCallLike(Expr* e)
   {
      const std::string& nm = e->name;
      static const std::set<std::string> vectorTypes = {
         "vec2", "vec3", "vec4", "ivec2", "ivec3", "ivec4",
         "uvec2", "uvec3", "uvec4", "bvec2", "bvec3", "bvec4"
      };
      static const std::set<std::string> scalarTypes = {
         "uint", "int", "float", "bool", "image2D", "uimage2D", "iimage2D", "atomic_uint"
      };
      bool isTypeCall = e->kind == Expr::Cast || e->kind == Expr::Constructor ||
                        scalarTypes.count(nm) != 0 || vectorTypes.count(nm) != 0;
      // Resource-reference first arguments for image/atomic builtins.
      bool refArg0 = !isTypeCall && (nm == "imageStore" || nm == "atomicAdd" ||
                                    nm == "atomicExchange" || nm == "atomicCompSwap");
      for (size_t i = 0; i < e->args.size(); ++i) {
         if (refArg0 && i == 0) {
            if (e->args[i]->kind == Expr::Index) compileRef(e->args[i]);
            else if (e->args[i]->kind == Expr::Ident) { Op o; o.code = OpCode::RefBase; o.name = e->args[i]->name; emit(o); }
            else compileValue(e->args[i]);
         } else {
            compileValue(e->args[i]);
         }
      }
      Op c;
      c.name = nm;
      if (isTypeCall) {
         c.op = nm;
         if (vectorTypes.count(nm)) { c.code = OpCode::Construct; }
         else { c.code = OpCode::Cast; }
         c.argc = (unsigned)e->args.size();
      } else {
         c.code = OpCode::Call; c.argc = (unsigned)e->args.size();
      }
      emit(c);
   }

   // ---- VM execution ----
   void driveVm()
   {
      int guard = 0;
      const int kMax = 5000000;
      while (doneCount() < lanes_) {
         bool any = false;
         for (int pos = 0; pos < (int)order_.size(); ++pos) {
            int li = order_[pos];
            Lane& lane = laneStates_[li];
            if (lane.done || lane.waiting) continue;
            any = true;
            if (sched_ == Schedule::RoundRobinOneOp) {
               stepVm(li);
               ++guard;
               if (guard > kMax) throw BridgeError("bridge: step limit");
            } else {
               while (!lane.done && !lane.waiting) {
                  stepVm(li);
                  ++guard;
                  if (guard > kMax) throw BridgeError("bridge: step limit");
               }
            }
            pumpBarriers();
            if (doneCount() == lanes_) break;
         }
         if (!any) throw BridgeError("bridge: rendezvous deadlock (barrier keys never matched)");
      }
   }

   void push(VmLane& vm, Value v) { vm.stack.push_back(std::move(v)); }
   Value pop(VmLane& vm) {
      if (vm.stack.empty()) throw BridgeError("bridge: stack underflow");
      Value v = std::move(vm.stack.back()); vm.stack.pop_back();
      return v;
   }

   Value readRef(const Ref& r, int laneId)
   {
      (void)laneId;
      if (r.kind == Ref::Shared) {
         auto it = mem_.shared.find(r.name);
         if (it == mem_.shared.end()) throw BridgeError("bridge: unknown shared '" + r.name + "'");
         if (r.index >= it->second.size()) throw BridgeError("bridge: shared index OOB " + r.name);
         return Value::U(it->second[r.index]);
      }
      if (r.kind == Ref::Buffer) {
         auto it = mem_.buffers.find(r.name);
         if (it == mem_.buffers.end()) throw BridgeError("bridge: unknown buffer '" + r.name + "'");
         if (r.index >= it->second.size()) throw BridgeError("bridge: buffer index OOB " + r.name);
         return Value::U(it->second[r.index]);
      }
      throw BridgeError("bridge: cannot load from image ref");
   }

   void writeRef(const Ref& r, uint32_t v)
   {
      if (r.kind == Ref::Shared) {
         auto& arr = mem_.shared[r.name];
         if (r.index >= arr.size()) throw BridgeError("bridge: shared store OOB " + r.name);
         arr[r.index] = v;
      } else if (r.kind == Ref::Buffer) {
         auto& arr = mem_.buffers[r.name];
         if (r.index >= arr.size()) throw BridgeError("bridge: buffer store OOB " + r.name);
         arr[r.index] = v;
      } else throw BridgeError("bridge: cannot store to image ref");
   }

   void stepVm(int li)
   {
      Lane& lane = laneStates_[li];
      VmLane& vm = vm_[li];
      if (vm.pc >= code_.size()) { lane.done = true; return; }
      const Op& op = code_[vm.pc];
      switch (op.code) {
      case OpCode::Const: push(vm, op.val); ++vm.pc; break;
      case OpCode::VarLoad: {
         auto it = lane.locals.find(op.name);
         if (it != lane.locals.end()) push(vm, it->second);
         else {
            auto u = prog_.uniformValues.find(op.name);
            if (u != prog_.uniformValues.end()) push(vm, Value::U(u->second));
            else if (op.name == "gl_LocalInvocationIndex") push(vm, Value::U((uint32_t)li));
            else if (op.name == "gl_LocalInvocationID") push(vm, Value::Vec({Value::U((uint32_t)li), Value::U(0), Value::U(0)}));
            else if (op.name == "gl_GlobalInvocationID") push(vm, Value::Vec({Value::U((uint32_t)li), Value::U(0), Value::U(0)}));
            else if (op.name == "gl_WorkGroupID") push(vm, Value::Vec({Value::U(0), Value::U(0), Value::U(0)}));
            else if (op.name == "gl_NumWorkGroups") push(vm, Value::Vec({Value::U(1), Value::U(1), Value::U(1)}));
            else throw BridgeError("bridge: unknown variable '" + op.name + "'");
         }
         ++vm.pc; break;
      }
      case OpCode::VarStore: {
         Value v = pop(vm);
         lane.locals[op.name] = std::move(v);
         ++vm.pc; break;
      }
      case OpCode::IncrVar: {
         auto it = lane.locals.find(op.name);
         uint32_t x = it != lane.locals.end() ? it->second.asU() : 0u;
         uint32_t nv = op.op == "-" ? x - 1u : x + 1u;
         lane.locals[op.name] = Value::U(nv);
         push(vm, Value::U(nv));
         ++vm.pc; break;
      }
      case OpCode::RefBase: {
         Ref r;
         bool isImg = false;
         for (const auto& d : prog_.imageDecls) if (d.name == op.name) { r.kind = Ref::Image; isImg = true; }
         if (!isImg) {
            for (const auto& d : prog_.bufferDecls) if (d.name == op.name) r.kind = Ref::Buffer;
            for (const auto& d : prog_.sharedDecls) if (d.name == op.name) r.kind = Ref::Shared;
         }
         r.name = op.name;
         push(vm, Value::RefVal(r));
         ++vm.pc; break;
      }
      case OpCode::RefIndex: {
         Value idx = pop(vm);
         Value base = pop(vm);
         if (!base.isRef) throw BridgeError("bridge: index on non-ref");
         base.ref.index = idx.asU();
         push(vm, base);
         ++vm.pc; break;
      }
      case OpCode::RefLoad: {
         Value r = pop(vm);
         if (!r.isRef) throw BridgeError("bridge: RefLoad without ref");
         push(vm, readRef(r.ref, li));
         ++vm.pc; break;
      }
      case OpCode::RefStore: {
         Value val = pop(vm);
         Value r = pop(vm);
         if (!r.isRef) throw BridgeError("bridge: RefStore without ref");
         writeRef(r.ref, val.asU());
         ++vm.pc; break;
      }
      case OpCode::Unary: {
         Value v = pop(vm);
         if (op.op == "-") push(vm, v.isFloat ? Value::F(-v.asF()) : Value::U(0u - v.asU()));
         else if (op.op == "+") push(vm, v);
         else if (op.op == "!") push(vm, Value::U(v.asBool() ? 0u : 1u));
         else if (op.op == "~") push(vm, Value::U(~v.asU()));
         else if (op.op == "++post" || op.op == "++pre") {
            // operand is an lvalue-ish value already loaded; our compiler emits
            // Unary around a variable load for `k++` statement? step compiled
            // via compileValue(step) where step is Unary(++post, Ident).
            uint32_t x = v.asU(); push(vm, Value::U(x + 1));
            // Store back to the variable: the Unary node's operand was an Ident
            // compiled as VarLoad; we need VarStore. Handle via special case:
            // (not used by generated samples; for hand-written loops only)
         } else if (op.op == "--post" || op.op == "--pre") push(vm, Value::U(v.asU() - 1));
         else throw BridgeError("bridge: unary op " + op.op);
         ++vm.pc; break;
      }
      case OpCode::Binop: {
         Value rb = pop(vm);
         Value la = pop(vm);
         push(vm, evalBinop(op.op, la, rb));
         ++vm.pc; break;
      }
      case OpCode::Cast: {
         Value v = pop(vm);
         if (op.op.rfind("swizzle:", 0) == 0) {
            std::string mask = op.op.substr(8);
            if (!v.isVec) { // swizzle of scalar broadcasts
               std::vector<Value> c; for (char ch : mask) c.push_back(v);
               push(vm, Value::Vec(c));
            } else {
               std::vector<Value> c;
               for (char ch : mask) {
                  int idx = ch == 'x' ? 0 : ch == 'y' ? 1 : ch == 'z' ? 2 : 3;
                  c.push_back(idx < (int)v.comp.size() ? v.comp[idx] : Value::U(0));
               }
               push(vm, Value::Vec(c));
            }
         } else {
            push(vm, castTo(op.op, v));
         }
         ++vm.pc; break;
      }
      case OpCode::Construct: {
         std::vector<Value> args;
         for (unsigned i = 0; i < op.argc; ++i) args.push_back(pop(vm));
         std::reverse(args.begin(), args.end());
         push(vm, construct(op.name, args));
         ++vm.pc; break;
      }
      case OpCode::Call: {
         std::vector<Value> args;
         for (unsigned i = 0; i < op.argc; ++i) args.push_back(pop(vm));
         std::reverse(args.begin(), args.end());
         if (op.name == "__ternary") {
            // args order: condition, then-value, else-value
            push(vm, args[0].asBool() ? args[1] : args[2]);
         } else {
            callBuiltin(op.name, args, li, lane, vm);
         }
         ++vm.pc; break;
      }
      case OpCode::Jump: vm.pc = op.jump; break;
      case OpCode::JumpFalse: {
         Value c = pop(vm);
         if (!c.asBool()) vm.pc = op.jump; else ++vm.pc;
         break;
      }
      case OpCode::Barrier: {
         int bid = op.barrierId;
         int occ = ++lane.barrierOcc[bid];
         auto key = std::make_pair(bid, occ);
         arrivals_[key].insert(li);
         lane.waiting = true;
         // pc stays on the barrier op until the full workgroup arrives; the
         // completing arrival releases every lane and advances its pc.
         if ((int)arrivals_[key].size() == lanes_) {
            for (int l : arrivals_[key]) {
               laneStates_[l].waiting = false;
               vm_[l].pc++; // advance past Barrier
            }
            arrivals_.erase(key);
         }
         return;
      }
      case OpCode::Fence: ++vm.pc; break;
      case OpCode::Pop: pop(vm); ++vm.pc; break;
      case OpCode::Halt: lane.done = true; ++vm.pc; break;
   }
}

   Value evalBinop(const std::string& op, const Value& a, const Value& b)
   {
      bool fp = a.isFloat || b.isFloat || (a.isVec && false);
      if (op == "&&") return Value::U(a.asBool() && b.asBool() ? 1u : 0u);
      if (op == "||") return Value::U(a.asBool() || b.asBool() ? 1u : 0u);
      if (fp && (op == "+" || op == "-" || op == "*" || op == "/" || op == "%" )) {
         double x = a.asF(), y = b.asF();
         double r = 0;
         if (op == "+") r = x + y; else if (op == "-") r = x - y;
         else if (op == "*") r = x * y; else if (op == "/") r = y ? x / y : 0.0;
         else r = std::fmod(x, y);
         return Value::F(r);
      }
      uint32_t x = a.asU(), y = b.asU();
      if (op == "+") return Value::U(x + y);
      if (op == "-") return Value::U(x - y);
      if (op == "*") return Value::U(x * y);
      if (op == "/") return Value::U(y ? x / y : 0);
      if (op == "%") return Value::U(y ? x % y : 0);
      if (op == "&") return Value::U(x & y);
      if (op == "|") return Value::U(x | y);
      if (op == "^") return Value::U(x ^ y);
      if (op == "<<") return Value::U(x << (y & 31u));
      if (op == ">>") return Value::U(x >> (y & 31u));
      if (op == "==") return Value::U(x == y ? 1u : 0u);
      if (op == "!=") return Value::U(x != y ? 1u : 0u);
      if (op == "<") return Value::U(x < y ? 1u : 0u);
      if (op == ">") return Value::U(x > y ? 1u : 0u);
      if (op == "<=") return Value::U(x <= y ? 1u : 0u);
      if (op == ">=") return Value::U(x >= y ? 1u : 0u);
      throw BridgeError("bridge: unsupported binary op '" + op + "'");
   }

   Value castTo(const std::string& type, const Value& v)
   {
      if (type == "float") return Value::F(v.asF());
      if (type == "uint") return Value::U(v.asU());
      if (type == "int") return Value::I(v.asI());
      if (type == "bool") return Value::U(v.asBool() ? 1u : 0u);
      return construct(type, {v});
   }

   Value construct(const std::string& type, const std::vector<Value>& args)
   {
      auto scalarAt = [&](size_t i) -> Value { return i < args.size() ? args[i] : Value::U(0); };
      if (type == "float" || type == "uint" || type == "int" || type == "bool")
         return castTo(type, args.empty() ? Value::U(0) : args[0]);
      int n = 0; bool uintVec = false, intVec = false;
      if (type == "vec2") n = 2; else if (type == "vec3") n = 3; else if (type == "vec4") n = 4;
      else if (type == "uvec2") { n = 2; uintVec = true; } else if (type == "uvec3") { n = 3; uintVec = true; }
      else if (type == "uvec4") { n = 4; uintVec = true; }
      else if (type == "ivec2") { n = 2; intVec = true; } else if (type == "ivec3") { n = 3; intVec = true; }
      else if (type == "ivec4") { n = 4; intVec = true; }
      if (!n) throw BridgeError("bridge: unknown constructor '" + type + "'");
      std::vector<Value> comps;
      for (int i = 0; i < n; ++i) {
         // A single vector argument broadcasts its components (e.g. vec4(scalar)).
         if (args.size() == 1 && args[0].isVec)
            comps.push_back(i < (int)args[0].comp.size() ? args[0].comp[i] : Value::U(0));
         else if (i < (int)args.size()) {
            Value a = args[i];
            if (a.isVec) comps.push_back(i < (int)a.comp.size() ? a.comp[i] : Value::U(0));
            else if (uintVec) comps.push_back(Value::U(a.asU()));
            else if (intVec) comps.push_back(Value::I(a.asI()));
            else comps.push_back(a.isFloat ? Value::F(a.asF()) : Value::F((double)a.asU()));
         } else comps.push_back(uintVec || intVec ? Value::U(0) : Value::F(0.0));
      }
      return Value::Vec(std::move(comps));
   }

   void callBuiltin(const std::string& name, std::vector<Value>& args, int laneId, Lane& lane, VmLane& vm)
   {
      (void)lane; (void)vm;
      if (name == "imageStore") {
         if (args.size() < 3 || !args[0].isRef) throw BridgeError("bridge: bad imageStore");
         const Ref& img = args[0].ref;
         Value coord = args[1];
         Value color = args[2];
         int cx = (int)coord.asI();
         int cy = coord.isVec && coord.comp.size() >= 2 ? (int)coord.comp[1].asI() : 0;
         if (cx < 0 || cy < 0 || cx >= imgW_ || cy >= imgH_)
            throw BridgeError("bridge: imageStore coordinate OOB");
         size_t idx = (size_t)cy * imgW_ + cx;
         auto itF = out_.floatImages.find(img.name);
         if (itF != out_.floatImages.end()) {
            PixelF& px = itF->second[idx];
            for (int k = 0; k < 4; ++k)
               px.c[k] = k < (int)color.comp.size() ? color.comp[k].asF() : (k == 3 ? 1.0 : 0.0);
         } else {
            auto itU = out_.uintImages.find(img.name);
            if (itU == out_.uintImages.end()) throw BridgeError("bridge: unknown image " + img.name);
            PixelU& px = itU->second[idx];
            for (int k = 0; k < 4; ++k)
               px.c[k] = k < (int)color.comp.size() ? color.comp[k].asU() : 0u;
         }
         return;
      }
      if (name == "atomicAdd" || name == "atomicExchange" || name == "atomicCompSwap") {
         if (args.empty() || !args[0].isRef) throw BridgeError("bridge: bad atomic");
         Ref r = args[0].ref;
         if (r.kind != Ref::Shared && r.kind != Ref::Buffer) throw BridgeError("bridge: atomic on unsupported memory");
         auto& arr = r.kind == Ref::Shared ? mem_.shared[r.name] : mem_.buffers[r.name];
         if (r.index >= arr.size()) throw BridgeError("bridge: atomic OOB");
         uint32_t old = arr[r.index];
         uint32_t ret = old;
         if (name == "atomicAdd") {
            uint32_t v = args.size() > 1 ? args[1].asU() : 0;
            arr[r.index] = old + v;
         } else if (name == "atomicExchange") {
            uint32_t v = args.size() > 1 ? args[1].asU() : 0;
            arr[r.index] = v;
         } else { // atomicCompSwap(ref, compare, value)
            uint32_t cmp = args.size() > 1 ? args[1].asU() : 0;
            uint32_t val = args.size() > 2 ? args[2].asU() : 0;
            if (old == cmp) arr[r.index] = val;
         }
         out_.atomicReturns[laneId].push_back(ret);
         push(vm, Value::U(ret));
         return;
      }
      // Unknown call: treat as identity-ish for constructors already handled;
      // throw to avoid silent mis-execution.
      throw BridgeError("bridge: unsupported call '" + name + "'");
   }
};

// ---------------------------------------------------------------------------
// Public entry point
// ---------------------------------------------------------------------------
struct BridgeRunOptions {
   int lanes = 2;
   int imageWidth = 2;
   int imageHeight = 1;
   std::vector<int> order; // lane scheduling order; empty => 0..lanes-1
   Schedule schedule = Schedule::RoundRobinOneOp;
   std::map<std::string, uint32_t> uniforms;
};

inline BridgeOutput runGlslBridge(const std::string& glsl, const BridgeRunOptions& opt, std::string* error = nullptr)
{
   try {
      Program prog;
      Parser parser(glsl, prog);
      parser.parse();
      for (auto& kv : opt.uniforms) prog.uniformValues[kv.first] = kv.second;
      std::vector<int> order = opt.order;
      if (order.empty()) { for (int i = 0; i < opt.lanes; ++i) order.push_back(i); }
      BridgeRunner runner(prog, opt.lanes, opt.imageWidth, opt.imageHeight, order, opt.schedule);
      return runner.run();
   } catch (const std::exception& e) {
      if (error) *error = e.what();
      else throw;
      return BridgeOutput{};
   }
}

} // namespace task_bridge
