/**
 * @license
 * Copyright (c) 2025 Handsoncode. All rights reserved.
 */

import {AbsoluteCellRange} from './AbsoluteCellRange'
import {absolutizeDependencies} from './absolutizeDependencies'
import {CellError, ErrorType, SimpleCellAddress} from './Cell'
import {Config} from './Config'
import {ContentChanges} from './ContentChanges'
import {ArrayFormulaVertex, DependencyGraph, RangeVertex, Vertex} from './DependencyGraph'
import {FormulaVertex} from './DependencyGraph/FormulaVertex'
import {SccSubgraphStep} from './DependencyGraph/TopSort'
import {Interpreter} from './interpreter/Interpreter'
import {InterpreterState} from './interpreter/InterpreterState'
import {EmptyValue, getRawValue, InterpreterValue, isExtendedNumber} from './interpreter/InterpreterValue'
import {SimpleRangeValue} from './SimpleRangeValue'
import {LazilyTransformingAstService} from './LazilyTransformingAstService'
import {ColumnSearchStrategy} from './Lookup/SearchStrategy'
import {Ast, AstNodeType, ProcedureAst, collectDependencies, RelativeDependency} from './parser'
import {Statistics, StatType} from './statistics'

export class Evaluator {

  constructor(
    private readonly config: Config,
    private readonly stats: Statistics,
    public readonly interpreter: Interpreter,
    private readonly lazilyTransformingAstService: LazilyTransformingAstService,
    private readonly dependencyGraph: DependencyGraph,
    private readonly columnSearch: ColumnSearchStrategy,
  ) {
  }

  public run(): void {
    this.stats.start(StatType.TOP_SORT)
    const iterativeSteps = this.config.iterativeCalculation
      ? this.dependencyGraph.sccSubgraphFrom(this.dependencyGraph.graph.getNodes()).steps
      : undefined
    const topSortResult = this.config.iterativeCalculation ? undefined : this.dependencyGraph.topSortWithScc()
    this.stats.end(StatType.TOP_SORT)

    this.stats.measure(StatType.EVALUATION, () => {
      if (iterativeSteps !== undefined) {
        this.runIterativeSteps(iterativeSteps, ContentChanges.empty())
      } else if (topSortResult !== undefined) {
        this.recomputeFormulas(topSortResult.cycled, topSortResult.sorted)
      }
    })
  }

  public partialRun(vertices: Vertex[]): ContentChanges {
    const changes = ContentChanges.empty()

    this.stats.measure(StatType.EVALUATION, () => {
      if (!this.config.iterativeCalculation) {
        this.dependencyGraph.graph.getTopSortedWithSccSubgraphFrom(vertices,
          (vertex: Vertex) => this.recomputeVertex(vertex, changes),
          (vertex: Vertex) => this.processVertexOnCycle(vertex, changes),
        )
      } else {
        this.runIterativeSubgraph(vertices, changes)
      }
    })
    return changes
  }

  public runAndForget(ast: Ast, address: SimpleCellAddress, dependencies: RelativeDependency[]): InterpreterValue {
    const tmpRanges: RangeVertex[] = []
    for (const dep of absolutizeDependencies(dependencies, address)) {
      if (dep instanceof AbsoluteCellRange) {
        const range = dep
        if (this.dependencyGraph.getRange(range.start, range.end) === undefined) {
          const rangeVertex = new RangeVertex(range)
          this.dependencyGraph.rangeMapping.addOrUpdateVertex(rangeVertex)
          tmpRanges.push(rangeVertex)
        }
      }
    }
    const ret = this.evaluateAstToCellValue(ast, new InterpreterState(address, this.config.useArrayArithmetic))

    tmpRanges.forEach((rangeVertex) => {
      this.dependencyGraph.rangeMapping.removeVertexIfExists(rangeVertex)
    })

    return ret
  }

  /**
   * Recalculates the value of a single vertex assuming its dependencies have already been recalculated
   */
  private recomputeVertex(vertex: Vertex, changes: ContentChanges): boolean {
    if (vertex instanceof FormulaVertex) {
      const currentValue = vertex.isComputed() ? vertex.getCellValue() : undefined
      const newCellValue = this.recomputeFormulaVertexValue(vertex)
      if (newCellValue !== currentValue) {
        const address = vertex.getAddress(this.lazilyTransformingAstService)
        changes.addChange(newCellValue, address)
        this.columnSearch.change(getRawValue(currentValue), getRawValue(newCellValue), address)
        return true
      }
      return false
    } else if (vertex instanceof RangeVertex) {
      vertex.clearCache()
      return true
    } else {
      return true
    }
  }

