/**
 * @license
 * Copyright (c) 2025 Handsoncode. All rights reserved.
 */

import {addressKey, CellError, SimpleCellAddress} from './Cell'
import {DependencyGraph} from './DependencyGraph'
import {getRawValue, InternalScalarValue} from './interpreter/InterpreterValue'
import {FormulaVertex} from './DependencyGraph/FormulaVertex'

/**
 * Holds the per-component state of one iterative calculation run.
 *
 * While a cyclic strongly connected component is being iterated, the values stored in its formula
 * vertices are always one iteration ahead of the values the formulas are allowed to read. Every
 * read of a component cell is therefore served from the immutable snapshot taken when the previous
 * iteration ended, which makes the update simultaneous and independent of the vertex traversal
 * order. The snapshot starts as a zero vector.
 */
export class IterationController {
  private componentVertices: FormulaVertex[] = []
  private snapshot: Map<string, InternalScalarValue> = new Map()
  private tolerance: number = 0

  constructor(private readonly dependencyGraph: DependencyGraph) {
  }

  /**
   * Begins iterative calculation of a strongly connected component.
   *
   * The component members start from zero regardless of their previously stored values.
   */
  public start(vertices: FormulaVertex[], tolerance: number): void {
    this.componentVertices = vertices
    this.tolerance = tolerance
    this.snapshot = new Map()
    for (const vertex of vertices) {
      this.snapshot.set(this.key(vertex.getAddress(this.dependencyGraph.lazilyTransformingAstService)), 0)
      vertex.setCellValue(0)
    }
  }

  /**
   * Returns the value of a component cell as seen by the currently evaluated formulas,
   * i.e. the value from the previous iteration.
   */
  public read(address: SimpleCellAddress): MaybeSnapshotValue {
    const key = this.key(address)
    if (this.snapshot.has(key)) {
      return {found: true, value: this.snapshot.get(key) as InternalScalarValue}
    }
    return {found: false}
  }

  /**
   * Promotes the values just computed into the snapshot and tells whether the component
   * converged: the maximum absolute difference between the new and the old snapshot values
   * must not be greater than the configured tolerance.
   */
  public nextIteration(): {converged: boolean, failed: boolean} {
    const nextSnapshot: Map<string, InternalScalarValue> = new Map()
    let maxDifference = 0
    let failed = false
    for (const vertex of this.componentVertices) {
      const address = vertex.getAddress(this.dependencyGraph.lazilyTransformingAstService)
      const key = this.key(address)
      const value = vertex.getCellValue()
      const numericValue = getRawValue(value)
      if (typeof numericValue !== 'number' || !Number.isFinite(numericValue) || value instanceof CellError) {
        failed = true
      } else {
        const previous = this.snapshot.get(key) as number
        maxDifference = Math.max(maxDifference, Math.abs(numericValue - previous))
      }
      nextSnapshot.set(key, value as InternalScalarValue)
    }
    this.snapshot = nextSnapshot
    return {converged: !failed && maxDifference <= this.tolerance, failed}
  }

  public reset(): void {
    this.componentVertices = []
    this.snapshot = new Map()
  }

  private key(address: SimpleCellAddress): string {
    return addressKey(address)
  }
}

export interface MaybeSnapshotValue {
  found: boolean,
  value?: InternalScalarValue,
}
