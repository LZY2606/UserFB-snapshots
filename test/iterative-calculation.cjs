'use strict'

/**
 * Regression cases for opt-in iterative calculation.
 *
 * Every check.cell reads a value from a real HyperFormula workbook built through the public
 * buildFromArray/buildFromSheets and setCellContents APIs. Groups follow the protocol described
 * in task_support/README.md: rounds, ranges, edits and failure, each an async function receiving
 * {HyperFormula, check}.
 */

const baseConfig = (overrides = {}) => ({
  licenseKey: 'gpl-v3',
  useColumnIndex: true,
  iterativeCalculation: true,
  ...overrides,
})

const addr = (col, row = 0, sheet = 0) => ({sheet, col, row})

const cases = {
  /**
   * Simultaneous previous-round reads and convergence/limit semantics on plain cell references.
   */
  async rounds({HyperFormula, check}) {
    // One round: both formulas must read the zero vector, never each other's freshly computed value.
    let hf = HyperFormula.buildFromArray(
      [['=(B1+1)/2', '=(A1+1)/2']],
      baseConfig({iterationLimit: 1, iterationTolerance: 0.6}),
    )
    check.cell(hf, addr(0), 0.5)
    check.cell(hf, addr(1), 0.5)
    hf.destroy()

    // The same two formulas converge to the fixed point A1=B1=1 with the default limits.
    hf = HyperFormula.buildFromArray([['=(B1+1)/2', '=(A1+1)/2']], baseConfig())
    check.cell(hf, addr(0), 1, 1e-7)
    check.cell(hf, addr(1), 1, 1e-7)
    hf.destroy()

    // Three-member cycle A1=B1, B1=C1, C1=A1/2+1 converges to 2 regardless of traversal order.
    hf = HyperFormula.buildFromArray([['=B1', '=C1', '=A1/2+1']], baseConfig())
    check.cell(hf, addr(0), 2, 1e-7)
    check.cell(hf, addr(2), 2, 1e-7)
    hf.destroy()

    // Re-iterating the same formula from zero must not reuse prior-round results: after the edit
    // the single-round workbook exposes the first-round vector, matching a freshly built engine.
    const oneRoundConfig = baseConfig({iterationLimit: 1, iterationTolerance: 0.6})
    hf = HyperFormula.buildFromArray([['=(B1+1)/2', '=(A1+1)/2']], oneRoundConfig)
    hf.setCellContents(addr(0), '=(B1+1)/2')
    const reEdited = HyperFormula.buildFromArray([['=(B1+1)/2', '=(A1+1)/2']], oneRoundConfig)
    check.cell(hf, addr(0), reEdited.getCellValue(addr(0)), 0)
    check.cell(hf, addr(1), reEdited.getCellValue(addr(1)), 0)
    reEdited.destroy()
    hf.destroy()
  },

  /**
   * Range aggregates inside cycles: SUM over feedback ranges, large ranges reusing smaller-range
   * caches, and SUMIF/SUMIFS whose criterion and sum ranges change between iterations.
   */
  async ranges({HyperFormula, check}) {
    // A1=SUM(B1:B2)/2, B1=A1/2+1, B2=1 converges to A1=4/3, B1=5/3.
    const feedbackSheet = (b2) => [
      ['=SUM(B1:B2)/2', '=A1/2+1'],
      [null, b2],
    ]
    let hf = HyperFormula.buildFromArray(feedbackSheet(1), baseConfig())
    check.cell(hf, addr(0), 4 / 3, 1e-7)
    check.cell(hf, addr(1), 5 / 3, 1e-7)
    hf.destroy()

    // Large SUM range reusing the smaller-prefix B1:B9 cache held by another formula.
    const bigRangeRows = [
      [null, '=A1+1', null, '=SUM(B1:B9)'],
    ]
    for (let i = 1; i < 10; i++) {
      bigRangeRows.push([null, 1])
    }
    const bigRangeFinal = bigRangeRows.map((row) => [...row])
    bigRangeFinal[0][0] = '=SUM(B1:B10)/4'
    hf = HyperFormula.buildFromArray(bigRangeRows, baseConfig())
    hf.setCellContents(addr(0), '=SUM(B1:B10)/4')
    check.cell(hf, addr(0), 10 / 3, 1e-6)
    check.cell(hf, addr(1), 13 / 3, 1e-6)
    const bigRangeFresh = HyperFormula.buildFromArray(bigRangeFinal, baseConfig())
    check.equal(Math.abs(hf.getCellValue(addr(0)) - bigRangeFresh.getCellValue(addr(0))) < 1e-12, true)
    bigRangeFresh.destroy()
    hf.destroy()

    // SUMIF with a criterion range that flips between iterations:
    // round 1 reads B1=0 (excluded), round 2 reads B1=1 (included) so A1 settles at 5 and B1 at 6.
    hf = HyperFormula.buildFromArray([
      ['=SUMIF(B1:B2,">0",C1:C2)', '=A1+1', 5],
    ], baseConfig())
    check.cell(hf, addr(0), 5, 1e-7)
    check.cell(hf, addr(1), 6, 1e-7)
    hf.destroy()

    // SUMIFS where the sum range itself is a cyclic member converges to A1=C1=2.
    hf = HyperFormula.buildFromArray([
      ['=SUMIFS(C1:C2,B1:B2,">2")', 5, '=A1/2+1'],
    ], baseConfig())
    check.cell(hf, addr(0), 2, 1e-7)
    check.cell(hf, addr(2), 2, 1e-7)
    hf.destroy()
  },

  /**
   * Edits that merge, split and re-form cycles, cross-sheet components, downstream consumers,
   * the exported change list and the MATCH column index. Edited results are cross-checked against
   * workbooks built from scratch with the same formulas.
   */
  async edits({HyperFormula, check}) {
    const feedbackSheet = (b2) => [
      ['=SUM(B1:B2)/2', '=A1/2+1'],
      [null, b2],
    ]
    const hf = HyperFormula.buildFromArray(feedbackSheet(1), baseConfig())
    check.cell(hf, addr(0), 4 / 3, 1e-7)
    check.cell(hf, addr(1), 5 / 3, 1e-7)

    const changes = hf.setCellContents(addr(1, 1), 2)
    check.cell(hf, addr(0), 2, 1e-7)
    check.cell(hf, addr(1), 2, 1e-7)
    check.equal(changes.some((change) => change.address.col === 0 && change.address.row === 0), true)

    const fresh = HyperFormula.buildFromArray(feedbackSheet(2), baseConfig())
    check.equal(Math.abs(hf.getCellValue(addr(0)) - fresh.getCellValue(addr(0))) < 1e-12, true)
    check.equal(Math.abs(hf.getCellValue(addr(1)) - fresh.getCellValue(addr(1))) < 1e-12, true)
    fresh.destroy()

    // Merge an acyclic pair into a diverging cycle, split it again and re-form a converging cycle.
    hf.setCellContents(addr(0), '=B1+1')
    hf.setCellContents(addr(1), '=2')
    check.cell(hf, addr(0), 3)
    hf.setCellContents(addr(1), '=A1+1')
    check.cell(hf, addr(0), {type: 'CYCLE'})
    check.cell(hf, addr(1), {type: 'CYCLE'})
    hf.setCellContents(addr(1), 5)
    check.cell(hf, addr(0), 6)
    const splitFresh = HyperFormula.buildFromArray([['=B1+1', 5]], baseConfig())
    check.cell(splitFresh, addr(0), hf.getCellValue(addr(0)))
    splitFresh.destroy()
    hf.setCellContents(addr(1), '=A1/2')
    check.cell(hf, addr(0), 2, 1e-7)
    check.cell(hf, addr(1), 1, 1e-7)
    const reformedFresh = HyperFormula.buildFromArray([['=B1+1', '=A1/2']], baseConfig())
    check.equal(Math.abs(hf.getCellValue(addr(0)) - reformedFresh.getCellValue(addr(0))) < 1e-12, true)
    reformedFresh.destroy()

    // Cross-sheet cyclic component plus a downstream MATCH over the finished component values.
    const crossSheetData = {
      First: [['=Second!A1+1', '=ROUND(First!A1,0)'], [null, '=MATCH(1,B1:B1,0)']],
      Second: [['=First!A1/3']],
    }
    const crossSheets = HyperFormula.buildFromSheets(crossSheetData, baseConfig())
    check.cell(crossSheets, addr(0, 0, 0), 1.5, 1e-6)
    check.cell(crossSheets, addr(0, 0, 1), 0.5, 1e-6)
    check.cell(crossSheets, addr(1, 1, 0), 1)
    crossSheets.setCellContents(addr(0, 0, 1), '=First!A1/4')
    // x = y+1 and y = x/4 -> x = 4/3, y = 1/3
    check.cell(crossSheets, addr(0, 0, 0), 4 / 3, 1e-6)
    const crossFreshData = {
      First: [['=Second!A1+1', '=ROUND(First!A1,0)'], [null, '=MATCH(1,B1:B1,0)']],
      Second: [['=First!A1/4']],
    }
    const crossFresh = HyperFormula.buildFromSheets(crossFreshData, baseConfig())
    check.equal(Math.abs(crossSheets.getCellValue(addr(0, 0, 0)) - crossFresh.getCellValue(addr(0, 0, 0))) < 1e-12, true)
    crossFresh.destroy()
    crossSheets.destroy()
    hf.destroy()
  },

  /**
   * Failure paths: iteration limit, non-numeric/non-finite values, errors, volatile functions and
   * array formulas inside a cycle all produce #CYCLE! which propagates to dependents. Also covers
   * config validation and the retained default #CYCLE! behavior when iteration is switched off.
   */
  async failure({HyperFormula, check}) {
    // Diverging affine system cannot settle within the limit: every member becomes #CYCLE!.
    let hf = HyperFormula.buildFromArray(
      [['=B1*2+1', '=A1*2', '=A1+1']],
      baseConfig({iterationLimit: 5}),
    )
    check.cell(hf, addr(0), {type: 'CYCLE'})
    check.cell(hf, addr(1), {type: 'CYCLE'})
    check.cell(hf, addr(2), {type: 'CYCLE'})
    hf.destroy()

    // Non-numeric member value fails the whole component.
    hf = HyperFormula.buildFromArray([['=B1&"x"', '=A1+1']], baseConfig({iterationLimit: 5}))
    check.cell(hf, addr(0), {type: 'CYCLE'})
    check.cell(hf, addr(1), {type: 'CYCLE'})
    hf.destroy()

    // A formula error inside the cycle is reported as #CYCLE! and propagates downstream.
    hf = HyperFormula.buildFromArray([['=1/0+B1', '=A1+1', '=A1']], baseConfig({iterationLimit: 10}))
    check.cell(hf, addr(0), {type: 'CYCLE'})
    check.cell(hf, addr(2), {type: 'CYCLE'})
    hf.destroy()

    // Volatile functions and array formulas are not iterated.
    hf = HyperFormula.buildFromArray([['=RAND()+B1', '=A1+1']], baseConfig({iterationLimit: 3}))
    check.cell(hf, addr(0), {type: 'CYCLE'})
    check.cell(hf, addr(1), {type: 'CYCLE'})
    hf.destroy()
    hf = HyperFormula.buildFromArray([['=ARRAYFORMULA(B1:B2+1)', '=A1+1', '=B1+1']], baseConfig({iterationLimit: 3}))
    check.cell(hf, addr(1), {type: 'CYCLE'})
    check.cell(hf, addr(2), {type: 'CYCLE'})
    hf.destroy()

    // With iterative calculation switched off the original cycle behavior is unchanged.
    hf = HyperFormula.buildFromArray([['=(B1+1)/2', '=(A1+1)/2', '=A1+B1']], {
      licenseKey: 'gpl-v3',
      useColumnIndex: true,
    })
    check.cell(hf, addr(0), {type: 'CYCLE'})
    check.cell(hf, addr(2), {type: 'CYCLE'})
    hf.destroy()

    // The three configuration parameters are validated with the standard Config errors.
    check.throws(() => HyperFormula.buildEmpty(baseConfig({iterationLimit: 0})), /iterationLimit/)
    check.throws(() => HyperFormula.buildEmpty(baseConfig({iterationLimit: 1.5})), /iterationLimit/)
    check.throws(() => HyperFormula.buildEmpty(baseConfig({iterationLimit: '3'})), /iterationLimit/)
    check.throws(() => HyperFormula.buildEmpty(baseConfig({iterationTolerance: 0})), /iterationTolerance/)
    check.throws(() => HyperFormula.buildEmpty(baseConfig({iterationTolerance: Number.POSITIVE_INFINITY})), /iterationTolerance/)
    check.throws(() => HyperFormula.buildEmpty(baseConfig({iterativeCalculation: 'yes'})), /iterativeCalculation/)
  },
}

module.exports = {cases}
