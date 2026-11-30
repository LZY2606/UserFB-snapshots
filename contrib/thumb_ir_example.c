/* Capstone Disassembly Engine */
/*
 * Small C example for the symbolic Thumb expression-graph lifter.
 *
 * Build against a Capstone build that has ARM support enabled:
 *   cc -std=c99 -Iinclude contrib/thumb_ir_example.c \
 *      <build-dir>/libcapstone.a -o thumb_ir_example
 *
 * The example lifts a fragment, evaluates the final registers and one
 * memory byte under two different symbolic inputs, and walks the graph to
 * show that every child node id is smaller than its user's id.
 */

#include <capstone/thumb_ir.h>
#include <stdio.h>
#include <string.h>

/* A tiny 256-byte backing store standing in for firmware memory. */
struct firmware_mem {
	uint8_t bytes[256];
	unsigned reads; /* number of entry-memory bytes actually fetched */
};

static int read8(void *user_data, uint32_t address, uint8_t *value)
{
	struct firmware_mem *mem = (struct firmware_mem *)user_data;
	if (address >= sizeof(mem->bytes))
		return -1; /* a real load outside this range would fault */
	++mem->reads;
	*value = mem->bytes[address];
	return 0;
}

static const char *type_name(tir_type_t type)
{
	switch (type) {
	case TIR_TYPE_I1: return "i1";
	case TIR_TYPE_I32: return "i32";
	case TIR_TYPE_MEM: return "mem";
	default: return "?";
	}
}

int main(void)
{
	/*
	 * 0x1000: movw r0, #0x1234
	 * 0x1004: movt r0, #0x5678    ; r0 := 0x56781234, flags untouched
	 * 0x1008: it   eq
	 * 0x100a: ldreq r2, [r3]      ; gated by the ENTRY Z flag
	 * 0x100c: adds r1, r0, #1     ; r1 := r0 + 1, flags updated afterwards
	 */
	static const uint8_t code[] = {
		0x41, 0xf2, 0x34, 0x20,
		0xc5, 0xf2, 0x78, 0x60,
		0x08, 0xbf,
		0x1a, 0x68,
		0x01, 0x31
	};

	cs_thumb_ir *graph = NULL;
	cs_thumb_ir_lift_error error;
	tir_status_t status;
	struct firmware_mem mem;
	cs_thumb_ir_input input;
	uint32_t i;

	memset(&mem, 0, sizeof(mem));
	mem.bytes[0x40] = 0x78;
	mem.bytes[0x41] = 0x56;
	mem.bytes[0x42] = 0x34;
	mem.bytes[0x43] = 0x12;

	status = cs_thumb_ir_lift(code, sizeof(code), 0x1000, &graph, &error);
	if (status != TIR_OK) {
		printf("lift failed at 0x%x: %s\n", error.address,
				cs_thumb_ir_strerror(status));
		return 1;
	}

	printf("lifted %u instructions into %u nodes\n",
			cs_thumb_ir_insn_count(graph),
			cs_thumb_ir_node_count(graph));

	/* Every child precedes its user: the node array is already topologically
	 * ordered, so a plain id walk reaches dependencies first. */
	for (i = 0; i < cs_thumb_ir_node_count(graph); ++i) {
		cs_thumb_ir_node node;
		unsigned k;
		if (cs_thumb_ir_get_node(graph, i, &node) != TIR_OK)
			return 2;
		for (k = 0; k < node.child_count; ++k) {
			if (node.child[k] >= i) {
				printf("topology broken at node %u\n", i);
				return 3;
			}
		}
		if (node.op == TIR_OP_ENTRY_REG)
			printf("  node %u: entry r%d (%s)\n", i, node.entry_reg,
					type_name(node.type));
	}

	/* Two independent evaluations of the same graph, with different inputs. */
	for (i = 0; i < 2; ++i) {
		uint32_t r0, r1, r2;
		int z;
		uint8_t byte;

		memset(&input, 0, sizeof(input));
		input.read8 = read8;
		input.read8_user = &mem;
		input.regs[2] = 0xcafebabeu; /* kept when the load is predicated off */
		input.regs[3] = 0x40;
		mem.reads = 0; /* count only this run's entry-memory accesses */

		if (i == 0)
			input.flags[TIR_FLAG_Z] = 1; /* EQ true: the load runs */
		else
			input.flags[TIR_FLAG_Z] = 0; /* EQ false: load is skipped */

		if (cs_thumb_ir_eval_reg(graph, 0, &input, &r0) != TIR_OK ||
				cs_thumb_ir_eval_reg(graph, 1, &input, &r1) != TIR_OK ||
				cs_thumb_ir_eval_reg(graph, 2, &input, &r2) != TIR_OK ||
				cs_thumb_ir_eval_flag(graph, TIR_FLAG_Z, &input, &z) != TIR_OK ||
				cs_thumb_ir_eval_byte(graph, 0x40, &input, &byte) != TIR_OK) {
			printf("evaluation failed\n");
			return 4;
		}

		printf("run %u (entry Z=%d): r0=0x%08x r1=0x%08x r2=0x%08x final Z=%d "
				"mem[0x40]=0x%02x entry-reads=%u\n",
				i, i == 0 ? 1 : 0, r0, r1, r2, z, byte, mem.reads);
	}

	cs_thumb_ir_free(graph);
	puts("thumb_ir_example ok");
	return 0;
}
