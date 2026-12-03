'use strict'

/**
 * Example routine for opt-in iterative calculation.
 *
 * Builds the SUM feedback loop A1 = SUM(B1:B2)/2, B1 = A1/2 + 1 with B2 = 1, reads the
 * converged initial values, then changes B2 to 2 and reads the updated values. Both reads are
 * written to iteration.json as {before:[A1,B1], after:[A1,B1]} using the values actually read
 * from the workbook, without truncating decimals. Prints EXAMPLE_DONE on success.
 *
 * Usage: node examples/iterative-calculation.cjs <output-directory>
 */

const fs = require('node:fs')
const path = require('node:path')
const {HyperFormula} = require('../.task-build/index.js')

const outputDirectory = process.argv[2]
if (outputDirectory === undefined) {
  console.error('Usage: node examples/iterative-calculation.cjs <output-directory>')
  process.exit(1)
}

const config = {
  licenseKey: 'gpl-v3',
  useColumnIndex: true,
  iterativeCalculation: true,
}

const sheet = (b2) => [
  ['=SUM(B1:B2)/2', '=A1/2+1'],
  [null, b2],
]

const hf = HyperFormula.buildFromArray(sheet(1), config)

const before = [
  hf.getCellValue({sheet: 0, col: 0, row: 0}),
  hf.getCellValue({sheet: 0, col: 1, row: 0}),
]

hf.setCellContents({sheet: 0, col: 1, row: 1}, 2)

const after = [
  hf.getCellValue({sheet: 0, col: 0, row: 0}),
  hf.getCellValue({sheet: 0, col: 1, row: 0}),
]

hf.destroy()

fs.mkdirSync(outputDirectory, {recursive: true})
fs.writeFileSync(path.join(outputDirectory, 'iteration.json'), JSON.stringify({before, after}))

console.log('EXAMPLE_DONE')
