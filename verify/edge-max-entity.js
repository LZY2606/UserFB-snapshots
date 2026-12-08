// Focused probe: a long-ish entity name in non-strict mode with trim, fed
// char-by-char, across MAX_BUFFER_LENGTH values.  Reports whether the
// concatenated text callbacks equal the one-shot transformed segment and
// how many chunk-dependent Max-buffer errors appear.
'use strict'
var saxPath = process.argv[2] || '../lib/sax'
var sax = require(saxPath)

var xml = '<r>a &notanentity; b</r>'
var opt = { trim: true }

function oneShot(maxBuf) {
  var prev = sax.MAX_BUFFER_LENGTH
  sax.MAX_BUFFER_LENGTH = maxBuf
  var p = sax.parser(false, Object.assign({}, opt))
  var text = '', errs = []
  p.ontext = function (t) { text += t }
  p.onerror = function (e) { errs.push(e.message.split('\n')[0]); p.error = null }
  p.write(xml).close()
  sax.MAX_BUFFER_LENGTH = prev
  return { text: text, errs: errs }
}

function charChunks(maxBuf) {
  var prev = sax.MAX_BUFFER_LENGTH
  sax.MAX_BUFFER_LENGTH = maxBuf
  var p = sax.parser(false, Object.assign({}, opt))
  var text = '', errs = []
  p.ontext = function (t) { text += t }
  p.onerror = function (e) { errs.push(e.message.split('\n')[0]); p.error = null }
  for (var i = 0; i < xml.length; i++) p.write(xml.charAt(i))
  p.close()
  sax.MAX_BUFFER_LENGTH = prev
  return { text: text, errs: errs }
}

;[5, 10, 12, 16, 20, 24, 32, 48, 64].forEach(function (m) {
  var ref = oneShot(m)
  var got = charChunks(m)
  var maxErr = got.errs.filter(function (e) { return e.indexOf('Max buffer length') === 0 }).length
  var otherErr = got.errs.length - maxErr
  console.log('MAX=' + String(m).padStart(5) +
    ' textMatch=' + (got.text === ref.text) +
    ' refText=' + JSON.stringify(ref.text) +
    ' gotText=' + JSON.stringify(got.text) +
    ' maxErrors=' + maxErr + ' otherErrors=' + otherErr)
})
