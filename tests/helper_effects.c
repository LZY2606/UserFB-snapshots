// Copyright (c) 2026 uBPF contributors
// SPDX-License-Identifier: Apache-2.0

/*
 * Regression tests for the safe-profile helper effects contract
 * (ubpf_register_safe_helper_effects). The programs are deliberately small
 * hand-assembled eBPF sequences; violating helpers only increment counters and
 * return, they never dereference invalid host pointers.
 */

#include "task_support/check.h"
#include "ubpf.h"
#include "../vm/ebpf.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HELPER_FULL_WRITE 1u
#define HELPER_PREFIX_WRITE 2u
#define HELPER_IDENTITY_RW 3u
#define HELPER_READ_SUM 4u
#define HELPER_COUNTER 5u
#define HELPER_GET_HANDLE 6u
#define HELPER_RO_PTR 7u
#define HELPER_SMALL_PTR 8u
#define HELPER_UNWIND 9u
#define HELPER_UNWIND_PREFIX 10u

#define HANDLE_REGION_ID 100u
#define RO_REGION_ID 101u
#define SMALL_REGION_ID 102u

static unsigned helper_calls[11];
static int prefix_return;
static unsigned char handle_buf[16];
static unsigned char ro_buf[16];
static unsigned char small_buf[4];

static uint64_t
h_full_write(uint64_t p0, uint64_t p1, uint64_t p2, uint64_t p3, uint64_t p4)
{
    (void)p2;
    (void)p3;
    (void)p4;
    memset((void*)(uintptr_t)p0, 0x41, (size_t)p1);
    helper_calls[HELPER_FULL_WRITE]++;
    return 0;
}

static uint64_t
h_prefix_write(uint64_t p0, uint64_t p1, uint64_t p2, uint64_t p3, uint64_t p4)
{
    size_t len = (size_t)p1;
    size_t wanted;
    (void)p3;
    (void)p4;
    if (prefix_return < 0) {
        wanted = 0;
    } else {
        wanted = (size_t)prefix_return;
        if (wanted > len) {
            wanted = len;
        }
    }
    memset((void*)(uintptr_t)p0, 0x55, wanted);
    helper_calls[HELPER_PREFIX_WRITE]++;
    return (uint64_t)(int64_t)prefix_return;
}

static uint64_t
h_identity_rw(uint64_t p0, uint64_t p1, uint64_t p2, uint64_t p3, uint64_t p4)
{
    unsigned char* bytes = (unsigned char*)(uintptr_t)p0;
    (void)p2;
    (void)p3;
    (void)p4;
    /* Read every byte and write it straight back: physical values are unchanged. */
    for (uint64_t i = 0; i < p1; i++) {
        bytes[i] = bytes[i];
    }
    helper_calls[HELPER_IDENTITY_RW]++;
    return 0;
}

static uint64_t
h_read_sum(uint64_t p0, uint64_t p1, uint64_t p2, uint64_t p3, uint64_t p4)
{
    const unsigned char* bytes = (const unsigned char*)(uintptr_t)p0;
    uint64_t sum = 0;
    (void)p2;
    (void)p3;
    (void)p4;
    for (uint64_t i = 0; i < p1; i++) {
        sum += bytes[i];
    }
    helper_calls[HELPER_READ_SUM]++;
    return sum;
}

static uint64_t
h_counter(uint64_t p0, uint64_t p1, uint64_t p2, uint64_t p3, uint64_t p4)
{
    (void)p0;
    (void)p1;
    (void)p2;
    (void)p3;
    (void)p4;
    helper_calls[HELPER_COUNTER]++;
    return 0;
}

static uint64_t
h_get_handle(uint64_t p0, uint64_t p1, uint64_t p2, uint64_t p3, uint64_t p4)
{
    (void)p0;
    (void)p1;
    (void)p2;
    (void)p3;
    (void)p4;
    helper_calls[HELPER_GET_HANDLE]++;
    return (uint64_t)(uintptr_t)handle_buf;
}

static uint64_t
h_ro_ptr(uint64_t p0, uint64_t p1, uint64_t p2, uint64_t p3, uint64_t p4)
{
    (void)p0;
    (void)p1;
    (void)p2;
    (void)p3;
    (void)p4;
    helper_calls[HELPER_RO_PTR]++;
    return (uint64_t)(uintptr_t)ro_buf;
}

static uint64_t
h_small_ptr(uint64_t p0, uint64_t p1, uint64_t p2, uint64_t p3, uint64_t p4)
{
    (void)p0;
    (void)p1;
    (void)p2;
    (void)p3;
    (void)p4;
    helper_calls[HELPER_SMALL_PTR]++;
    return (uint64_t)(uintptr_t)small_buf;
}

static uint64_t
h_unwind(uint64_t p0, uint64_t p1, uint64_t p2, uint64_t p3, uint64_t p4)
{
    (void)p2;
    (void)p3;
    (void)p4;
    memset((void*)(uintptr_t)p0, 0x77, (size_t)p1);
    helper_calls[HELPER_UNWIND]++;
    return 0;
}

/* Unwind helper whose RETURN_PREFIX return deliberately exceeds its declared length. */
static uint64_t
h_unwind_prefix(uint64_t p0, uint64_t p1, uint64_t p2, uint64_t p3, uint64_t p4)
{
    (void)p2;
    (void)p3;
    (void)p4;
    memset((void*)(uintptr_t)p0, 0x66, (size_t)p1);
    helper_calls[HELPER_UNWIND_PREFIX]++;
    return 99;
}

static unsigned dispatcher_calls;

static uint64_t
test_dispatcher(
    uint64_t p0, uint64_t p1, uint64_t p2, uint64_t p3, uint64_t p4, unsigned int index, void* cookie)
{
    (void)cookie;
    dispatcher_calls++;
    switch (index) {
    case HELPER_FULL_WRITE:
        return h_full_write(p0, p1, p2, p3, p4);
    case HELPER_COUNTER:
        return h_counter(p0, p1, p2, p3, p4);
    default:
        return 0;
    }
}

static bool
test_dispatcher_validate(unsigned int index, const struct ubpf_vm* vm)
{
    (void)vm;
    return index == HELPER_FULL_WRITE || index == HELPER_COUNTER;
}

static void
reset_counters(void)
{
    memset(helper_calls, 0, sizeof(helper_calls));
    dispatcher_calls = 0;
    prefix_return = 0;
}

