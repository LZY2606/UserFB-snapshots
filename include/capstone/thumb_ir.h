#ifndef CAPSTONE_THUMB_IR_H
#define CAPSTONE_THUMB_IR_H

/* Capstone Disassembly Engine */
/* Symbolic expression-graph lifting for a small, fixed subset of Thumb. */

#ifdef __cplusplus
extern "C" {
#endif

#include "capstone.h"

/* ===================================================================== */
/* Status codes                                                          */
/* ===================================================================== */

typedef enum tir_status {
	TIR_OK = 0,
	TIR_ERR_NOMEM,		///< allocation failed while building or evaluating
	TIR_ERR_TRUNCATED,	///< input ends in the middle of an instruction
	TIR_ERR_BAD_ENCODING, ///< undecodable / illegal instruction encoding
	TIR_ERR_UNSUPPORTED, ///< instruction or operand form is not in the liftable subset
	TIR_ERR_IT_NESTED,	///< an IT instruction appears inside another IT block
	TIR_ERR_IT_UNCLOSED, ///< input ends before an IT block is finished
	TIR_ERR_ADDR_WRAP,	///< a four-byte access crosses the 32-bit address wrap
	TIR_ERR_READ_FAILED, ///< the entry-memory read8 callback reported failure
	TIR_ERR_ARGUMENT	///< invalid API argument
} tir_status_t;

/// Details attached to a failed cs_thumb_ir_lift() call.
typedef struct cs_thumb_ir_lift_error {
	tir_status_t status;
	/// Address of the instruction that triggered the error. For TIR_ERR_IT_UNCLOSED
	/// this is the address immediately after the last decoded byte.
	uint32_t address;
} cs_thumb_ir_lift_error;

/* ===================================================================== */
/* Node kinds and types                                                  */
/* ===================================================================== */

/// Scalar nodes are 32-bit or 1-bit; memory nodes model the whole
/// 32-bit byte address space.
typedef enum tir_type {
	TIR_TYPE_INVALID = 0,
	TIR_TYPE_I1,	///< one-bit predicate / flag, carried as 0 or 1
	TIR_TYPE_I32,	///< 32-bit bit-vector
	TIR_TYPE_MEM	///< whole 32-bit byte-addressable memory
} tir_type_t;

/// Operation performed by a node.
///
/// Leaf nodes:
///   TIR_OP_ENTRY_REG, TIR_OP_ENTRY_FLAG, TIR_OP_ENTRY_MEM, TIR_OP_CONST
/// 32-bit bit-vector algebra (wrapping where arithmetic):
///   ADD, SUB, AND, OR, XOR, SHL, LSR
/// 1-bit algebra (operands are TIR_TYPE_I1, result is TIR_TYPE_I1):
///   NOT1, AND1, OR1, XOR1
/// Flag derivation (32-bit inputs, 1-bit output):
///   IS_ZERO, SIGN_BIT, CARRY_ADD, NOBORROW_SUB, OVERFLOW_ADD, OVERFLOW_SUB
/// Memory and selection:
///   EXTRACT_BYTE, LOAD8, STORE8, SELECT
typedef enum tir_op {
	TIR_OP_INVALID = 0,
	TIR_OP_ENTRY_REG,	 ///< leaf: symbolic entry register, identity in entry_reg
	TIR_OP_ENTRY_FLAG,	 ///< leaf: symbolic entry flag, identity in entry_flag
	TIR_OP_ENTRY_MEM,	 ///< leaf: symbolic entry byte memory
	TIR_OP_CONST,		 ///< leaf: literal in constant (i32 or 0/1 for i1)
	TIR_OP_ADD,			 ///< i32 + i32, wraps modulo 2^32
	TIR_OP_SUB,			 ///< i32 - i32, wraps modulo 2^32
	TIR_OP_AND,			 ///< bitwise i32
	TIR_OP_OR,			 ///< bitwise i32
	TIR_OP_XOR,			 ///< bitwise i32
	TIR_OP_SHL,			 ///< left shift by a constant amount (constant field)
	TIR_OP_LSR,			 ///< logical right shift by a constant amount (constant field)
	TIR_OP_NOT1,		 ///< i1 logical not, 1 child
	TIR_OP_AND1,		 ///< i1 and
	TIR_OP_OR1,			 ///< i1 or
	TIR_OP_XOR1,		 ///< i1 exclusive or
	TIR_OP_IS_ZERO,		 ///< i32 == 0 -> i1
	TIR_OP_SIGN_BIT,	 ///< bit 31 of i32 -> i1
	TIR_OP_CARRY_ADD,	 ///< unsigned carry out of an i32 add -> i1
	TIR_OP_NOBORROW_SUB, ///< no-borrow (C) of an i32 sub -> i1
	TIR_OP_OVERFLOW_ADD, ///< signed overflow of an i32 add -> i1
	TIR_OP_OVERFLOW_SUB, ///< signed overflow of an i32 sub -> i1
	TIR_OP_EXTRACT_BYTE, ///< byte constant-index of an i32 word, zero extended
	TIR_OP_LOAD8,		 ///< children: memory, address(i32); result i32 in 0..255
	TIR_OP_STORE8,		 ///< children: memory, address(i32), byte(i32); result memory
	TIR_OP_SELECT		 ///< children: cond(i1), taken value, not-taken value
} tir_op_t;

/// Flag ordering used everywhere in this API: N, Z, C, V.
typedef enum tir_flag {
	TIR_FLAG_N = 0,
	TIR_FLAG_Z = 1,
	TIR_FLAG_C = 2,
	TIR_FLAG_V = 3
} tir_flag_t;

/// Public, value-type description of one graph node. Node ids are array
/// indices; every child id is smaller than the id of its user, so the
/// node array is already in topological order.
typedef struct cs_thumb_ir_node {
	uint32_t id;
	tir_op_t op;
	tir_type_t type;
	uint8_t child_count;
	uint32_t child[4]; ///< valid slots are 0 .. child_count-1
	/// Literal for TIR_OP_CONST; shift amount for SHL/LSR; byte index
	/// (0..3) for EXTRACT_BYTE. Zero for every other op.
	uint32_t constant;
	/// Entry register index 0..12 for TIR_OP_ENTRY_REG, else -1.
	int entry_reg;
	/// Entry flag index (see tir_flag_t) for TIR_OP_ENTRY_FLAG, else -1.
	int entry_flag;
} cs_thumb_ir_node;

/// Opaque lifted graph. It owns all its storage and keeps no reference to
/// the input bytes or any cs_insn after cs_thumb_ir_lift() returns.
typedef struct cs_thumb_ir cs_thumb_ir;

/// Per-instruction record: where the instruction lives, the predicate node
/// evaluated against the flag version current just before it runs, and the
/// root ids in force immediately after it.
typedef struct cs_thumb_ir_insn {
	uint32_t address;
	uint16_t size;
	uint32_t cond_node; ///< TIR_TYPE_I1 node; constant 1 for unconditional insns
	uint32_t reg_root[13];	///< r0..r12 roots after this instruction
	uint32_t flag_root[4];	///< N,Z,C,V roots after this instruction
	uint32_t mem_root;		///< memory root after this instruction
} cs_thumb_ir_insn;

/* ===================================================================== */
/* Lifting, inspection, release                                          */
/* ===================================================================== */

/**
 * Lift one little-endian Thumb fragment into an expression DAG.
 *
 * Decoding uses an internal CS_ARCH_ARM / CS_MODE_THUMB handle with
 * CS_OPT_DETAIL on and skipdata off. The machine code is never executed and
 * its bytes are never read as data: r0..r12, N/Z/C/V and the entry memory
 * are all symbolic inputs.
 *
 * On success returns TIR_OK and stores a freshly allocated graph in *out.
 * On failure returns a non-zero status, sets *out to NULL, and (when err is
 * not NULL) fills *err with the status and the relevant instruction address.
 * A partial graph is never published. An empty input fragment succeeds and
 * yields a graph whose roots are the entry leaves.
 */
CAPSTONE_EXPORT
tir_status_t CAPSTONE_API cs_thumb_ir_lift(const uint8_t *code, size_t code_size,
		uint32_t start_address, cs_thumb_ir **out, cs_thumb_ir_lift_error *err);

/// Release a graph returned by cs_thumb_ir_lift(). NULL is allowed.
CAPSTONE_EXPORT
void CAPSTONE_API cs_thumb_ir_free(cs_thumb_ir *graph);

/// Number of nodes in the graph.
CAPSTONE_EXPORT
uint32_t CAPSTONE_API cs_thumb_ir_node_count(const cs_thumb_ir *graph);

/// Copy the description of node @id into *node. Returns TIR_OK or
/// TIR_ERR_ARGUMENT for an out-of-range id / NULL pointer.
CAPSTONE_EXPORT
tir_status_t CAPSTONE_API cs_thumb_ir_get_node(const cs_thumb_ir *graph, uint32_t id,
		cs_thumb_ir_node *node);

/// Number of decoded instructions represented by the graph.
CAPSTONE_EXPORT
uint32_t CAPSTONE_API cs_thumb_ir_insn_count(const cs_thumb_ir *graph);

/// Copy the per-instruction record @idx (0 .. insn_count-1) into *insn.
CAPSTONE_EXPORT
tir_status_t CAPSTONE_API cs_thumb_ir_get_insn(const cs_thumb_ir *graph, uint32_t idx,
		cs_thumb_ir_insn *insn);

/// Final result roots.
CAPSTONE_EXPORT
uint32_t CAPSTONE_API cs_thumb_ir_reg_root(const cs_thumb_ir *graph, uint8_t reg_index);
CAPSTONE_EXPORT
uint32_t CAPSTONE_API cs_thumb_ir_flag_root(const cs_thumb_ir *graph, uint8_t flag_index);
CAPSTONE_EXPORT
uint32_t CAPSTONE_API cs_thumb_ir_mem_root(const cs_thumb_ir *graph);

/// Entry leaf ids (symbolic inputs).
CAPSTONE_EXPORT
uint32_t CAPSTONE_API cs_thumb_ir_entry_reg_node(const cs_thumb_ir *graph, uint8_t reg_index);
CAPSTONE_EXPORT
uint32_t CAPSTONE_API cs_thumb_ir_entry_flag_node(const cs_thumb_ir *graph, uint8_t flag_index);
CAPSTONE_EXPORT
uint32_t CAPSTONE_API cs_thumb_ir_entry_mem_node(const cs_thumb_ir *graph);

/* ===================================================================== */
/* Evaluation                                                            */
/* ===================================================================== */

/**
 * Read one entry-memory byte. Return 0 on success and store the byte in
 * *value; return non-zero to make the evaluation fail with TIR_ERR_READ_FAILED.
 * The callback is only invoked for bytes that no lifted store has covered,
 * and only when a taken load actually needs them.
 */
typedef int (CAPSTONE_API *cs_thumb_ir_read8_cb)(void *user_data, uint32_t address,
		uint8_t *value);

/// Concrete inputs for one evaluation. A graph may be evaluated any number
/// of times with different inputs; nothing is cached between calls.
typedef struct cs_thumb_ir_input {
	uint32_t regs[13]; ///< entry values of r0..r12
	int flags[4];	  ///< entry N,Z,C,V: nonzero means set
	cs_thumb_ir_read8_cb read8; ///< entry-memory reader, called lazily
	void *read8_user;
} cs_thumb_ir_input;

/**
 * Evaluate any scalar (i32 or i1) node. An i1 result is reported as 0 or 1.
 * Selection nodes evaluate their condition first and never force the
 * unselected branch, so predicated-off loads do not call read8.
 */
CAPSTONE_EXPORT
tir_status_t CAPSTONE_API cs_thumb_ir_eval_scalar(const cs_thumb_ir *graph, uint32_t node_id,
		const cs_thumb_ir_input *input, uint32_t *value);

/// Evaluate a final register root (reg_index 0..12).
CAPSTONE_EXPORT
tir_status_t CAPSTONE_API cs_thumb_ir_eval_reg(const cs_thumb_ir *graph, uint8_t reg_index,
		const cs_thumb_ir_input *input, uint32_t *value);

/// Evaluate a final flag root (flag_index 0..3). The result is 0 or 1.
CAPSTONE_EXPORT
tir_status_t CAPSTONE_API cs_thumb_ir_eval_flag(const cs_thumb_ir *graph, uint8_t flag_index,
		const cs_thumb_ir_input *input, int *value);

/**
 * Evaluate the final memory at @address by walking the store chain. Only
 * bytes still backed by entry memory trigger read8; a failing callback
 * produces TIR_ERR_READ_FAILED. The caller's memory is never written.
 */
CAPSTONE_EXPORT
tir_status_t CAPSTONE_API cs_thumb_ir_eval_byte(const cs_thumb_ir *graph, uint32_t address,
		const cs_thumb_ir_input *input, uint8_t *value);

/// Human-readable description of a status code (never NULL).
CAPSTONE_EXPORT
const char *CAPSTONE_API cs_thumb_ir_strerror(tir_status_t status);

#ifdef __cplusplus
}
#endif

#endif