  /**
   * Processes a vertex that is part of a cycle in dependency graph
   */
  private processVertexOnCycle(vertex: Vertex, changes: ContentChanges): void {
    if (vertex instanceof RangeVertex) {
      vertex.clearCache()
    } else if (vertex instanceof FormulaVertex) {
      const address = vertex.getAddress(this.lazilyTransformingAstService)
      this.columnSearch.remove(getRawValue(vertex.valueOrUndef()), address)
      const error = new CellError(ErrorType.CYCLE, undefined, vertex)
      vertex.setCellValue(error)
      changes.addChange(error, address)
    }
  }

  /**
   * Recalculates formulas in the topological sort order
   */
  private recomputeFormulas(cycled: Vertex[], sorted: Vertex[]): void {
    cycled.forEach((vertex: Vertex) => {
      if (vertex instanceof FormulaVertex) {
        vertex.setCellValue(new CellError(ErrorType.CYCLE, undefined, vertex))
      }
    })
    sorted.forEach((vertex: Vertex) => {
      if (vertex instanceof FormulaVertex) {
        const newCellValue = this.recomputeFormulaVertexValue(vertex)
        const address = vertex.getAddress(this.lazilyTransformingAstService)
        this.columnSearch.add(getRawValue(newCellValue), address)
      } else if (vertex instanceof RangeVertex) {
        vertex.clearCache()
      }
    })
  }

  /**
   * Recomputes the subgraph reachable from the modified vertices with iterative calculation
   * enabled. Every cyclic strongly connected component is iterated from zero on its own, and the
   * formulas outside of cycles keep the ordinary single-pass evaluation.
   */
  private runIterativeSubgraph(vertices: Vertex[], changes: ContentChanges): void {
    this.runIterativeSteps(this.dependencyGraph.sccSubgraphFrom(vertices).steps, changes)
  }

  private runIterativeSteps(steps: SccSubgraphStep<Vertex>[], changes: ContentChanges): void {
    for (const step of steps) {
      if (step.kind === 'scc') {
        const formulas = step.nodes.filter((vertex): vertex is FormulaVertex => vertex instanceof FormulaVertex)
        if (formulas.length > 0) {
          this.iterateComponent(formulas, changes)
        } else {
          for (const vertex of step.nodes) {
            if (vertex instanceof RangeVertex) {
              vertex.clearCache()
            }
          }
        }
      } else {
        this.recomputeVertex(step.node, changes)
      }
    }
  }

  /**
   * Runs the fixed-point iteration of one cyclic strongly connected component.
   *
   * The component starts from a zero vector. In every round each formula is evaluated against the
   * immutable snapshot of the previous round, so ordinary references, SUM ranges and criterion
   * ranges all read the same previous-round values regardless of vertex order. The component
   * succeeds when the maximum absolute change of its members is not greater than the configured
   * tolerance; otherwise its formulas become `#CYCLE!` after the iteration limit is reached or as
   * soon as a member produces a non-numeric, non-finite or erroneous value.
   */
  private iterateComponent(formulas: FormulaVertex[], changes: ContentChanges): void {
    const unsupported = formulas.some((vertex) =>
      vertex instanceof ArrayFormulaVertex || this.hasVolatileFunction(vertex))

    for (const vertex of formulas) {
      const address = vertex.getAddress(this.lazilyTransformingAstService)
      this.columnSearch.remove(getRawValue(vertex.valueOrUndef()), address)
    }

    if (unsupported) {
      this.failComponent(formulas, changes)
      return
    }

    const controller = this.dependencyGraph.iterationController
    controller.start(formulas, this.config.iterationTolerance)
    const involvedRanges = this.collectComponentRanges(formulas)

    let converged = false
    let failed = false
    try {
      for (let round = 0; round < this.config.iterationLimit; round++) {
        involvedRanges.forEach((rangeVertex) => rangeVertex.clearCache())

        for (const vertex of formulas) {
          const value = this.recomputeFormulaVertexValue(vertex)
          if (!this.isFiniteNumeric(value)) {
            failed = true
          }
        }

        const iterationResult = controller.nextIteration()
        failed = failed || iterationResult.failed
        converged = iterationResult.converged
        if (failed || converged) {
          break
        }
      }
    } finally {
      controller.reset()
    }

    if (failed || !converged) {
      this.failComponent(formulas, changes)
      return
    }

    for (const vertex of formulas) {
      const address = vertex.getAddress(this.lazilyTransformingAstService)
      const value = vertex.getCellValue()
      changes.addChange(value, address)
      this.columnSearch.add(getRawValue(value), address)
    }
  }

  private failComponent(formulas: FormulaVertex[], changes: ContentChanges): void {
    for (const vertex of formulas) {
      const address = vertex.getAddress(this.lazilyTransformingAstService)
      const error = new CellError(ErrorType.CYCLE, undefined, vertex)
      vertex.setCellValue(error)
      changes.addChange(error, address)
    }
  }

