#ifndef __SPVM_FORWARD_H__
#define __SPVM_FORWARD_H__

/*
 * Optional forward-mode (analytic directional derivative) support for
 * SPIRV-VM.
 *
 * A spvm_forward object is bound to exactly one spvm_state and carries one
 * to four tangent directions. The primal program is still executed by the
 * ordinary opcode executors; after every executed instruction the VM dispatch
 * loops call spvm_forward_note(), which propagates tangent vectors through
 * the same member-tree / pointer-aliasing structure the primal execution
 * uses. No finite differences, no replay, no second interpreter.
 *
 * Typical usage:
 *
 *   spvm_forward_t fw;
 *   spvm_forward_create(state, 2, &fw);          // 1..4 directions
 *   spvm_state_prepare(state, main_location);
 *   spvm_forward_seed(fw, uniform_id, (spvm_word[]){1}, 1, 0, 1.0f);
 *   spvm_forward_seed(fw, uniform_id, (spvm_word[]){1}, 1, 1, 0.5f);
 *   spvm_state_call_function(state);              // or spvm_state_step_opcode
 *   float d;
 *   spvm_forward_read(fw, output_id, (spvm_word[]){2}, 1, 0, &d);
 *   spvm_forward_destroy(fw);
 *
 * Member paths index the existing spvm_member tree exactly like
 * OpCompositeExtract / OpAccessChain indices: a scalar float32 leaf is
 * reached with path {0}; a struct member is {member_index}; a nested
 * struct/array/vector leaf is a longer index sequence.
 */

#include <spvm/types.h>

#ifdef __cplusplus
extern "C" {
#endif /* __cplusplus */

#define SPVM_FWD_MAX_DIRECTIONS 4

typedef struct spvm_forward* spvm_forward_t;

/* Return codes of the public API. SPVM_FWD_OK (0) means success. */
enum spvm_forward_result {
	SPVM_FWD_OK = 0,
	SPVM_FWD_ERR_NULL = -1,        /* null object / state / output pointer */
	SPVM_FWD_ERR_DIRECTIONS = -2,  /* requested direction count outside 1..4 */
	SPVM_FWD_ERR_BOUND = -3,       /* the state already has a forward object */
	SPVM_FWD_ERR_DIR = -4,         /* direction index outside [0, directions) */
	SPVM_FWD_ERR_ID = -5,          /* result id outside the program bound */
	SPVM_FWD_ERR_PATH = -6,        /* member path out of range / malformed */
	SPVM_FWD_ERR_LEAF = -7,        /* path does not end at a float32 leaf */
	SPVM_FWD_ERR_CONSTANT = -8,    /* seed target is not a variable storage leaf */
	SPVM_FWD_ERR_FAILED = -9       /* a latched unsupported-float error exists */
};

/* Latched differentiation failure (queried with spvm_forward_failure). */
enum spvm_forward_failure {
	SPVM_FWD_NO_FAILURE = 0,
	SPVM_FWD_UNSUPPORTED_FLOAT = 1  /* executed float computation is not differentiated */
};

/*
 * Create a forward object bound to state with `directions` tangent slots
 * (1..SPVM_FWD_MAX_DIRECTIONS). At most one forward object may be bound to a
 * state at a time. On success *out receives the object and SPVM_FWD_OK is
 * returned; on failure *out is left untouched (or set to NULL) and an error
 * code is returned.
 */
int spvm_forward_create(struct spvm_state* state, unsigned directions, spvm_forward_t* out);

/*
 * Destroy the forward object and unbind it from its state. The state itself
 * is not destroyed and keeps working with the ordinary API.
 */
void spvm_forward_destroy(spvm_forward_t fw);

/*
 * Seed one direction of the float32 scalar leaf identified by result id and
 * member index path. `direction` is zero-based. Only variable storage leaves
 * (Input / Uniform / Private / Function / Output) may be seeded; constants
 * and instruction results are rejected. All validation happens before any
 * state is modified, so a failed call leaves existing tangents untouched.
 */
int spvm_forward_seed(spvm_forward_t fw, spvm_word result_id,
	const spvm_word* path, spvm_word path_len,
	unsigned direction, float value);

/*
 * Read the tangent of a float32 scalar leaf for one direction. Works for
 * variables, access chains and SSA result ids. Returns SPVM_FWD_ERR_FAILED
 * while a differentiation failure is latched (see spvm_forward_failure).
 * Leaves without a tangent evaluate to 0.
 */
int spvm_forward_read(spvm_forward_t fw, spvm_word result_id,
	const spvm_word* path, spvm_word path_len,
	unsigned direction, float* out);

/*
 * Clear every tangent and the latched differentiation error. Primal values,
 * the program counter and host bindings are not touched. A new run must
 * re-seed its leaves afterwards.
 */
void spvm_forward_clear(spvm_forward_t fw);

/* Number of directions the object was created with. */
unsigned spvm_forward_directions(spvm_forward_t fw);

/* Latched failure code (SPVM_FWD_NO_FAILURE when everything is supported). */
int spvm_forward_failure(spvm_forward_t fw);
/* Opcode of the instruction that triggered the failure (or -1). */
spvm_word spvm_forward_failure_opcode(spvm_forward_t fw);
/* Executed non-debug instruction count at the failing instruction (or -1). */
spvm_word spvm_forward_failure_instruction(spvm_forward_t fw);
/* Source line reported by OpLine at the failing instruction (or -1). */
spvm_word spvm_forward_failure_line(spvm_forward_t fw);
/* Human readable failure description (static storage, never NULL). */
const char* spvm_forward_failure_text(spvm_forward_t fw);

/*
 * Internal dispatch hook, called by spvm_state_step_opcode() and
 * spvm_state_call_function() after each opcode executor ran. `operands`
 * points at the first operand word of the instruction (the opcode word has
 * already been consumed); `word_count` is the operand word count.
 * No-op when the state has no bound forward object.
 */
void spvm_forward_note(struct spvm_state* state, spvm_word opcode,
	spvm_word word_count, spvm_source operands);

#ifdef __cplusplus
}
#endif /* __cplusplus */

#endif /* __SPVM_FORWARD_H__ */
