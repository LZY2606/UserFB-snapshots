const assert = require('node:assert/strict')
const { Readable } = require('node:stream')
const ssri = require('../lib')
async function main () {
  const data = Buffer.from('release notes')
  const integrity = ssri.fromData(data, { algorithms: ['sha384', 'sha512'] })
  const stream = Readable.from([data.subarray(0, 7), data.subarray(7)])
  const matched = await ssri.checkStream(stream, integrity)
  assert.equal(matched.algorithm, 'sha512')
  assert.deepEqual(Object.keys(integrity).sort(), ['sha384', 'sha512'])
  console.log('SSRI local artifact verified=sha512 algorithms=sha384,sha512')
}
main().catch(error => { console.error(error); process.exitCode = 1 })