/* TASK_CHECK returns an int code; inside pointer-returning helpers route failures to NULL. */
#define VM_CHECK(x)                                                                                    \
    do {                                                                                               \
        if (!task_check(!!(x), #x, __FILE__, __LINE__)) {                                              \
            ubpf_destroy(vm);                                                                          \
            return NULL;                                                                               \
        }                                                                                              \
    } while (0)

static struct ubpf_vm*
make_safe_vm(bool enable_ub)
{
    struct ubpf_vm* vm = ubpf_create();
    struct ubpf_safe_helper_descriptor hd = {0};
    struct ubpf_safe_region region = {0};

    if (vm == NULL) {
        return NULL;
    }
    VM_CHECK(ubpf_set_execution_profile(vm, UBPF_EXECUTION_PROFILE_SAFE) == 0);
    if (enable_ub) {
        VM_CHECK(ubpf_toggle_undefined_behavior_check(vm, true) == false);
    }

    hd.index = HELPER_FULL_WRITE;
    hd.name = "full_write";
    hd.fn = h_full_write;
    hd.result_kind = UBPF_SAFE_HELPER_RESULT_SCALAR;
    VM_CHECK(ubpf_register_safe_helper(vm, &hd) == 0);

    hd.index = HELPER_PREFIX_WRITE;
    hd.name = "prefix_write";
    hd.fn = h_prefix_write;
    VM_CHECK(ubpf_register_safe_helper(vm, &hd) == 0);

    hd.index = HELPER_IDENTITY_RW;
    hd.name = "identity_rw";
    hd.fn = h_identity_rw;
    VM_CHECK(ubpf_register_safe_helper(vm, &hd) == 0);

    hd.index = HELPER_READ_SUM;
    hd.name = "read_sum";
    hd.fn = h_read_sum;
    VM_CHECK(ubpf_register_safe_helper(vm, &hd) == 0);

    hd.index = HELPER_COUNTER;
    hd.name = "counter";
    hd.fn = h_counter;
    VM_CHECK(ubpf_register_safe_helper(vm, &hd) == 0);

    hd.index = HELPER_GET_HANDLE;
    hd.name = "get_handle";
    hd.fn = h_get_handle;
    hd.result_kind = UBPF_SAFE_HELPER_RESULT_HANDLE;
    hd.region_id = HANDLE_REGION_ID;
    hd.region_size = sizeof(handle_buf);
    VM_CHECK(ubpf_register_safe_helper(vm, &hd) == 0);

    hd.index = HELPER_RO_PTR;
    hd.name = "ro_ptr";
    hd.fn = h_ro_ptr;
    hd.result_kind = UBPF_SAFE_HELPER_RESULT_POINTER;
    hd.region_id = RO_REGION_ID;
    hd.region_size = sizeof(ro_buf);
    VM_CHECK(ubpf_register_safe_helper(vm, &hd) == 0);

    hd.index = HELPER_SMALL_PTR;
    hd.name = "small_ptr";
    hd.fn = h_small_ptr;
    hd.result_kind = UBPF_SAFE_HELPER_RESULT_POINTER;
    hd.region_id = SMALL_REGION_ID;
    hd.region_size = sizeof(small_buf);
    VM_CHECK(ubpf_register_safe_helper(vm, &hd) == 0);

    hd.index = HELPER_UNWIND;
    hd.name = "unwind";
    hd.fn = h_unwind;
    hd.result_kind = UBPF_SAFE_HELPER_RESULT_SCALAR;
    VM_CHECK(ubpf_register_safe_helper(vm, &hd) == 0);

    hd.index = HELPER_UNWIND_PREFIX;
    hd.name = "unwind_prefix";
    hd.fn = h_unwind_prefix;
    VM_CHECK(ubpf_register_safe_helper(vm, &hd) == 0);

    region.id = HANDLE_REGION_ID;
    region.base = handle_buf;
    region.size = sizeof(handle_buf);
    region.kind = UBPF_SAFE_REGION_HANDLE;
    region.permissions = 0;
    VM_CHECK(ubpf_register_safe_region(vm, &region) == 0);

    region.id = RO_REGION_ID;
    region.base = ro_buf;
    region.size = sizeof(ro_buf);
    region.kind = UBPF_SAFE_REGION_POINTER;
    region.permissions = UBPF_SAFE_REGION_READ;
    VM_CHECK(ubpf_register_safe_region(vm, &region) == 0);

    region.id = SMALL_REGION_ID;
    region.base = small_buf;
    region.size = sizeof(small_buf);
    region.kind = UBPF_SAFE_REGION_POINTER;
    region.permissions = UBPF_SAFE_REGION_READ | UBPF_SAFE_REGION_WRITE;
    VM_CHECK(ubpf_register_safe_region(vm, &region) == 0);

    return vm;
}

static struct ubpf_safe_helper_effect
write_span(unsigned int ptr_arg, unsigned int len_arg, uint64_t fixed_len, enum ubpf_safe_helper_write_commit commit)
{
    struct ubpf_safe_helper_effect span = {0};
    span.pointer_arg_index = (uint8_t)ptr_arg;
    span.length_arg_index = (uint8_t)len_arg;
    span.fixed_length = fixed_len;
    span.access = UBPF_SAFE_HELPER_ACCESS_WRITE;
    span.write_commit = commit;
    return span;
}

static struct ubpf_safe_helper_effect
read_span(unsigned int ptr_arg, unsigned int len_arg, uint64_t fixed_len)
{
    struct ubpf_safe_helper_effect span = {0};
    span.pointer_arg_index = (uint8_t)ptr_arg;
    span.length_arg_index = (uint8_t)len_arg;
    span.fixed_length = fixed_len;
    span.access = UBPF_SAFE_HELPER_ACCESS_READ;
    span.write_commit = UBPF_SAFE_HELPER_WRITE_FULL;
    return span;
}

static struct ubpf_safe_helper_effect
rw_span(unsigned int ptr_arg, unsigned int len_arg)
{
    struct ubpf_safe_helper_effect span = {0};
    span.pointer_arg_index = (uint8_t)ptr_arg;
    span.length_arg_index = (uint8_t)len_arg;
    span.access = UBPF_SAFE_HELPER_ACCESS_READ_WRITE;
    span.write_commit = UBPF_SAFE_HELPER_WRITE_FULL;
    return span;
}

static int
load_program(struct ubpf_vm* vm, const struct ebpf_inst* code, size_t count)
{
    char* err = NULL;
    int rc = ubpf_load(vm, code, count * sizeof(struct ebpf_inst), &err);
    if (rc != 0) {
        fprintf(stderr, "ubpf_load failed: %s\n", err ? err : "unknown");
        free(err);
    }
    return rc;
}

/*
 * r6 = r10 - 16; r1 = r6; r2 = 8; r3/r4/r5 = 0; call helper;
 * r0 = *(u8*)(r6 + read_offset); exit. A negative read_offset skips the load.
 */
static int
run_stack_call_load(
    struct ubpf_vm* vm,
    unsigned int helper_index,
    int read_offset,
    unsigned char* stack,
    size_t stack_len,
    unsigned char* mem,
    size_t mem_len,
    uint64_t* result)
{
    struct ebpf_inst code[] = {
        {.opcode = EBPF_OP_MOV64_REG, .dst = 6, .src = 10},
        {.opcode = EBPF_OP_ADD64_IMM, .dst = 6, .imm = -16},
        {.opcode = EBPF_OP_MOV64_REG, .dst = 1, .src = 6},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 2, .imm = 8},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 3, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 4, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 5, .imm = 0},
        {.opcode = EBPF_OP_CALL, .imm = (int)helper_index},
        {.opcode = read_offset < 0 ? EBPF_OP_EXIT : EBPF_OP_LDXB, .dst = 0, .src = 6, .offset = read_offset},
        {.opcode = EBPF_OP_EXIT},
    };
    if (read_offset < 0) {
        /* Keep the sequence contiguous: the exit moved up one slot. */
        memmove(&code[8], &code[9], sizeof(struct ebpf_inst));
    }
    TASK_CHECK(load_program(vm, code, read_offset < 0 ? 9 : 10) == 0);
    return ubpf_exec_ex(vm, mem, mem_len, result, stack, stack_len);
}

/* ------------------------------------------------------------------ */
/* preflight group                                                     */
/* ------------------------------------------------------------------ */

static int
preflight_undefined_stack_read(void)
{
    struct ubpf_vm* vm = make_safe_vm(true);
    unsigned char stack[256] = {0};
    unsigned char mem[32] = {0};
    uint64_t result = 0x12345678;
    struct ubpf_safe_helper_effect spans[] = {read_span(1, 2, 0)};

    TASK_CHECK(vm != NULL);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_READ_SUM, spans, 1) == 0);
    reset_counters();
    TASK_CHECK(run_stack_call_load(vm, HELPER_READ_SUM, -1, stack, sizeof(stack), mem, sizeof(mem), &result) == -1);
    TASK_CHECK(helper_calls[HELPER_READ_SUM] == 0);
    TASK_CHECK(result == 0x12345678); /* output untouched when the call is rejected */
    ubpf_destroy(vm);
    return 0;
}

