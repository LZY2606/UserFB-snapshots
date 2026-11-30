'use strict'

const assert = require('node:assert/strict')
const crypto = require('node:crypto')
const { Readable } = require('node:stream')
const ssri = require('../lib')
const { checkRequiredStream } = ssri
const { group } = require('./taskcheck.cjs')

function token (algorithm, input) {
  return algorithm + '-' + crypto.createHash(algorithm).update(input).digest('base64')
}

// self-built in-memory readable with controllable chunking
function chunked (chunks) {
  return Readable.from(chunks)
}

// readable that counts how many times it is pulled
function countedStream (chunks) {
  let reads = 0
  const stream = new Readable({
    read () {
      reads++
      this.push(chunks.length ? chunks.shift() : null)
    },
  })
  return { stream, reads: () => reads }
}

group('normal', async check => {
  const data = Buffer.from('same artifact served to old and new consumers')
  const t384 = token('sha384', data)
  const t512 = token('sha512', data)
  const decoy384 = token('sha384', 'a different artifact')
  const decoy512 = token('sha512', 'a different artifact')
  const declaration = [decoy384, t512, t384, t384].join(' ')
  const expectedMatches = JSON.stringify([
    { algorithm: 'sha384', positions: [2, 3] },
    { algorithm: 'sha512', positions: [1] },
  ])

  // different chunkings of the same bytes give the same result
  const chunkings = [
    [data],
    [data.subarray(0, 1), data.subarray(1, 10), data.subarray(10)],
    [data.subarray(0, data.length - 1), data.subarray(data.length - 1)],
  ]
  for (const chunks of chunkings) {
    const res = await checkRequiredStream(chunked(chunks), declaration, {
      algorithms: ['sha512', 'sha384'],
      expectedSize: data.length,
    })
    check(res.size === data.length, 'reports the actual byte length')
    check(JSON.stringify(res.matches) === expectedMatches,
      'matches sorted by algorithm with original token positions')
  }

  // duplicate consistent declarations all match
  const dup = await checkRequiredStream(chunked([data]), `${t384} ${t384}`, {
    algorithms: ['sha384'],
  })
  check(JSON.stringify(dup.matches) === JSON.stringify([
    { algorithm: 'sha384', positions: [0, 1] },
  ]), 'duplicate consistent declarations each report their position')

  // already parsed Integrity object: per-algorithm entry order
  const integrity = ssri.fromData(data, { algorithms: ['sha384', 'sha512'] })
  const integrityBefore = integrity.toString()
  const fromObject = await checkRequiredStream(chunked([data]), integrity, {
    algorithms: ['sha384', 'sha512'],
  })
  check(JSON.stringify(fromObject.matches) === JSON.stringify([
    { algorithm: 'sha384', positions: [0] },
    { algorithm: 'sha512', positions: [0] },
  ]), 'Integrity object positions follow per-algorithm entry order')
  check(integrity.toString() === integrityBefore, 'input Integrity object is not mutated')

  // zero-length stream
  const empty384 = token('sha384', Buffer.alloc(0))
  const empty512 = token('sha512', Buffer.alloc(0))
  const empty = await checkRequiredStream(chunked([]), `${empty384} ${empty512}`, {
    algorithms: ['sha384', 'sha512'],
    expectedSize: 0,
  })
  check(empty.size === 0 && empty.matches.length === 2,
    'zero-length stream passes with expectedSize 0')

  // digest mismatch on one required algorithm
  await assert.rejects(
    checkRequiredStream(chunked([data]), `${decoy384} ${t512}`, {
      algorithms: ['sha384', 'sha512'],
    }),
    { code: 'ERR_INTEGRITY_MISMATCH' }
  )
  check(true, 'digest mismatch rejects with ERR_INTEGRITY_MISMATCH')

  // one valid algorithm cannot stand in for both
  await assert.rejects(
    checkRequiredStream(chunked([data]), `${t384} ${decoy512}`, {
      algorithms: ['sha384', 'sha512'],
    }),
    { code: 'ERR_INTEGRITY_MISMATCH' }
  )
  check(true, 'every required algorithm must match individually')

  // size mismatch
  await assert.rejects(
    checkRequiredStream(chunked([data]), `${t384} ${t512}`, {
      algorithms: ['sha384', 'sha512'],
      expectedSize: data.length + 1,
    }),
    { code: 'ERR_SIZE_MISMATCH' }
  )
  check(true, 'size mismatch rejects with ERR_SIZE_MISMATCH')

  // source stream error propagates and stays identifiable
  const boom = Object.assign(new Error('boom'), { code: 'ERR_SOURCE_BOOM' })
  const errStream = new Readable({ read () { this.destroy(boom) } })
  await assert.rejects(
    checkRequiredStream(errStream, `${t384} ${t512}`, {
      algorithms: ['sha384', 'sha512'],
    }),
    { code: 'ERR_SOURCE_BOOM' }
  )
  check(true, 'source stream error propagates with its own code')

  // stream closed before ending
  const premature = new Readable({
    read () {
      this.push('partial')
      this.destroy()
    },
  })
  await assert.rejects(
    checkRequiredStream(premature, `${t384} ${t512}`, {
      algorithms: ['sha384', 'sha512'],
    }),
    { code: 'ERR_STREAM_PREMATURE_CLOSE' }
  )
  check(true, 'premature close rejects with ERR_STREAM_PREMATURE_CLOSE')

  // options object is not mutated
  const opts = { algorithms: ['sha384', 'sha512'], expectedSize: data.length }
  const optsSnapshot = JSON.stringify(opts)
  await checkRequiredStream(chunked([data]), `${t384} ${t512}`, opts)
  check(JSON.stringify(opts) === optsSnapshot, 'options object is not mutated')
})

