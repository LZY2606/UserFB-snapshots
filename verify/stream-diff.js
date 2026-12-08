// End-to-end check through sax.createStream (the SAXStream wrapper used when
// HTTP chunks are piped into the parser), feeding raw UTF-8 byte chunks at
// every cut granularity and comparing accumulated text/CDATA/errors against
// a one-shot SAXParser run with the same options.
'use strict'
var sax = require('../lib/sax')

var failures = 0
var checks = 0

function makeFeedDoc(textChars, seed) {
  var s = seed
  var out = ['<feed><note><![CDATA[']
  for (var n = 0; n < textChars; n += 8) out.push((n % 5 ? 'abcdefg' : ']]] abc').slice(0, 7) + ' ')
  out.push(']]></note><body>')
  var words = ['order', 'line', 'qty', '&amp;', '&#x41;', 'sku-12', '&#169;', 'Jérôme']
  var gaps = [' ', '  ', '\n    ', '\t']
  var len = 0
  while (len < textChars) {
    s = (s * 1103515245 + 12345) & 0x7fffffff
    out.push(words[s % words.length] + gaps[(s >> 8) % gaps.length])
    len += 12
  }
  out.push('</body></feed>')
  return out.join('')
}

var docs = [
  { name: 'feed', xml: makeFeedDoc(64 * 1024, 7) },
  { name: 'entities', xml: '<r>' + '&#x41;'.repeat(100) + '&amp;'.repeat(50) + '  x  </r>' },
  { name: 'utf8', xml: '<r>Jérôme € 　a b</r>' },
  { name: 'cdata', xml: '<r><![CDATA[' + 'y '.repeat(5000) + ']]></r>' },
  { name: 'ws', xml: '<r>  a   b\n\tc  </r>' },
]

var OPTS = [
  {},
  { position: false, trim: true, normalize: true },
  { trim: true, normalize: true },
  { xmlns: true, trim: true, normalize: true },
  { position: false },
]

function collectParser(xml, strict, opt) {
  var p = sax.parser(strict, Object.assign({}, opt))
  var text = '', cdata = '', errors = 0
  p.ontext = function (t) { text += t }
  p.oncdata = function (t) { cdata += t }
  p.onerror = function () { errors++; p.error = null }
  p.write(xml).close()
  return { text: text, cdata: cdata, errors: errors }
}

function collectStreamByteChunks(xml, strict, opt, size) {
  return new Promise(function (resolve) {
    var stream = sax.createStream(strict, Object.assign({}, opt))
    var text = '', cdata = '', errors = 0
    stream.on('text', function (t) { text += t })
    stream.on('cdata', function (t) { cdata += t })
    stream.on('error', function () { errors++ })
    stream.on('end', function () { resolve({ text: text, cdata: cdata, errors: errors }) })
    var buf = Buffer.from(xml, 'utf8')
    for (var i = 0; i < buf.length; i += size) {
      stream.write(buf.slice(i, Math.min(buf.length, i + size)))
    }
    stream.end()
  })
}

async function main() {
  for (var d = 0; d < docs.length; d++) {
    var doc = docs[d]
    for (var o = 0; o < OPTS.length; o++) {
      var opt = OPTS[o]
      for (var si = 0; si < 2; si++) {
        var strict = si === 0
        var ref = collectParser(doc.xml, strict, opt)
        var sizes = [1, 3, 7, 64, 4096]
        for (var s = 0; s < sizes.length; s++) {
          checks++
          var got = await collectStreamByteChunks(doc.xml, strict, opt, sizes[s])
          var label = doc.name + ' strict=' + strict + ' opt=' + JSON.stringify(opt) + ' byteChunk=' + sizes[s]
          if (got.text !== ref.text || got.cdata !== ref.cdata || got.errors !== ref.errors) {
            failures++
            console.log('MISMATCH ' + label)
            console.log('  text len got/ref: ' + got.text.length + '/' + ref.text.length +
              ' cdata: ' + got.cdata.length + '/' + ref.cdata.length + ' errors: ' + got.errors + '/' + ref.errors)
            var k = 0
            var n = Math.min(got.text.length, ref.text.length)
            while (k < n && got.text[k] === ref.text[k]) k++
            if (got.text !== ref.text) {
              console.log('  text first diff at ' + k)
              console.log('  got: ' + JSON.stringify(got.text.slice(Math.max(0, k - 40), k + 80)))
              console.log('  ref: ' + JSON.stringify(ref.text.slice(Math.max(0, k - 40), k + 80)))
            }
          }
        }
      }
    }
  }
  console.log('stream checks: ' + checks + ' failures: ' + failures)
  process.exit(failures ? 1 : 0)
}
main()