static int
preflight_readwrite_undefined_stack(void)
{
    struct ubpf_vm* vm = make_safe_vm(true);
    unsigned char stack[256] = {0};
    unsigned char mem[32] = {0};
    uint64_t result = 0xabcdef;
    struct ubpf_safe_helper_effect spans[] = {rw_span(1, 2)};

    TASK_CHECK(vm != NULL);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_IDENTITY_RW, spans, 1) == 0);
    reset_counters();
    TASK_CHECK(run_stack_call_load(vm, HELPER_IDENTITY_RW, -1, stack, sizeof(stack), mem, sizeof(mem), &result) == -1);
    TASK_CHECK(helper_calls[HELPER_IDENTITY_RW] == 0);
    TASK_CHECK(result == 0xabcdef);
    ubpf_destroy(vm);
    return 0;
}

/* r1 = scalar 1, r2 = 8; a WRITE span must reject the scalar pointer. */
static int
preflight_scalar_pointer(void)
{
    struct ubpf_vm* vm = make_safe_vm(true);
    unsigned char stack[256] = {0};
    unsigned char mem[32] = {0};
    uint64_t result = 0x42;
    struct ebpf_inst code[] = {
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 1, .imm = 1},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 2, .imm = 8},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 3, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 4, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 5, .imm = 0},
        {.opcode = EBPF_OP_CALL, .imm = (int)HELPER_FULL_WRITE},
        {.opcode = EBPF_OP_EXIT},
    };
    struct ubpf_safe_helper_effect spans[] = {write_span(1, 2, 0, UBPF_SAFE_HELPER_WRITE_FULL)};

    TASK_CHECK(vm != NULL);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_FULL_WRITE, spans, 1) == 0);
    TASK_CHECK(load_program(vm, code, sizeof(code) / sizeof(code[0])) == 0);
    reset_counters();
    TASK_CHECK(ubpf_exec_ex(vm, mem, sizeof(mem), &result, stack, sizeof(stack)) == -1);
    TASK_CHECK(helper_calls[HELPER_FULL_WRITE] == 0);
    TASK_CHECK(result == 0x42);
    ubpf_destroy(vm);
    return 0;
}

/* r1 = handle returned by helper 6; a WRITE span must reject the opaque handle. */
static int
preflight_handle_as_pointer(void)
{
    struct ubpf_vm* vm = make_safe_vm(true);
    unsigned char stack[256] = {0};
    unsigned char mem[32] = {0};
    uint64_t result = 0x42;
    struct ebpf_inst code[] = {
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 1, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 2, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 3, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 4, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 5, .imm = 0},
        {.opcode = EBPF_OP_CALL, .imm = (int)HELPER_GET_HANDLE},
        {.opcode = EBPF_OP_MOV64_REG, .dst = 1, .src = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 2, .imm = 8},
        {.opcode = EBPF_OP_CALL, .imm = (int)HELPER_FULL_WRITE},
        {.opcode = EBPF_OP_EXIT},
    };
    struct ubpf_safe_helper_effect spans[] = {write_span(1, 2, 0, UBPF_SAFE_HELPER_WRITE_FULL)};

    TASK_CHECK(vm != NULL);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_FULL_WRITE, spans, 1) == 0);
    TASK_CHECK(load_program(vm, code, sizeof(code) / sizeof(code[0])) == 0);
    reset_counters();
    TASK_CHECK(ubpf_exec_ex(vm, mem, sizeof(mem), &result, stack, sizeof(stack)) == -1);
    TASK_CHECK(helper_calls[HELPER_GET_HANDLE] == 1);
    TASK_CHECK(helper_calls[HELPER_FULL_WRITE] == 0);
    ubpf_destroy(vm);
    return 0;
}

/* A pointer into the read-only region cannot back a writable span. */
static int
preflight_readonly_region_write(void)
{
    struct ubpf_vm* vm = make_safe_vm(true);
    unsigned char stack[256] = {0};
    unsigned char mem[32] = {0};
    uint64_t result = 0x42;
    struct ebpf_inst code[] = {
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 1, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 2, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 3, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 4, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 5, .imm = 0},
        {.opcode = EBPF_OP_CALL, .imm = (int)HELPER_RO_PTR},
        {.opcode = EBPF_OP_MOV64_REG, .dst = 1, .src = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 2, .imm = 8},
        {.opcode = EBPF_OP_CALL, .imm = (int)HELPER_FULL_WRITE},
        {.opcode = EBPF_OP_EXIT},
    };
    struct ubpf_safe_helper_effect spans[] = {write_span(1, 2, 0, UBPF_SAFE_HELPER_WRITE_FULL)};

    TASK_CHECK(vm != NULL);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_FULL_WRITE, spans, 1) == 0);
    TASK_CHECK(load_program(vm, code, sizeof(code) / sizeof(code[0])) == 0);
    reset_counters();
    TASK_CHECK(ubpf_exec_ex(vm, mem, sizeof(mem), &result, stack, sizeof(stack)) == -1);
    TASK_CHECK(helper_calls[HELPER_RO_PTR] == 1);
    TASK_CHECK(helper_calls[HELPER_FULL_WRITE] == 0);
    ubpf_destroy(vm);
    return 0;
}

/* A pointer register cannot serve as the span length. */
static int
preflight_pointer_length(void)
{
    struct ubpf_vm* vm = make_safe_vm(true);
    unsigned char stack[256] = {0};
    unsigned char mem[32] = {0};
    uint64_t result = 0x42;
    struct ebpf_inst code[] = {
        {.opcode = EBPF_OP_MOV64_REG, .dst = 6, .src = 10},
        {.opcode = EBPF_OP_ADD64_IMM, .dst = 6, .imm = -16},
        {.opcode = EBPF_OP_MOV64_REG, .dst = 1, .src = 6},
        {.opcode = EBPF_OP_MOV64_REG, .dst = 2, .src = 6}, /* length is a pointer */
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 3, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 4, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 5, .imm = 0},
        {.opcode = EBPF_OP_CALL, .imm = (int)HELPER_FULL_WRITE},
        {.opcode = EBPF_OP_EXIT},
    };
    struct ubpf_safe_helper_effect spans[] = {write_span(1, 2, 0, UBPF_SAFE_HELPER_WRITE_FULL)};

    TASK_CHECK(vm != NULL);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_FULL_WRITE, spans, 1) == 0);
    TASK_CHECK(load_program(vm, code, sizeof(code) / sizeof(code[0])) == 0);
    reset_counters();
    TASK_CHECK(ubpf_exec_ex(vm, mem, sizeof(mem), &result, stack, sizeof(stack)) == -1);
    TASK_CHECK(helper_calls[HELPER_FULL_WRITE] == 0);
    ubpf_destroy(vm);
    return 0;
}

/* A 4-byte region window cannot back an 8-byte span, regardless of host layout. */
static int
preflight_small_region_overrun(void)
{
    struct ubpf_vm* vm = make_safe_vm(true);
    unsigned char stack[256] = {0};
    unsigned char mem[32] = {0};
    uint64_t result = 0x42;
    struct ebpf_inst code[] = {
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 1, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 2, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 3, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 4, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 5, .imm = 0},
        {.opcode = EBPF_OP_CALL, .imm = (int)HELPER_SMALL_PTR},
        {.opcode = EBPF_OP_MOV64_REG, .dst = 1, .src = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 2, .imm = 8},
        {.opcode = EBPF_OP_CALL, .imm = (int)HELPER_FULL_WRITE},
        {.opcode = EBPF_OP_EXIT},
    };
    struct ubpf_safe_helper_effect spans[] = {write_span(1, 2, 0, UBPF_SAFE_HELPER_WRITE_FULL)};

    TASK_CHECK(vm != NULL);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_FULL_WRITE, spans, 1) == 0);
    TASK_CHECK(load_program(vm, code, sizeof(code) / sizeof(code[0])) == 0);
    reset_counters();
    TASK_CHECK(ubpf_exec_ex(vm, mem, sizeof(mem), &result, stack, sizeof(stack)) == -1);
    TASK_CHECK(helper_calls[HELPER_SMALL_PTR] == 1);
    TASK_CHECK(helper_calls[HELPER_FULL_WRITE] == 0);
    ubpf_destroy(vm);
    return 0;
}