group('boundary', async check => {
  const data = Buffer.from('boundary artifact')
  const t384 = token('sha384', data)
  const t512 = token('sha512', data)

  // empty algorithm set rejects before consuming the stream
  {
    const { stream, reads } = countedStream([data])
    await assert.rejects(
      checkRequiredStream(stream, `${t384} ${t512}`, { algorithms: [] }),
      { code: 'ERR_REQUIRED_ALGORITHM' }
    )
    check(reads() === 0, 'empty algorithm set rejects without reading the stream')
  }

  // missing algorithms option rejects before consuming the stream
  {
    const { stream, reads } = countedStream([data])
    await assert.rejects(
      checkRequiredStream(stream, `${t384} ${t512}`, {}),
      { code: 'ERR_REQUIRED_ALGORITHM' }
    )
    check(reads() === 0, 'missing algorithms option rejects without reading the stream')
  }

  // unsupported algorithm rejects before consuming the stream
  {
    const { stream, reads } = countedStream([data])
    await assert.rejects(
      checkRequiredStream(stream, `${t384} ${t512}`, { algorithms: ['sha384', 'sha999'] }),
      { code: 'ERR_REQUIRED_ALGORITHM' }
    )
    check(reads() === 0, 'unsupported algorithm rejects without reading the stream')
  }

  // required algorithm absent from the declaration rejects before reading
  {
    const { stream, reads } = countedStream([data])
    await assert.rejects(
      checkRequiredStream(stream, t384, { algorithms: ['sha384', 'sha512'] }),
      { code: 'ERR_REQUIRED_ALGORITHM' }
    )
    check(reads() === 0, 'absent required algorithm rejects without reading the stream')
  }

  // unparseable declaration means every required algorithm is absent
  {
    const { stream, reads } = countedStream([data])
    await assert.rejects(
      checkRequiredStream(stream, 'not-an-sri-token', { algorithms: ['sha384'] }),
      { code: 'ERR_REQUIRED_ALGORITHM' }
    )
    check(reads() === 0, 'unparseable declaration rejects without reading the stream')
  }

  // invalid expectedSize rejects before consuming the stream
  for (const bad of [-1, 1.5, '10', NaN]) {
    const { stream, reads } = countedStream([data])
    await assert.rejects(
      checkRequiredStream(stream, `${t384} ${t512}`, {
        algorithms: ['sha384', 'sha512'],
        expectedSize: bad,
      }),
      { code: 'ERR_INVALID_SIZE' }
    )
    check(reads() === 0, `invalid expectedSize ${String(bad)} rejects without reading`)
  }

  // invalid tokens in a text declaration keep original token numbering
  {
    const declaration = `${t384} sha999-AAAA ${t384}`
    const res = await checkRequiredStream(chunked([data]), declaration, {
      algorithms: ['sha384'],
    })
    check(JSON.stringify(res.matches) === JSON.stringify([
      { algorithm: 'sha384', positions: [0, 2] },
    ]), 'dropped tokens still occupy their original token position')
  }

  // zero-length stream that closes before ending
  {
    const premature = new Readable({ read () { this.destroy() } })
    await assert.rejects(
      checkRequiredStream(premature, t384, { algorithms: ['sha384'], expectedSize: 0 }),
      { code: 'ERR_STREAM_PREMATURE_CLOSE' }
    )
    check(true, 'zero-byte premature close is still a premature close')
  }

  // zero-length stream with a non-zero expectedSize is a size mismatch
  {
    const empty384 = token('sha384', Buffer.alloc(0))
    await assert.rejects(
      checkRequiredStream(chunked([]), empty384, {
        algorithms: ['sha384'],
        expectedSize: 1,
      }),
      { code: 'ERR_SIZE_MISMATCH' }
    )
    check(true, 'zero-length stream with non-zero expectedSize is a size mismatch')
  }

  // duplicated required algorithms behave like one
  {
    const res = await checkRequiredStream(chunked([data]), `${t384} ${t512}`, {
      algorithms: ['sha384', 'sha384', 'sha512'],
    })
    check(res.matches.length === 2, 'duplicate required algorithms are deduplicated')
  }
})
