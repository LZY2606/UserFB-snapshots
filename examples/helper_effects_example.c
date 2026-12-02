// Copyright (c) 2026 uBPF contributors
// SPDX-License-Identifier: Apache-2.0

/*
 * Safe-profile helper effects example.
 *
 * A packet-copy helper reads an input span and writes a stack span through a
 * RETURN_PREFIX contract. The program registers the helper with
 * ubpf_register_safe_helper(), then attaches its memory effects with
 * ubpf_register_safe_helper_effects(). The interpreter validates every span
 * before the helper is entered and updates stack definedness and pointer
 * spill tags when it returns.
 */

#include "ubpf.h"
#include "../vm/ebpf.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define COPY_HELPER_INDEX 1u

/*
 * r1 = source pointer, r2 = source length, r3 = destination pointer,
 * r4 = destination capacity. Returns the number of bytes copied, clamped to
 * the capacity. A negative return means "nothing copied".
 */
static uint64_t
copy_helper(uint64_t p0, uint64_t p1, uint64_t p2, uint64_t p3, uint64_t p4)
{
    const uint8_t* src = (const uint8_t*)(uintptr_t)p0;
    uint8_t* dst = (uint8_t*)(uintptr_t)p2;
    size_t src_len = (size_t)p1;
    size_t capacity = (size_t)p3;
    size_t copied = src_len < capacity ? src_len : capacity;
    (void)p4;

    memmove(dst, src, copied);
    return (uint64_t)copied;
}

int
main(void)
{
    struct ubpf_vm* vm = ubpf_create();
    if (vm == NULL) {
        return 1;
    }

    if (ubpf_set_execution_profile(vm, UBPF_EXECUTION_PROFILE_SAFE) != 0) {
        ubpf_destroy(vm);
        return 1;
    }

    struct ubpf_safe_helper_descriptor descriptor = {
        .index = COPY_HELPER_INDEX,
        .name = "copy",
        .fn = copy_helper,
        .result_kind = UBPF_SAFE_HELPER_RESULT_SCALAR,
    };
    if (ubpf_register_safe_helper(vm, &descriptor) != 0) {
        ubpf_destroy(vm);
        return 1;
    }

    /*
     * Span 1: READ of [r1, r2) - the helper needs the source defined.
     * Span 2: RETURN_PREFIX WRITE of [r3, r4) - the int64_t return value is
     * the number of destination bytes actually defined.
     */
    struct ubpf_safe_helper_effect effects[] = {
        {
            .pointer_arg_index = 1,
            .length_arg_index = 2,
            .fixed_length = 0,
            .access = UBPF_SAFE_HELPER_ACCESS_READ,
            .write_commit = UBPF_SAFE_HELPER_WRITE_FULL,
        },
        {
            .pointer_arg_index = 3,
            .length_arg_index = 4,
            .fixed_length = 0,
            .access = UBPF_SAFE_HELPER_ACCESS_WRITE,
            .write_commit = UBPF_SAFE_HELPER_WRITE_RETURN_PREFIX,
        },
    };
    if (ubpf_register_safe_helper_effects(vm, COPY_HELPER_INDEX, effects, 2) != 0) {
        ubpf_destroy(vm);
        return 1;
    }

    /*
     * r6 = r10 - 16            ; destination on the BPF stack
     * r1 = input pointer       ; source (already in r1 at entry)
     * r2 = input length        ; already in r2
     * r3 = r6
     * r4 = 16
     * r5 = 0
     * call 1
     * exit                     ; r0 holds the copied prefix length
     */
    struct ebpf_inst program[] = {
        {.opcode = EBPF_OP_MOV64_REG, .dst = 6, .src = 10},
        {.opcode = EBPF_OP_ADD64_IMM, .dst = 6, .imm = -16},
        {.opcode = EBPF_OP_MOV64_REG, .dst = 3, .src = 6},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 4, .imm = 16},
        {.opcode = EBPF_OP_MOV64_IMM, .dst = 5, .imm = 0},
        {.opcode = EBPF_OP_CALL, .imm = (int)COPY_HELPER_INDEX},
        {.opcode = EBPF_OP_EXIT},
    };

    char* errmsg = NULL;
    if (ubpf_load(vm, program, sizeof(program), &errmsg) != 0) {
        fprintf(stderr, "load failed: %s\n", errmsg ? errmsg : "unknown");
        free(errmsg);
        ubpf_destroy(vm);
        return 1;
    }

    uint8_t input[8] = {10, 20, 30, 40, 50, 60, 70, 80};
    uint64_t result = 0;
    int rc = ubpf_exec(vm, input, sizeof(input), &result);
    if (rc != 0) {
        fprintf(stderr, "execution rejected\n");
        ubpf_destroy(vm);
        return 1;
    }

    printf("copy helper returned prefix length %llu\n", (unsigned long long)result);
    ubpf_destroy(vm);
    return result == sizeof(input) ? 0 : 1;
}