/* Zero-length spans do not dereference; an undefined length register is rejected. */
static int
preflight_zero_length_and_undefined_length(void)
{
    struct ubpf_vm* vm = make_safe_vm(true);
    unsigned char stack[256] = {0};
    unsigned char mem[32] = {0};
    uint64_t result = 0x42;
    struct ebpf_inst zero_len_code[] = {
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 1, .imm = 0}, /* scalar pointer, never dereferenced */
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 2, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 3, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 4, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 5, .imm = 0},
        {.opcode = EBPF_OP_CALL, .imm = (int)HELPER_COUNTER},
        {.opcode = EBPF_OP_EXIT},
    };
    struct ebpf_inst undef_len_code[] = {
        {.opcode = EBPF_OP_MOV64_REG, .dst = 6, .src = 10},
        {.opcode = EBPF_OP_ADD64_IMM, .dst = 6, .imm = -16},
        {.opcode = EBPF_OP_MOV64_REG, .dst = 1, .src = 6},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 2, .imm = 8},
        /* r3 intentionally left undefined: it is the span length register below */
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 4, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 5, .imm = 0},
        {.opcode = EBPF_OP_CALL, .imm = (int)HELPER_COUNTER},
        {.opcode = EBPF_OP_EXIT},
    };
    struct ubpf_safe_helper_effect reg_zero_spans[] = {write_span(1, 2, 0, UBPF_SAFE_HELPER_WRITE_FULL)};
    struct ubpf_safe_helper_effect fixed_zero_spans[] = {write_span(1, 0, 0, UBPF_SAFE_HELPER_WRITE_FULL)};
    struct ubpf_safe_helper_effect undef_len_spans[] = {write_span(1, 3, 0, UBPF_SAFE_HELPER_WRITE_FULL)};

    TASK_CHECK(vm != NULL);
    /* Register-supplied zero length: the scalar pointer argument is never dereferenced. */
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_COUNTER, reg_zero_spans, 1) == 0);
    TASK_CHECK(load_program(vm, zero_len_code, sizeof(zero_len_code) / sizeof(zero_len_code[0])) == 0);
    reset_counters();
    TASK_CHECK(ubpf_exec_ex(vm, mem, sizeof(mem), &result, stack, sizeof(stack)) == 0);
    TASK_CHECK(helper_calls[HELPER_COUNTER] == 1);

    /* A fixed zero-length span likewise imposes no pointer requirement. */
    ubpf_unload_code(vm);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_COUNTER, fixed_zero_spans, 1) == 0);
    TASK_CHECK(load_program(vm, zero_len_code, sizeof(zero_len_code) / sizeof(zero_len_code[0])) == 0);
    reset_counters();
    TASK_CHECK(ubpf_exec_ex(vm, mem, sizeof(mem), &result, stack, sizeof(stack)) == 0);
    TASK_CHECK(helper_calls[HELPER_COUNTER] == 1);

    /* An undefined register length is rejected even though the pointer itself is valid. */
    ubpf_unload_code(vm);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_COUNTER, undef_len_spans, 1) == 0);
    TASK_CHECK(load_program(vm, undef_len_code, sizeof(undef_len_code) / sizeof(undef_len_code[0])) == 0);
    reset_counters();
    TASK_CHECK(ubpf_exec_ex(vm, mem, sizeof(mem), &result, stack, sizeof(stack)) == -1);
    TASK_CHECK(helper_calls[HELPER_COUNTER] == 0);
    ubpf_destroy(vm);
    return 0;
}

/* With UB checks off, provenance and permission checks still reject a scalar pointer. */
static int
preflight_ub_off_still_checks_provenance(void)
{
    struct ubpf_vm* vm = make_safe_vm(false);
    unsigned char stack[256] = {0};
    unsigned char mem[32] = {0};
    uint64_t result = 0x42;
    struct ebpf_inst code[] = {
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 1, .imm = 7},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 2, .imm = 4},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 3, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 4, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 5, .imm = 0},
        {.opcode = EBPF_OP_CALL, .imm = (int)HELPER_FULL_WRITE},
        {.opcode = EBPF_OP_EXIT},
    };
    struct ubpf_safe_helper_effect spans[] = {write_span(1, 2, 0, UBPF_SAFE_HELPER_WRITE_FULL)};

    TASK_CHECK(vm != NULL);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_FULL_WRITE, spans, 1) == 0);
    TASK_CHECK(load_program(vm, code, sizeof(code) / sizeof(code[0])) == 0);
    reset_counters();
    TASK_CHECK(ubpf_exec_ex(vm, mem, sizeof(mem), &result, stack, sizeof(stack)) == -1);
    TASK_CHECK(helper_calls[HELPER_FULL_WRITE] == 0);
    ubpf_destroy(vm);
    return 0;
}

/* The legacy profile ignores the effects contract entirely. */
static int
preflight_legacy_ignores_effects(void)
{
    struct ubpf_vm* vm = ubpf_create();
    unsigned char stack[256] = {0};
    unsigned char mem[32] = {0};
    uint64_t result = 0x42;
    struct ubpf_safe_helper_descriptor hd = {
        .index = HELPER_COUNTER,
        .name = "counter",
        .fn = h_counter,
        .result_kind = UBPF_SAFE_HELPER_RESULT_SCALAR,
    };
    struct ebpf_inst code[] = {
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 1, .imm = 9}, /* scalar would fail the safe contract */
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 2, .imm = 8},
        {.opcode = EBPF_OP_CALL, .imm = (int)HELPER_COUNTER},
        {.opcode = EBPF_OP_EXIT},
    };
    struct ubpf_safe_helper_effect spans[] = {write_span(1, 2, 0, UBPF_SAFE_HELPER_WRITE_FULL)};

    TASK_CHECK(vm != NULL);
    TASK_CHECK(ubpf_register_safe_helper(vm, &hd) == 0);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_COUNTER, spans, 1) == 0);
    TASK_CHECK(load_program(vm, code, sizeof(code) / sizeof(code[0])) == 0);
    reset_counters();
    TASK_CHECK(ubpf_exec_ex(vm, mem, sizeof(mem), &result, stack, sizeof(stack)) == 0);
    TASK_CHECK(helper_calls[HELPER_COUNTER] == 1);
    ubpf_destroy(vm);
    return 0;
}

static int
preflight_registration_validation(void)
{
    struct ubpf_vm* vm = make_safe_vm(true);
    struct ubpf_safe_helper_effect good[] = {write_span(1, 2, 0, UBPF_SAFE_HELPER_WRITE_FULL)};
    struct ubpf_safe_helper_effect bad_index[] = {write_span(0, 2, 0, UBPF_SAFE_HELPER_WRITE_FULL)};
    struct ubpf_safe_helper_effect two_writers[] = {
        write_span(1, 2, 0, UBPF_SAFE_HELPER_WRITE_RETURN_PREFIX),
        write_span(3, 4, 0, UBPF_SAFE_HELPER_WRITE_FULL),
    };
    struct ubpf_safe_helper_effect read_prefix[] = {read_span(1, 2, 0)};
    read_prefix[0].write_commit = UBPF_SAFE_HELPER_WRITE_RETURN_PREFIX;

    TASK_CHECK(vm != NULL);
    /* Effects require an existing safe helper at the same index. */
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, 60, good, 1) == -1);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_FULL_WRITE, NULL, 1) == -1);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_FULL_WRITE, bad_index, 1) == -1);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_FULL_WRITE, two_writers, 2) == -1);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_READ_SUM, read_prefix, 1) == -1);

    /* A failed registration leaves no contract behind: empty-array clear succeeds. */
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_FULL_WRITE, good, 1) == 0);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_FULL_WRITE, bad_index, 1) == -1);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_FULL_WRITE, NULL, 0) == 0);
    ubpf_destroy(vm);
    return 0;
}

/* ------------------------------------------------------------------ */
/* writes group                                                        */
/* ------------------------------------------------------------------ */

