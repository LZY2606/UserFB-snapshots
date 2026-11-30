const assert = require('node:assert/strict')
const crypto = require('node:crypto')
const { Readable } = require('node:stream')
const { checkRequiredStream } = require('../lib')

function sriToken (algorithm, input) {
  return algorithm + '-' + crypto.createHash(algorithm).update(input).digest('base64')
}
async function main () {
  const text = Buffer.from('ordinary offline artifact')
  const sha384 = sriToken('sha384', text)
  const sha512 = sriToken('sha512', text)
  const other384 = sriToken('sha384', 'a different ordinary artifact')
  const other512 = sriToken('sha512', 'a different ordinary artifact')
  const input = () => Readable.from([text.subarray(0,3),text.subarray(3)])
  const opts = {algorithms:['sha512','sha384'],expectedSize:text.length}
  const got = await checkRequiredStream(input(),[other384,sha512,sha384,sha384].join(' '),opts)
  assert.deepEqual(got,{size:text.length,matches:[
    {algorithm:'sha384',positions:[2,3]},
    {algorithm:'sha512',positions:[1]},
  ]},'all required hashes and original matching positions')
  await assert.rejects(checkRequiredStream(input(),sha384 + ' ' + other512,opts),{
    code:'ERR_INTEGRITY_MISMATCH',
  },'one valid algorithm cannot stand in for both')
  let reads = 0
  const unread = new Readable({read () {reads++; this.push(null)}})
  await assert.rejects(checkRequiredStream(unread, sha384, opts),{
    code:'ERR_REQUIRED_ALGORITHM',
  })
  assert.equal(reads,0,'reject missing algorithm before pulling any bytes')
  console.log('SSRI_POLICY multiple byte matches and mandatory failure bound')
}
main().catch(err => {console.error(err); process.exitCode = 1})
