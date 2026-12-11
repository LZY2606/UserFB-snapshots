/* -*- Mode: C; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/*
 * bulk.h - Fast bulk construction of double-array/tail structures
 *
 * This is an internal helper used by trie_bulk_store()/trie_bulk_delete().
 * It builds a standard libdatrie DArray + Tail pair from a complete set of
 * key/data records in a single pass, avoiding the quadratic relocation and
 * free-list scans of incremental insertion on shuffled input.
 */

#ifndef __BULK_H
#define __BULK_H

#include "triedefs.h"
#include "alpha-map.h"
#include "trie.h"
#include "darray.h"
#include "tail.h"

/*
 * Build fresh DArray and Tail objects containing exactly the given records.
 *
 * Records are applied in array order: duplicate keys resolve to the last
 * record's data (matching sequential trie_store() overwrite semantics).
 * Keys containing characters outside @a am's mapped alphabet are skipped
 * (matching a failed trie_store()).
 *
 * On success, *out_da and *out_tail are new objects owned by the caller;
 * the caller is responsible for da_free()/tail_free() (or for installing
 * them into a Trie and freeing the previous pair).
 */
Bool bulk_build (const AlphaMap          *am,
                 const TrieBulkEntry     *entries,
                 int                      n,
                 DArray                 **out_da,
                 Tail                   **out_tail);

#endif /* __BULK_H */