static int
writes_full_stack_write_and_content(void)
{
    struct ubpf_vm* vm = make_safe_vm(true);
    unsigned char stack[256] = {0};
    unsigned char mem[32] = {0};
    uint64_t result = 0;
    struct ubpf_safe_helper_effect spans[] = {write_span(1, 2, 0, UBPF_SAFE_HELPER_WRITE_FULL)};

    TASK_CHECK(vm != NULL);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_FULL_WRITE, spans, 1) == 0);
    reset_counters();
    TASK_CHECK(run_stack_call_load(vm, HELPER_FULL_WRITE, 0, stack, sizeof(stack), mem, sizeof(mem), &result) == 0);
    TASK_CHECK(helper_calls[HELPER_FULL_WRITE] == 1);
    TASK_CHECK(result == 0x41);
    for (int i = 0; i < 8; i++) {
        TASK_CHECK(stack[256 - 16 + i] == 0x41);
    }
    ubpf_destroy(vm);
    return 0;
}

static int
writes_full_input_region_write(void)
{
    struct ubpf_vm* vm = make_safe_vm(false);
    unsigned char mem[32];
    uint64_t result = 0;
    struct ebpf_inst code[] = {
        {.opcode = EBPF_OP_MOV64_REG, .dst = 6, .src = 1},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 2, .imm = 16},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 3, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 4, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 5, .imm = 0},
        {.opcode = EBPF_OP_CALL, .imm = (int)HELPER_FULL_WRITE},
        {.opcode = EBPF_OP_LDXB, .dst = 0, .src = 6, .offset = 15},
        {.opcode = EBPF_OP_EXIT},
    };
    struct ubpf_safe_helper_effect spans[] = {write_span(1, 2, 0, UBPF_SAFE_HELPER_WRITE_FULL)};

    memset(mem, 0, sizeof(mem));
    TASK_CHECK(vm != NULL);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_FULL_WRITE, spans, 1) == 0);
    TASK_CHECK(load_program(vm, code, sizeof(code) / sizeof(code[0])) == 0);
    reset_counters();
    TASK_CHECK(ubpf_exec(vm, mem, sizeof(mem), &result) == 0);
    TASK_CHECK(result == 0x41);
    for (int i = 0; i < 16; i++) {
        TASK_CHECK(mem[i] == 0x41);
    }
    TASK_CHECK(mem[16] == 0);
    ubpf_destroy(vm);
    return 0;
}

/* Writing undefined stack through a FULL span defines every declared byte. */
static int
writes_undefined_stack_becomes_defined(void)
{
    struct ubpf_vm* vm = make_safe_vm(true);
    unsigned char stack[256] = {0};
    unsigned char mem[32] = {0};
    uint64_t result = 0;
    struct ubpf_safe_helper_effect spans[] = {write_span(1, 2, 0, UBPF_SAFE_HELPER_WRITE_FULL)};

    TASK_CHECK(vm != NULL);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_FULL_WRITE, spans, 1) == 0);
    reset_counters();
    TASK_CHECK(run_stack_call_load(vm, HELPER_FULL_WRITE, 7, stack, sizeof(stack), mem, sizeof(mem), &result) == 0);
    TASK_CHECK(result == 0x41);
    ubpf_destroy(vm);
    return 0;
}

/*
 * Spill the input pointer to an 8-byte stack slot and let a helper rewrite one
 * byte with the same value. The reloaded numeric value stays identical.
 */
static int
writes_spill_partial_overwrite_value_identical(void)
{
    struct ubpf_vm* vm = make_safe_vm(true);
    unsigned char stack[256] = {0};
    unsigned char mem[32] = {0};
    uint64_t result = 0;
    struct ebpf_inst code[] = {
        {.opcode = EBPF_OP_MOV64_REG, .dst = 6, .src = 10},
        {.opcode = EBPF_OP_ADD64_IMM, .dst = 6, .imm = -8},
        {.opcode = EBPF_OP_MOV64_REG, .dst = 7, .src = 1},      /* save input pointer across the call */
        {.opcode = EBPF_OP_STXDW, .dst = 6, .src = 1},          /* spill input pointer */
        {.opcode = EBPF_OP_MOV64_REG, .dst = 1, .src = 6},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 2, .imm = 1},     /* one-byte identity rewrite */
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 3, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 4, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 5, .imm = 0},
        {.opcode = EBPF_OP_CALL, .imm = (int)HELPER_IDENTITY_RW},
        {.opcode = EBPF_OP_LDXDW, .dst = 0, .src = 6},         /* reload: same bits, no tag */
        {.opcode = EBPF_OP_JEQ_REG, .dst = 0, .src = 7, .offset = 2},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 0, .imm = 88},
        {.opcode = EBPF_OP_JA, .offset = 1},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 0, .imm = 77},
        {.opcode = EBPF_OP_EXIT},
    };
    struct ubpf_safe_helper_effect spans[] = {rw_span(1, 2)};

    TASK_CHECK(vm != NULL);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_IDENTITY_RW, spans, 1) == 0);
    TASK_CHECK(load_program(vm, code, sizeof(code) / sizeof(code[0])) == 0);
    reset_counters();
    TASK_CHECK(ubpf_exec_ex(vm, mem, sizeof(mem), &result, stack, sizeof(stack)) == 0);
    TASK_CHECK(result == 77);
    TASK_CHECK(helper_calls[HELPER_IDENTITY_RW] == 1);
    ubpf_destroy(vm);
    return 0;
}

/* Same rewrite, but the reloaded value must no longer be dereferenceable. */
static int
writes_spill_partial_overwrite_loses_tag(void)
{
    struct ubpf_vm* vm = make_safe_vm(true);
    unsigned char stack[256] = {0};
    unsigned char mem[32] = {7};
    uint64_t result = 0;
    struct ebpf_inst code[] = {
        {.opcode = EBPF_OP_MOV64_REG, .dst = 6, .src = 10},
        {.opcode = EBPF_OP_ADD64_IMM, .dst = 6, .imm = -8},
        {.opcode = EBPF_OP_STXDW, .dst = 6, .src = 1},
        {.opcode = EBPF_OP_MOV64_REG, .dst = 1, .src = 6},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 2, .imm = 1},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 3, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 4, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 5, .imm = 0},
        {.opcode = EBPF_OP_CALL, .imm = (int)HELPER_IDENTITY_RW},
        {.opcode = EBPF_OP_LDXDW, .dst = 0, .src = 6},
        {.opcode = EBPF_OP_LDXB, .dst = 0, .src = 0}, /* scalar dereference must fail */
        {.opcode = EBPF_OP_EXIT},
    };
    struct ubpf_safe_helper_effect spans[] = {rw_span(1, 2)};

    TASK_CHECK(vm != NULL);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_IDENTITY_RW, spans, 1) == 0);
    TASK_CHECK(load_program(vm, code, sizeof(code) / sizeof(code[0])) == 0);
    reset_counters();
    TASK_CHECK(ubpf_exec_ex(vm, mem, sizeof(mem), &result, stack, sizeof(stack)) == -1);
    TASK_CHECK(helper_calls[HELPER_IDENTITY_RW] == 1);
    ubpf_destroy(vm);
    return 0;
}

