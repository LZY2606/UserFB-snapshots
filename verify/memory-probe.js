// Stricter memory probe for the streaming requirement.  Mirrors the memory
// half of examples/feed-check.js but samples live heap after gc() on EVERY
// 64 KiB write (the example samples every 16), and checks the peak delta
// against the 8 MiB budget.  Usage: node --expose-gc verify/memory-probe.js [MiB]
'use strict'
var sax = require('../lib/sax')

var mib = Number(process.argv[2]) || 48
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

if (!global.gc) {
  console.error('run with --expose-gc')
  process.exit(2)
}

var big = makeDoc(mib * 512 * 1024, 11)
global.gc()
var base = process.memoryUsage().heapUsed + process.memoryUsage().external

var p = sax.parser(true, Object.assign({}, OPTS))
p.onerror = function () { p.error = null }

var peak = 0
var peakAt = -1
var chunks = 0
for (var j = 0; j < big.length; j += 65536) {
  p.write(Buffer.from(big.slice(j, j + 65536)))
  chunks++
  global.gc()
  var live = process.memoryUsage().heapUsed + process.memoryUsage().external - base
  if (live > peak) { peak = live; peakAt = chunks }
}
p.close()
global.gc()
var endLive = process.memoryUsage().heapUsed + process.memoryUsage().external - base
big = null
global.gc()
var afterDrop = process.memoryUsage().heapUsed + process.memoryUsage().external - base

console.log('doc=' + mib + ' MiB chars=' + (mib * 1048576) + ' chunks=' + chunks)
console.log('peak live delta (per-chunk gc): ' + (peak / 1048576).toFixed(2) + ' MiB at chunk ' + peakAt)
console.log('end-of-stream live delta: ' + (endLive / 1048576).toFixed(2) + ' MiB; after dropping doc: ' + (afterDrop / 1048576).toFixed(2) + ' MiB')
var rss = process.resourceUsage().maxRSS / 1024
console.log('max RSS: ' + rss.toFixed(0) + ' MiB')
if (peak > 8 * 1024 * 1024) {
  console.error('MEMORY BUDGET EXCEEDED')
  process.exit(1)
}
console.log('MEMORY OK (<= 8 MiB peak live)')
