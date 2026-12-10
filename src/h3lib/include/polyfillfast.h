/*
 * Copyright 2026 Uber Technologies, Inc.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *         http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
/** @file polyfillfast.h
 * @brief   Faster internal implementations of polygonToCells (center
 *          containment) and compactCells that produce results identical to
 *          the reference algorithms.
 */

#ifndef POLYFILLFAST_H
#define POLYFILLFAST_H

#include "h3api.h"

/**
 * Fast polygon-to-cells fill. Produces exactly the same cell set as
 * polygonToCells with containment determined by cell center point-in-polygon
 * testing. Output is written densely (no zero gaps) but is not sorted.
 *
 * @return E_SUCCESS on success, an H3 error code otherwise. A return of
 * E_FAILED indicates the caller should fall back to the trace-based algo.
 */
H3Error _polygonToCellsFast(const GeoPolygon *geoPolygon, int res,
                            uint32_t flags, H3Index *out);

/**
 * Fast compaction. Produces exactly the same output and error codes as
 * compactCells, including E_DUPLICATE_INPUT and E_CELL_INVALID (reserved
 * bits) behavior.
 */
H3Error _compactCellsFast(const H3Index *h3Set, H3Index *compactedSet,
                          int64_t numHexes);

#endif