/* A read-only span leaves a spilled pointer tag intact. */
static int
writes_read_span_preserves_spill_tag(void)
{
    struct ubpf_vm* vm = make_safe_vm(true);
    unsigned char stack[256] = {0};
    unsigned char mem[32] = {9};
    uint64_t result = 0;
    struct ebpf_inst code[] = {
        {.opcode = EBPF_OP_MOV64_REG, .dst = 6, .src = 10},
        {.opcode = EBPF_OP_ADD64_IMM, .dst = 6, .imm = -8},
        {.opcode = EBPF_OP_STXDW, .dst = 6, .src = 1},      /* spill defines the slot and its tag */
        {.opcode = EBPF_OP_MOV64_REG, .dst = 1, .src = 6},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 2, .imm = 8},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 3, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 4, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 5, .imm = 0},
        {.opcode = EBPF_OP_CALL, .imm = (int)HELPER_READ_SUM},
        {.opcode = EBPF_OP_LDXDW, .dst = 0, .src = 6},      /* tag restored */
        {.opcode = EBPF_OP_LDXB, .dst = 0, .src = 0},       /* dereference through the restored pointer */
        {.opcode = EBPF_OP_EXIT},
    };
    struct ubpf_safe_helper_effect spans[] = {read_span(1, 2, 0)};

    TASK_CHECK(vm != NULL);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_READ_SUM, spans, 1) == 0);
    TASK_CHECK(load_program(vm, code, sizeof(code) / sizeof(code[0])) == 0);
    reset_counters();
    TASK_CHECK(ubpf_exec_ex(vm, mem, sizeof(mem), &result, stack, sizeof(stack)) == 0);
    TASK_CHECK(result == 9);
    TASK_CHECK(helper_calls[HELPER_READ_SUM] == 1);
    ubpf_destroy(vm);
    return 0;
}

static int
writes_return_prefix_short(void)
{
    struct ubpf_vm* vm = make_safe_vm(true);
    unsigned char stack[256] = {0};
    unsigned char mem[32] = {0};
    uint64_t result = 0;
    struct ubpf_safe_helper_effect spans[] = {
        write_span(1, 2, 0, UBPF_SAFE_HELPER_WRITE_RETURN_PREFIX),
    };

    TASK_CHECK(vm != NULL);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_PREFIX_WRITE, spans, 1) == 0);
    reset_counters();
    prefix_return = 3;
    /* Bytes 0..2 are defined and carry 0x55. */
    TASK_CHECK(run_stack_call_load(vm, HELPER_PREFIX_WRITE, 2, stack, sizeof(stack), mem, sizeof(mem), &result) == 0);
    TASK_CHECK(result == 0x55);
    TASK_CHECK(stack[256 - 16 + 2] == 0x55);
    TASK_CHECK(stack[256 - 16 + 3] == 0);

    ubpf_unload_code(vm);
    memset(stack, 0, sizeof(stack));
    /* Byte 3 stays undefined: loading it fails. */
    TASK_CHECK(run_stack_call_load(vm, HELPER_PREFIX_WRITE, 3, stack, sizeof(stack), mem, sizeof(mem), &result) == -1);
    ubpf_destroy(vm);
    return 0;
}

static int
writes_return_prefix_negative(void)
{
    struct ubpf_vm* vm = make_safe_vm(true);
    unsigned char stack[256] = {0};
    unsigned char mem[32] = {0};
    uint64_t result = 0;
    struct ebpf_inst plain_call[] = {
        {.opcode = EBPF_OP_MOV64_REG, .dst = 6, .src = 10},
        {.opcode = EBPF_OP_ADD64_IMM, .dst = 6, .imm = -16},
        {.opcode = EBPF_OP_MOV64_REG, .dst = 1, .src = 6},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 2, .imm = 8},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 3, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 4, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 5, .imm = 0},
        {.opcode = EBPF_OP_CALL, .imm = (int)HELPER_PREFIX_WRITE},
        {.opcode = EBPF_OP_EXIT},
    };
    struct ubpf_safe_helper_effect spans[] = {
        write_span(1, 2, 0, UBPF_SAFE_HELPER_WRITE_RETURN_PREFIX),
    };

    TASK_CHECK(vm != NULL);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_PREFIX_WRITE, spans, 1) == 0);
    reset_counters();
    prefix_return = -1;
    TASK_CHECK(load_program(vm, plain_call, sizeof(plain_call) / sizeof(plain_call[0])) == 0);
    TASK_CHECK(ubpf_exec_ex(vm, mem, sizeof(mem), &result, stack, sizeof(stack)) == 0);
    TASK_CHECK(result == UINT64_MAX); /* negative helper return passes through as r0 */

    ubpf_unload_code(vm);
    /* No newly defined bytes: reading the slot back fails. */
    TASK_CHECK(run_stack_call_load(vm, HELPER_PREFIX_WRITE, 0, stack, sizeof(stack), mem, sizeof(mem), &result) == -1);
    TASK_CHECK(helper_calls[HELPER_PREFIX_WRITE] == 2);
    ubpf_destroy(vm);
    return 0;
}

static int
writes_return_prefix_too_long(void)
{
    struct ubpf_vm* vm = make_safe_vm(true);
    unsigned char stack[256] = {0};
    unsigned char mem[32] = {0};
    uint64_t result = 0x999;
    struct ubpf_safe_helper_effect spans[] = {
        write_span(1, 2, 0, UBPF_SAFE_HELPER_WRITE_RETURN_PREFIX),
    };

    TASK_CHECK(vm != NULL);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_PREFIX_WRITE, spans, 1) == 0);
    reset_counters();
    prefix_return = 13; /* declared length is 8 */
    TASK_CHECK(run_stack_call_load(vm, HELPER_PREFIX_WRITE, -1, stack, sizeof(stack), mem, sizeof(mem), &result) == -1);
    TASK_CHECK(result == 0x999);
    /* Physical bytes are not rolled back, but no definedness is committed. */
    TASK_CHECK(stack[256 - 16] == 0x55);
    /* The failed execution did not poison VM state: a later short prefix run behaves normally. */
    ubpf_unload_code(vm);
    memset(stack, 0, sizeof(stack));
    prefix_return = 3;
    TASK_CHECK(run_stack_call_load(vm, HELPER_PREFIX_WRITE, 2, stack, sizeof(stack), mem, sizeof(mem), &result) == 0);
    TASK_CHECK(result == 0x55);
    TASK_CHECK(stack[256 - 16 + 3] == 0);
    ubpf_destroy(vm);
    return 0;
}

/* A zero-length RETURN_PREFIX span only accepts a zero/negative prefix return. */
static int
writes_return_prefix_zero_length_range(void)
{
    struct ubpf_vm* vm = make_safe_vm(true);
    unsigned char stack[256] = {0};
    unsigned char mem[32] = {0};
    uint64_t result = 0x777;
    struct ebpf_inst code[] = {
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 1, .imm = 1}, /* scalar; zero-length span never dereferences it */
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 2, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 3, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 4, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 5, .imm = 0},
        {.opcode = EBPF_OP_CALL, .imm = (int)HELPER_PREFIX_WRITE},
        {.opcode = EBPF_OP_EXIT},
    };
    struct ubpf_safe_helper_effect spans[] = {
        write_span(1, 2, 0, UBPF_SAFE_HELPER_WRITE_RETURN_PREFIX),
    };

    TASK_CHECK(vm != NULL);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_PREFIX_WRITE, spans, 1) == 0);
    TASK_CHECK(load_program(vm, code, sizeof(code) / sizeof(code[0])) == 0);

    reset_counters();
    prefix_return = 1;
    TASK_CHECK(ubpf_exec_ex(vm, mem, sizeof(mem), &result, stack, sizeof(stack)) == -1);
    TASK_CHECK(result == 0x777);
    TASK_CHECK(helper_calls[HELPER_PREFIX_WRITE] == 1);

    reset_counters();
    prefix_return = 0;
    TASK_CHECK(ubpf_exec_ex(vm, mem, sizeof(mem), &result, stack, sizeof(stack)) == 0);
    TASK_CHECK(result == 0);
    TASK_CHECK(helper_calls[HELPER_PREFIX_WRITE] == 1);
    ubpf_destroy(vm);
    return 0;
}

