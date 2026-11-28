/*
 * Copyright (c) 2020 Bitdefender
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef BDSHEMU_GRAPH_H_
#define BDSHEMU_GRAPH_H_

#include "../../inc/bdshemu.h"


//
// Internal graph builder hooks, used by ShemuX86Emulate. The builder is stored inside SHEMU_CONTEXT.GraphContext
// while ShemuEmulateGraph runs. Regular ShemuEmulate never creates a builder, and GraphContext stays NULL.
//

// Create a fresh builder. Returns NULL on allocation failure.
void *
ShemuGraphBuilderCreate(void);

// Copy the caller's graph-relevant emulation options into the builder. The emulator calls this right before the
// emulation loop, after all input validation and after the SHEMU_OPT_DIRECT_MAPPED_SHELL forcing has taken place.
// This is purely informational for the graph; it never changes emulation behavior.
void
ShemuGraphBuilderSetOptions(
    void *Builder,
    ND_UINT64 Options
    );

// Release a builder created by ShemuGraphBuilderCreate.
void
ShemuGraphBuilderFree(
    void *Builder
    );

// Move the builder storage into a caller-owned graph object. The builder and the graph share the same heap storage;
// a NULL builder yields NULL.
PSHEMU_GRAPH
ShemuGraphBuilderFinish(
    void *Builder
    );

// Record one successfully executed outer instruction. Rip is the original linear address, Instrux is the decoded
// instruction (its instruction bytes are copied), Transfer is one of SHEMU_GRAPH_NODE_* and EdgeKind is the kind of
// the edge which will lead from this node to the next successfully executed one. Any pending edge is emitted with
// the kind stored by the previous instruction. Returns ND_FALSE on allocation failure.
ND_BOOL
ShemuGraphRecordInstruction(
    void *Builder,
    ND_UINT64 Rip,
    const INSTRUX *Instrux,
    ND_UINT32 Transfer,
    ND_UINT32 EdgeKind
);

// Record the stop of an instruction which did not complete successfully. The builder keeps the attempted address,
// the original status and the given next RIP (the RIP left behind by the last successful instruction). A NULL
// builder is allowed.
void
ShemuGraphRecordTermination(
    void *Builder,
    ND_UINT64 AttemptedRip,
    SHEMU_STATUS Status,
    ND_UINT32 Reason,
    ND_UINT64 LastSuccessNextRip
    );

// True if the builder already holds a termination record.
ND_BOOL
ShemuGraphHasTermination(
    void *Builder
    );

#endif // BDSHEMU_GRAPH_H_
