// Feed a generated document through the parser the way our ingest job does,
// and compare against parsing the same document in one write.
//
//   node --expose-gc examples/feed-check.js [MiB]
var sax = require('../lib/sax')

var OPTS = { position: false, trim: true, normalize: true }
var words = ['order', 'line', 'qty', '&amp;', '&#x41;', 'sku-12', '&#169;']
var gaps = [' ', '  ', '\n    ', '\t']

function makeDoc(textChars, seed) {
  var s = seed
  var out = ['<feed><note><![CDATA[']
  for (var n = 0; n < textChars; n += 8) out.push((n % 5 ? 'abcdefg' : ']]] abc').slice(0, 7) + ' ')
  out.push(']]></note><body>')
  var len = 0
  while (len < textChars) {
    s = (s * 1103515245 + 12345) & 0x7fffffff
    var w = words[s % words.length] + gaps[(s >> 8) % gaps.length]
    out.push(w)
    len += w.length
  }
  out.push('</body></feed>')
  return out.join('')
}

function collect(chunks) {
  var p = sax.parser(true, Object.assign({}, OPTS))
  var text = ''
  var cdata = ''
  var errors = 0
  p.ontext = function (t) { text += t }
  p.oncdata = function (t) { cdata += t }
  p.onerror = function () { errors++; p.error = null }
  chunks.forEach(function (c) { p.write(c) })
  p.close()
  return { text: text, cdata: cdata, errors: errors }
}

var doc = makeDoc(300 * 1024, 7)
var whole = collect([doc])
var bad = 0
for (var round = 0; round < 8; round++) {
  var chunks = []
  var size = [1, 3, 7, 61, 4096, 65536, 70001, 131072][round]
  for (var i = 0; i < doc.length; i += size) chunks.push(doc.slice(i, i + size))
  var got = collect(chunks)
  var same = got.text === whole.text && got.cdata === whole.cdata && got.errors === whole.errors
  if (!same) bad++
  console.log('chunk=' + size + ' text=' + got.text.length + ' cdata=' + got.cdata.length +
    ' errors=' + got.errors + (same ? ' ok' : ' MISMATCH'))
}
console.log('split mismatches: ' + bad + '/8 (one-shot text=' + whole.text.length + ')')

var mib = Number(process.argv[2]) || 32
var big = makeDoc(mib * 512 * 1024, 11)
var p = sax.parser(true, Object.assign({}, OPTS))
p.onerror = function () { p.error = null }
var peak = 0
var base = 0
function live() {
  if (global.gc) global.gc()
  var m = process.memoryUsage()
  return m.heapUsed + m.external
}
base = live()
for (var j = 0, k = 0; j < big.length; j += 65536, k++) {
  p.write(Buffer.from(big.slice(j, j + 65536)))
  if (k % 16 === 0) peak = Math.max(peak, live() - base)
}
p.close()
big = null
console.log('streamed ' + mib + ' MiB in 64 KiB writes: peak live heap ' +
  (peak / 1048576).toFixed(1) + ' MiB, max RSS ' +
  (process.resourceUsage().maxRSS / 1024).toFixed(0) + ' MiB' +
  (global.gc ? '' : ' (run with --expose-gc for a stable number)'))