/* Effect application runs before the unwind early return, including its failure path. */
static int
writes_unwind_contract(void)
{
    struct ebpf_inst unwind_code[] = {
        {.opcode = EBPF_OP_MOV64_REG, .dst = 6, .src = 10},
        {.opcode = EBPF_OP_ADD64_IMM, .dst = 6, .imm = -16},
        {.opcode = EBPF_OP_MOV64_REG, .dst = 1, .src = 6},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 2, .imm = 8},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 3, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 4, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 5, .imm = 0},
        {.opcode = EBPF_OP_CALL, .imm = (int)HELPER_UNWIND},
        {.opcode = EBPF_OP_EXIT},
    };
    struct ebpf_inst prefix_code[] = {
        {.opcode = EBPF_OP_MOV64_REG, .dst = 6, .src = 10},
        {.opcode = EBPF_OP_ADD64_IMM, .dst = 6, .imm = -16},
        {.opcode = EBPF_OP_MOV64_REG, .dst = 1, .src = 6},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 2, .imm = 8},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 3, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 4, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 5, .imm = 0},
        {.opcode = EBPF_OP_CALL, .imm = (int)HELPER_UNWIND_PREFIX},
        {.opcode = EBPF_OP_EXIT},
    };
    struct ubpf_safe_helper_effect full_spans[] = {write_span(1, 2, 0, UBPF_SAFE_HELPER_WRITE_FULL)};
    struct ubpf_safe_helper_effect prefix_spans[] = {
        write_span(1, 2, 0, UBPF_SAFE_HELPER_WRITE_RETURN_PREFIX),
    };
    unsigned char stack[256] = {0};
    unsigned char mem[32] = {0};
    uint64_t result = 0xfeed;
    struct ubpf_vm* vm;

    /* FULL write: effects are applied and the program unwinds with r0 = 0. */
    vm = make_safe_vm(true);
    TASK_CHECK(vm != NULL);
    TASK_CHECK(ubpf_set_unwind_function_index(vm, HELPER_UNWIND) == 0);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_UNWIND, full_spans, 1) == 0);
    TASK_CHECK(load_program(vm, unwind_code, sizeof(unwind_code) / sizeof(unwind_code[0])) == 0);
    reset_counters();
    TASK_CHECK(ubpf_exec_ex(vm, mem, sizeof(mem), &result, stack, sizeof(stack)) == 0);
    TASK_CHECK(result == 0);
    TASK_CHECK(stack[256 - 16] == 0x77);
    TASK_CHECK(helper_calls[HELPER_UNWIND] == 1);
    ubpf_destroy(vm);

    /* Over-long prefix: result processing fails before the unwind return completes. */
    memset(stack, 0, sizeof(stack));
    vm = make_safe_vm(true);
    TASK_CHECK(vm != NULL);
    TASK_CHECK(ubpf_set_unwind_function_index(vm, HELPER_UNWIND_PREFIX) == 0);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_UNWIND_PREFIX, prefix_spans, 1) == 0);
    TASK_CHECK(load_program(vm, prefix_code, sizeof(prefix_code) / sizeof(prefix_code[0])) == 0);
    reset_counters();
    result = 0xfeed;
    TASK_CHECK(ubpf_exec_ex(vm, mem, sizeof(mem), &result, stack, sizeof(stack)) == -1);
    TASK_CHECK(result == 0xfeed);
    TASK_CHECK(helper_calls[HELPER_UNWIND_PREFIX] == 1);
    /* Physical bytes stay as the helper left them; the failure does not roll them back. */
    TASK_CHECK(stack[256 - 16] == 0x66);
    ubpf_destroy(vm);
    return 0;
}

/* ------------------------------------------------------------------ */
/* dispatch group                                                      */
/* ------------------------------------------------------------------ */

static int
dispatch_rejected_before_dispatcher(void)
{
    struct ubpf_vm* vm = make_safe_vm(true);
    unsigned char stack[256] = {0};
    unsigned char mem[32] = {0};
    uint64_t result = 0x42;
    struct ebpf_inst code[] = {
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 1, .imm = 1}, /* scalar pointer */
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 2, .imm = 8},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 3, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 4, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 5, .imm = 0},
        {.opcode = EBPF_OP_CALL, .imm = (int)HELPER_FULL_WRITE},
        {.opcode = EBPF_OP_EXIT},
    };
    struct ubpf_safe_helper_effect spans[] = {write_span(1, 2, 0, UBPF_SAFE_HELPER_WRITE_FULL)};

    TASK_CHECK(vm != NULL);
    TASK_CHECK(ubpf_register_external_dispatcher(vm, test_dispatcher, test_dispatcher_validate) == 0);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_FULL_WRITE, spans, 1) == 0);
    TASK_CHECK(load_program(vm, code, sizeof(code) / sizeof(code[0])) == 0);
    reset_counters();
    TASK_CHECK(ubpf_exec_ex(vm, mem, sizeof(mem), &result, stack, sizeof(stack)) == -1);
    TASK_CHECK(dispatcher_calls == 0);
    TASK_CHECK(helper_calls[HELPER_FULL_WRITE] == 0);
    TASK_CHECK(result == 0x42);
    ubpf_destroy(vm);
    return 0;
}

static int
dispatch_happy_path_through_dispatcher(void)
{
    struct ubpf_vm* vm = make_safe_vm(false);
    unsigned char mem[32];
    uint64_t result = 0;
    struct ebpf_inst code[] = {
        {.opcode = EBPF_OP_MOV64_REG, .dst = 6, .src = 1},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 2, .imm = 12},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 3, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 4, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 5, .imm = 0},
        {.opcode = EBPF_OP_CALL, .imm = (int)HELPER_FULL_WRITE},
        {.opcode = EBPF_OP_LDXB, .dst = 0, .src = 6, .offset = 11},
        {.opcode = EBPF_OP_EXIT},
    };
    struct ubpf_safe_helper_effect spans[] = {write_span(1, 2, 0, UBPF_SAFE_HELPER_WRITE_FULL)};

    memset(mem, 0, sizeof(mem));
    TASK_CHECK(vm != NULL);
    TASK_CHECK(ubpf_register_external_dispatcher(vm, test_dispatcher, test_dispatcher_validate) == 0);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_FULL_WRITE, spans, 1) == 0);
    TASK_CHECK(load_program(vm, code, sizeof(code) / sizeof(code[0])) == 0);
    reset_counters();
    TASK_CHECK(ubpf_exec(vm, mem, sizeof(mem), &result) == 0);
    TASK_CHECK(dispatcher_calls == 1);
    TASK_CHECK(helper_calls[HELPER_FULL_WRITE] == 1);
    TASK_CHECK(result == 0x41);
    TASK_CHECK(mem[11] == 0x41);
    ubpf_destroy(vm);
    return 0;
}