  /**
   * Collects the range vertices read by the component formulas, together with the smaller-prefix
   * ranges they rely on. Their SUM and SUMIF/SUMIFS caches must be rebuilt in every round so
   * ranges and criteria never reuse the previous round's aggregated results, including values
   * cached behind the smaller-range optimization.
   */
  private collectComponentRanges(formulas: FormulaVertex[]): RangeVertex[] {
    const ranges: Set<RangeVertex> = new Set()
    for (const vertex of formulas) {
      const address = vertex.getAddress(this.lazilyTransformingAstService)
      const formula = vertex.getFormula(this.lazilyTransformingAstService)
      const dependencies = absolutizeDependencies(collectDependencies(formula, this.dependencyGraph.functionRegistry), address)
      for (const dependency of dependencies) {
        if (dependency instanceof AbsoluteCellRange) {
          this.collectRangeWithSmallerRanges(dependency, ranges)
        }
      }
    }
    return Array.from(ranges.values())
  }

  private collectRangeWithSmallerRanges(range: AbsoluteCellRange, ranges: Set<RangeVertex>): void {
    let current: AbsoluteCellRange = range
    for (;;) {
      const rangeVertex = this.dependencyGraph.getRange(current.start, current.end)
      if (rangeVertex === undefined || ranges.has(rangeVertex)) {
        return
      }
      ranges.add(rangeVertex)
      const {smallerRangeVertex} = this.dependencyGraph.rangeMapping.findSmallerRange(current)
      if (smallerRangeVertex === undefined || !this.dependencyGraph.existsEdge(smallerRangeVertex, rangeVertex)) {
        return
      }
      current = smallerRangeVertex.range
    }
  }

  private walkAstChildren(ast: Ast, walk: (node: Ast) => void): void {
    const binary = ast as { left?: Ast, right?: Ast, value?: Ast, expression?: Ast, args?: Ast[] | Ast[][], start?: unknown, end?: unknown }
    if (binary.left !== undefined) {
      walk(binary.left)
    }
    if (binary.right !== undefined) {
      walk(binary.right)
    }
    if (binary.value !== undefined && this.isAst(binary.value)) {
      walk(binary.value)
    }
    if (binary.expression !== undefined && this.isAst(binary.expression)) {
      walk(binary.expression)
    }
    if (Array.isArray(binary.args)) {
      for (const arg of binary.args) {
        if (this.isAst(arg)) {
          walk(arg)
        } else if (Array.isArray(arg)) {
          arg.forEach((nested) => {
            if (this.isAst(nested)) {
              walk(nested)
            }
          })
        }
      }
    }
  }

  private isAst(value: unknown): value is Ast {
    return typeof value === 'object' && value !== null && typeof (value as { type?: unknown }).type === 'string'
  }

  private hasVolatileFunction(vertex: FormulaVertex): boolean {
    const formula = vertex.getFormula(this.lazilyTransformingAstService)
    let volatile = false
    const walk = (ast: Ast): void => {
      if (volatile) {
        return
      }
      if (ast.type === AstNodeType.FUNCTION_CALL) {
        if (this.dependencyGraph.functionRegistry.isFunctionVolatile((ast as ProcedureAst).procedureName)) {
          volatile = true
          return
        }
        ast.args.forEach(walk)
      } else {
        this.walkAstChildren(ast, walk)
      }
    }
    walk(formula)
    return volatile
  }

  private isFiniteNumeric(value: InterpreterValue): boolean {
    if (value instanceof CellError || value instanceof SimpleRangeValue || value === EmptyValue) {
      return false
    }
    if (isExtendedNumber(value)) {
      return Number.isFinite(getRawValue(value))
    }
    return false
  }

  private recomputeFormulaVertexValue(vertex: FormulaVertex): InterpreterValue {
    const address = vertex.getAddress(this.lazilyTransformingAstService)
    if (vertex instanceof ArrayFormulaVertex && (vertex.array.size.isRef || !this.dependencyGraph.isThereSpaceForArray(vertex))) {
      return vertex.setNoSpace()
    } else {
      const formula = vertex.getFormula(this.lazilyTransformingAstService)
      const newCellValue = this.evaluateAstToCellValue(formula, new InterpreterState(address, this.config.useArrayArithmetic, vertex))
      return vertex.setCellValue(newCellValue)
    }
  }

  private evaluateAstToCellValue(ast: Ast, state: InterpreterState): InterpreterValue {
    const interpreterValue = this.interpreter.evaluateAst(ast, state)
    if (interpreterValue instanceof SimpleRangeValue) {
      return interpreterValue
    } else if (interpreterValue === EmptyValue && this.config.evaluateNullToZero) {
      return 0
    } else {
      return interpreterValue
    }
  }
}
