// Copyright (c) 2026 The goleveldb Authors. All rights reserved.
//
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package leveldb

// mediumPageSize is the programming page size of the flash medium modelled by
// the power-cut harness (4 KiB pages programmed as 512-byte sectors).
//
// The medium does not guarantee that overwriting a page is atomic across a
// power loss: a page that was dirty when power was lost can come back with
// its new content, its previous content, all zeroes, or a torn mix of the
// first sectors new and the rest zero. Pages are also persisted independently
// and without ordering.
//
// The commit logs (the write-ahead journal and the manifest) therefore align
// every Sync boundary to this page size. Each synced commit epoch occupies
// whole pages that are never appended to again, so a power cut can only
// damage pages belonging to the not-yet-synced tail. Recovery replays the
// intact prefix and stops at the first damaged frame, which makes every
// acknowledged commit survive and keeps the recovered state a prefix of the
// acknowledged write history.
const mediumPageSize = 4096

// largeBatchTxThreshold is the internal-size floor at which a batch is
// committed through a transaction (a page-synced sorted table plus an
// aligned manifest commit) instead of the write-ahead journal, even when the
// configured WriteBuffer is larger. A batch at/above this size spans at least
// eight 4 KiB medium pages; the table/manifest commit path gives such a
// batch page-isolated durability under the non-power-safe flash model without
// depending on the caller's Sync flag or on the WriteBuffer setting.
const largeBatchTxThreshold = mediumPageSize * 8