/* Empty-array clear, failed-registration preservation, helper re-registration, index independence. */
static int
dispatch_reregistration_semantics(void)
{
    struct ubpf_vm* vm = make_safe_vm(true);
    unsigned char stack[256] = {0};
    unsigned char mem[32] = {0};
    uint64_t result = 0x42;
    struct ebpf_inst scalar_call[] = {
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 1, .imm = 1},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 2, .imm = 8},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 3, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 4, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 5, .imm = 0},
        {.opcode = EBPF_OP_CALL, .imm = (int)HELPER_COUNTER},
        {.opcode = EBPF_OP_EXIT},
    };
    struct ubpf_safe_helper_effect counter_spans[] = {write_span(1, 2, 0, UBPF_SAFE_HELPER_WRITE_FULL)};
    struct ubpf_safe_helper_effect bad[] = {write_span(9, 2, 0, UBPF_SAFE_HELPER_WRITE_FULL)};
    struct ubpf_safe_helper_descriptor counter_desc = {
        .index = HELPER_COUNTER,
        .name = "counter",
        .fn = h_counter,
        .result_kind = UBPF_SAFE_HELPER_RESULT_SCALAR,
    };

    TASK_CHECK(vm != NULL);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_COUNTER, counter_spans, 1) == 0);
    TASK_CHECK(load_program(vm, scalar_call, sizeof(scalar_call) / sizeof(scalar_call[0])) == 0);
    reset_counters();
    TASK_CHECK(ubpf_exec_ex(vm, mem, sizeof(mem), &result, stack, sizeof(stack)) == -1);
    TASK_CHECK(helper_calls[HELPER_COUNTER] == 0);

    /* Invalid registration must not disturb the existing contract. */
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_COUNTER, bad, 1) == -1);
    TASK_CHECK(ubpf_exec_ex(vm, mem, sizeof(mem), &result, stack, sizeof(stack)) == -1);
    TASK_CHECK(helper_calls[HELPER_COUNTER] == 0);

    /* Empty array clears the effects; the scalar call now runs the compatibility path. */
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_COUNTER, NULL, 0) == 0);
    TASK_CHECK(ubpf_exec_ex(vm, mem, sizeof(mem), &result, stack, sizeof(stack)) == 0);
    TASK_CHECK(helper_calls[HELPER_COUNTER] == 1);

    /* Re-registering the helper at the same index clears effects again. */
    ubpf_unload_code(vm);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_COUNTER, counter_spans, 1) == 0);
    TASK_CHECK(ubpf_register_safe_helper(vm, &counter_desc) == 0);
    TASK_CHECK(load_program(vm, scalar_call, sizeof(scalar_call) / sizeof(scalar_call[0])) == 0);
    TASK_CHECK(ubpf_exec_ex(vm, mem, sizeof(mem), &result, stack, sizeof(stack)) == 0);
    TASK_CHECK(helper_calls[HELPER_COUNTER] == 2);

    /* Other helper indices keep independent contracts. */
    ubpf_unload_code(vm);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_FULL_WRITE, counter_spans, 1) == 0);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_COUNTER, NULL, 0) == 0);
    struct ebpf_inst write_call[] = {
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 1, .imm = 1},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 2, .imm = 8},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 3, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 4, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 5, .imm = 0},
        {.opcode = EBPF_OP_CALL, .imm = (int)HELPER_FULL_WRITE},
        {.opcode = EBPF_OP_EXIT},
    };
    TASK_CHECK(load_program(vm, write_call, sizeof(write_call) / sizeof(write_call[0])) == 0);
    TASK_CHECK(ubpf_exec_ex(vm, mem, sizeof(mem), &result, stack, sizeof(stack)) == -1);
    TASK_CHECK(helper_calls[HELPER_FULL_WRITE] == 0);
    ubpf_destroy(vm);
    return 0;
}

/* Shadow state is per execution: definedness and spill tags never cross runs. */
static int
dispatch_repeat_execution_isolated(void)
{
    struct ubpf_vm* vm = make_safe_vm(true);
    unsigned char stack[256] = {0};
    unsigned char mem[32] = {0};
    uint64_t result = 0;
    struct ubpf_safe_helper_effect write_spans[] = {write_span(1, 2, 0, UBPF_SAFE_HELPER_WRITE_FULL)};
    struct ubpf_safe_helper_effect read_spans[] = {read_span(1, 2, 0)};

    TASK_CHECK(vm != NULL);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_FULL_WRITE, write_spans, 1) == 0);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_READ_SUM, read_spans, 1) == 0);
    reset_counters();

    /* Run 1: a FULL write defines the stack slot. */
    TASK_CHECK(run_stack_call_load(vm, HELPER_FULL_WRITE, 0, stack, sizeof(stack), mem, sizeof(mem), &result) == 0);
    TASK_CHECK(result == 0x41);
    ubpf_unload_code(vm);

    /*
     * Run 2 starts from a fresh shadow map even though the physical stack
     * buffer is reused: the READ span must still reject undefined bytes.
     */
    TASK_CHECK(run_stack_call_load(vm, HELPER_READ_SUM, -1, stack, sizeof(stack), mem, sizeof(mem), &result) == -1);
    TASK_CHECK(helper_calls[HELPER_READ_SUM] == 0);
    TASK_CHECK(helper_calls[HELPER_FULL_WRITE] == 1);
    ubpf_destroy(vm);
    return 0;
}

/* With UB checks off, spill invalidation still applies after a partial rewrite. */
static int
dispatch_ub_off_still_invalidates_spills(void)
{
    struct ubpf_vm* vm = make_safe_vm(false);
    unsigned char stack[256] = {0};
    unsigned char mem[32] = {7};
    uint64_t result = 0;
    struct ebpf_inst code[] = {
        {.opcode = EBPF_OP_MOV64_REG, .dst = 6, .src = 10},
        {.opcode = EBPF_OP_ADD64_IMM, .dst = 6, .imm = -8},
        {.opcode = EBPF_OP_STXDW, .dst = 6, .src = 1},
        {.opcode = EBPF_OP_MOV64_REG, .dst = 1, .src = 6},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 2, .imm = 1},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 3, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 4, .imm = 0},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 5, .imm = 0},
        {.opcode = EBPF_OP_CALL, .imm = (int)HELPER_IDENTITY_RW},
        {.opcode = EBPF_OP_LDXDW, .dst = 0, .src = 6},
        {.opcode = EBPF_OP_LDXB, .dst = 0, .src = 0},
        {.opcode = EBPF_OP_EXIT},
    };
    struct ubpf_safe_helper_effect spans[] = {rw_span(1, 2)};

    TASK_CHECK(vm != NULL);
    TASK_CHECK(ubpf_register_safe_helper_effects(vm, HELPER_IDENTITY_RW, spans, 1) == 0);
    TASK_CHECK(load_program(vm, code, sizeof(code) / sizeof(code[0])) == 0);
    reset_counters();
    TASK_CHECK(ubpf_exec_ex(vm, mem, sizeof(mem), &result, stack, sizeof(stack)) == -1);
    TASK_CHECK(helper_calls[HELPER_IDENTITY_RW] == 1);
    ubpf_destroy(vm);
    return 0;
}

const struct task_case task_cases[] = {
    {"preflight", "undefined_stack_read_rejected", preflight_undefined_stack_read},
    {"preflight", "readwrite_undefined_stack_rejected", preflight_readwrite_undefined_stack},
    {"preflight", "scalar_pointer_rejected", preflight_scalar_pointer},
    {"preflight", "handle_as_pointer_rejected", preflight_handle_as_pointer},
    {"preflight", "readonly_region_write_rejected", preflight_readonly_region_write},
    {"preflight", "pointer_length_rejected", preflight_pointer_length},
    {"preflight", "small_region_overrun_rejected", preflight_small_region_overrun},
    {"preflight", "zero_length_and_undefined_length", preflight_zero_length_and_undefined_length},
    {"preflight", "ub_off_provenance_still_enforced", preflight_ub_off_still_checks_provenance},
    {"preflight", "legacy_profile_ignores_effects", preflight_legacy_ignores_effects},
    {"preflight", "registration_validation", preflight_registration_validation},
    {"writes", "full_stack_write_and_content", writes_full_stack_write_and_content},
    {"writes", "full_input_region_write", writes_full_input_region_write},
    {"writes", "undefined_stack_becomes_defined", writes_undefined_stack_becomes_defined},
    {"writes", "spill_partial_overwrite_value_identical", writes_spill_partial_overwrite_value_identical},
    {"writes", "spill_partial_overwrite_loses_tag", writes_spill_partial_overwrite_loses_tag},
    {"writes", "read_span_preserves_spill_tag", writes_read_span_preserves_spill_tag},
    {"writes", "return_prefix_short_write", writes_return_prefix_short},
    {"writes", "return_prefix_negative", writes_return_prefix_negative},
    {"writes", "return_prefix_too_long", writes_return_prefix_too_long},
    {"writes", "return_prefix_zero_length_range", writes_return_prefix_zero_length_range},
    {"writes", "unwind_contract_ordering", writes_unwind_contract},
    {"dispatch", "rejected_before_dispatcher_runs", dispatch_rejected_before_dispatcher},
    {"dispatch", "happy_path_through_dispatcher", dispatch_happy_path_through_dispatcher},
    {"dispatch", "reregistration_semantics", dispatch_reregistration_semantics},
    {"dispatch", "repeat_execution_shadow_isolated", dispatch_repeat_execution_isolated},
    {"dispatch", "ub_off_spill_invalidation", dispatch_ub_off_still_invalidates_spills},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
