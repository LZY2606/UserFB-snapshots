// Property check: the incremental text pipeline (used by size-driven flushes)
// must partition exactly the same string as textopts() applied to the whole
// text node, for every trim/normalize combination and arbitrary cuts.
'use strict'
var sax = require('../lib/sax')

var alphabet = [
  'a', 'b', 'c', '0', '9', 'A', ' ', '\t', '\n', '\r', '\v', '\f',
  ' ', ' ', ' ', ' ', ' ', ' ', ' ',
  ' ', '　', '﻿', '-', '.', '_', 'é', '€', '©',
]

function mulberry(seed) {
  return function () {
    seed |= 0
    seed = (seed + 0x6d2b79f5) | 0
    var t = Math.imul(seed ^ (seed >>> 15), 1 | seed)
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296
  }
}

function textopts(opt, text) {
  if (opt.trim) text = text.trim()
  if (opt.normalize) text = text.replace(/\s+/g, ' ')
  return text
}

var OPT_SETS = [
  {},
  { trim: true },
  { normalize: true },
  { trim: true, normalize: true },
  { trim: true, normalize: true, position: false },
  { trim: true, position: false },
]

var cases = 0
var failures = 0
var rnd = mulberry(1234567)

for (var iter = 0; iter < 400; iter++) {
  var len = 1 + Math.floor(rnd() * 400)
  var raw = ''
  for (var i = 0; i < len; i++) raw += alphabet[Math.floor(rnd() * alphabet.length)]
  // keep the text safe inside XML element content (alphabet has no < or &)
  var xml = '<r>' + raw + '</r>'

  OPT_SETS.forEach(function (opt) {
    ;[5, 16, 33, 65536].forEach(function (maxBuf) {
      ;[1, 2, 3, 7, 13, 64].forEach(function (chunkSize) {
        cases++
        var prevMax = sax.MAX_BUFFER_LENGTH
        sax.MAX_BUFFER_LENGTH = maxBuf
        var p = sax.parser(true, Object.assign({}, opt))
        var got = ''
        var errors = 0
        p.ontext = function (t) { got += t }
        p.onerror = function (e) { errors++; p.error = null }
        try {
          for (var j = 0; j < xml.length; j += chunkSize) p.write(xml.slice(j, j + chunkSize))
          p.close()
        } catch (e) {
          failures++
          console.log('THREW', iter, JSON.stringify(opt), maxBuf, chunkSize, e.message)
          sax.MAX_BUFFER_LENGTH = prevMax
          return
        } finally {
          sax.MAX_BUFFER_LENGTH = prevMax
        }
        var expected = textopts(opt, raw)
        if (errors !== 0) {
          failures++
          console.log('UNEXPECTED ERRORS iter=' + iter + ' opt=' + JSON.stringify(opt) + ' max=' + maxBuf + ' chunk=' + chunkSize + ' count=' + errors)
          if (failures > 10) process.exit(1)
        }
        if (got !== expected) {
          failures++
          var k = 0
          var n = Math.min(got.length, expected.length)
          while (k < n && got[k] === expected[k]) k++
          console.log('MISMATCH iter=' + iter + ' opt=' + JSON.stringify(opt) + ' max=' + maxBuf + ' chunk=' + chunkSize)
          console.log('  raw      : ' + JSON.stringify(raw.slice(0, 120)))
          console.log('  got      : ' + JSON.stringify(got.slice(Math.max(0, k - 30), k + 80)))
          console.log('  expected : ' + JSON.stringify(expected.slice(Math.max(0, k - 30), k + 80)))
          if (failures > 10) process.exit(1)
        }
      })
    })
  })
}

console.log('formatter property cases: ' + cases + ' failures: ' + failures)
process.exit(failures ? 1 : 0)
