// Differential streaming checker for lib/sax.js.
//
// Feeds the same document through sax.parser one-shot and through many chunk
// cuts / option combinations / MAX_BUFFER_LENGTH values, then compares the
// canonical event streams. Consecutive text/cdata callbacks are folded, since
// the contract allows a text/CDATA segment to be delivered in several calls
// as long as their concatenation equals the one-shot segment. Error events are
// compared by exact message (position suffix included when position is on).
//
// Usage: node verify/diff-check.js [sax-path] [quick]
'use strict'

var assert = require('assert')
var path = require('path')
var saxPath = process.argv[2] || path.join(__dirname, '..', 'lib', 'sax')
var QUICK = process.argv[3] === 'quick'
var sax = require(saxPath)

var failures = []
var runs = 0
var DOC_FILTER = process.env.DOC ? process.env.DOC : null

function mulberry(seed) {
  return function () {
    seed |= 0
    seed = (seed + 0x6d2b79f5) | 0
    var t = Math.imul(seed ^ (seed >>> 15), 1 | seed)
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296
  }
}

// ---- documents -----------------------------------------------------------

function makeFeedDoc(textChars, seed) {
  var s = seed
  var out = ['<feed><note><![CDATA[']
  for (var n = 0; n < textChars; n += 8)
    out.push((n % 5 ? 'abcdefg' : ']]] abc').slice(0, 7) + ' ')
  out.push(']]></note><body>')
  var words = ['order', 'line', 'qty', '&amp;', '&#x41;', 'sku-12', '&#169;']
  var gaps = [' ', '  ', '\n    ', '\t']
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

var docs = [
  { name: 'feed-200k', xml: makeFeedDoc(200 * 1024, 7), big: true },
  {
    name: 'entities-many',
    xml:
      '<r>' +
      ['&#x41;', '&#x42;', '&#169;', '&amp;', '&lt;', '&gt;', '&quot;', '&apos;', '&#65;', '&#x00000043;', '&#x20AC;']
        .map(function (e, i) {
          return e + ' w' + i + '  '
        })
        .join('') +
      '</r>',
  },
  { name: 'entity-hex-boundary', xml: '<r>' + '&#x41;'.repeat(80) + '&#169;'.repeat(40) + '</r>' },
  { name: 'entity-dec-boundary', xml: '<r>' + '&#65;'.repeat(80) + '&#169;'.repeat(40) + '</r>' },
  { name: 'text-ws', xml: '<r>  hello   world\n\t foo  bar  \n  </r>' },
  { name: 'text-ws-entities', xml: '<r>  a &#x41;  b\t&amp;c\n  d  </r>' },
  { name: 'single-entity', xml: '<r>abc&#x41;def</r>' },
  { name: 'cdata-fake-end', xml: '<r><![CDATA[this is ]]> not end yet]]> and done]]></r>' },
  { name: 'cdata-end-split', xml: '<r><![CDATA[foo] ]>bar]]></r>' },
  { name: 'cdata-multiple', xml: '<a><![CDATA[one]]></a><b><![CDATA[two]]></b>' },
  { name: 'cdata-big-ws', xml: '<r><![CDATA[' + 'x '.repeat(20000) + ']]></r>' },
  { name: 'comments', xml: '<r><!-- hello - world --><!--a--></r>' },
  { name: 'comment-split-ish', xml: '<r><!--' + 'a-b-c '.repeat(200) + '--></r>' },
  {
    name: 'doctype',
    xml:
      '<?xml version="1.0"?><!DOCTYPE r [<!ELEMENT r (#PCDATA)>]><r>hi &amp; bye</r>',
  },
  {
    name: 'attr-entities',
    xml: '<r a="x&#x41;y&amp;z" b=\'q&#66;w\'' + ' c="  p  q  ">t</r>',
  },
  {
    name: 'xmlns',
    xml:
      '<root><plain attr="normal" /><ns1 xmlns="uri:default"><plain attr="normal"/></ns1>' +
      '<ns2 xmlns:a="uri:nsa"><a:ns a:attr="n"/></ns2></root>',
  },
  { name: 'error-invalid-char', xml: '<r>before&#x1;after</r>' },
  { name: 'error-invalid-surrogate', xml: '<r>&#xD800;</r>' },
  { name: 'error-bad-entity', xml: '<r>a &notanentity; b</r>' },
  { name: 'error-mismatch', xml: '<r><a>x</b></r>' },
  { name: 'error-unclosed', xml: '<r><a>x</a>' },
  { name: 'error-text-outside', xml: 'top<r>x</r>tail' },
  { name: 'bom', xml: '﻿<r>hello</r>' },
  { name: 'unicode-bmp', xml: '<r>Jérôme € © ™</r>' },
  { name: 'example-not-pretty', file: 'examples/not-pretty.xml' },
  { name: 'example-test-xml', file: 'test.xml', big: true },
  { name: 'example-shopping', file: 'examples/shopping.xml', big: true },
]

// load file-backed docs
docs.forEach(function (d) {
  if (d.file) {
    try {
      d.xml = require('fs').readFileSync(path.join(__dirname, '..', d.file), 'utf8')
    } catch (e) {
      d.xml = '<r>missing ' + d.file + '</r>'
    }
  }
})

// ---- chunk plans ---------------------------------------------------------

function fixed(xml, size) {
  var a = []
  for (var i = 0; i < xml.length; i += size) a.push(xml.slice(i, i + size))
  return a
}
function randomCuts(xml, seed, maxSize) {
  var r = mulberry(seed)
  var a = []
  var i = 0
  while (i < xml.length) {
    var n = 1 + Math.floor(r() * maxSize)
    a.push(xml.slice(i, Math.min(xml.length, i + n)))
    i += n
  }
  return a
}

function chunkPlans(doc) {
  var xml = doc.xml
  var plans = [{ name: 'one', chunks: [xml] }]
  var sizes = QUICK ? [1, 3, 7, 64, 4096] : [1, 2, 3, 4, 5, 7, 8, 13, 16, 31, 32, 63, 64, 65, 100, 127, 128, 256, 257, 1000, 4096, 65536]
  sizes.forEach(function (s) {
    if (s <= xml.length || s === 1) plans.push({ name: 'fix' + s, chunks: fixed(xml, s) })
  })
  if (!QUICK) {
    for (var seed = 1; seed <= 12; seed++) {
      plans.push({ name: 'rnd' + seed, chunks: randomCuts(xml, seed * 7919 + 13, 2 + (seed % 5) * 37) })
    }
    // exhaustive two-write cuts for small documents
    if (xml.length <= 240) {
      for (var p = 1; p < xml.length; p++) {
        plans.push({ name: 'cut' + p, chunks: [xml.slice(0, p), xml.slice(p)] })
      }
    }
  }
  // Buffer-backed 64KiB-ish chunks (ASCII/BMP docs only; safe utf8 boundaries)
  plans.push({
    name: 'buf64k',
    chunks: fixed(xml, 65536).map(function (c) {
      return Buffer.from(c)
    }),
    buffer: true,
  })
  if (xml.length <= 4000 && !/[\uD800-\uDBFF]/.test(xml)) {
    plans.push({
      name: 'buf1',
      chunks: xml.split('').map(function (c) {
        return Buffer.from(c)
      }),
      buffer: true,
    })
  }
  return plans
}

// ---- runner + canonical log ----------------------------------------------

function run(xml, strict, opt, maxBuf, chunks) {
  var prevMax = sax.MAX_BUFFER_LENGTH
  sax.MAX_BUFFER_LENGTH = maxBuf
  var p = sax.parser(strict, Object.assign({}, opt))
  var log = []
  sax.EVENTS.forEach(function (ev) {
    p['on' + ev] = function (data) {
      if (ev === 'error') {
        log.push(['error', data && data.message])
        p.error = null
      } else if (ev === 'ready') {
        // constructor ready happens before handlers are attached; the close()
        // re-init emits another one, which is identical across runs.
        log.push(['ready', null])
      } else if (ev === 'end') {
        log.push(['end', null])
      } else {
        log.push([ev, data])
      }
    }
  })
  var thrown = null
  try {
    chunks.forEach(function (c) {
      p.write(c)
    })
    p.close()
  } catch (e) {
    thrown = e && e.message
  } finally {
    sax.MAX_BUFFER_LENGTH = prevMax
  }
  return { log: log, thrown: thrown }
}

function jsonish(v) {
  return JSON.stringify(v, function (k, val) {
    if (val instanceof Error) return { __error__: val.message }
    if (typeof val === 'undefined') return null
    return val
  })
}

// Fold adjacent deliveries of the same content event; everything else is a
// hard event-boundary. Returns a JSON-safe canonical stream.
function canonical(log) {
  var out = []
  for (var i = 0; i < log.length; i++) {
    var ev = log[i][0]
    var data = log[i][1]
    if (ev === 'text' || ev === 'cdata') {
      var last = out[out.length - 1]
      if (last && last[0] === ev) last[1] += data
      else out.push([ev, data])
    } else if (ev === 'error') {
      out.push([ev, data]) // already a message string
    } else {
      out.push([ev, jsonish(data)])
    }
  }
  return out
}

// The 'Max buffer length exceeded: <non-content-buffer>' errors are the
// historical MAX_BUFFER_LENGTH safety valve for per-token buffers
// (tagName/comment/doctype/...).  Their timing deliberately depends on write
// boundaries and is pinned by test/buffer-overrun.js; the streaming
// equivalence requirement covers content (text/CDATA) and all other errors.
function isLegacyMaxError(item) {
  return item[0] === 'error' && typeof item[1] === 'string' &&
    item[1].indexOf('Max buffer length exceeded:') === 0
}

function semanticCanonical(log) {
  // Drop the chunk-boundary-dependent legacy overrun errors first, then
  // canonicalize so text pieces that became adjacent after removal fold into
  // the segment they belong to.
  var filtered = log.filter(function (item) {
    return !isLegacyMaxError(item)
  })
  return canonical(filtered)
}

function countLegacyMaxErrors(log) {
  return log.filter(function (e) {
    return e[0] === 'error' && typeof e[1] === 'string' &&
      e[1].indexOf('Max buffer length exceeded:') === 0
  }).length
}

function diffLogs(a, b) {
  if (a.length !== b.length) {
    return 'event count ' + a.length + ' vs ' + b.length + '\n  A tail: ' + JSON.stringify(a.slice(-4)) + '\n  B tail: ' + JSON.stringify(b.slice(-4))
  }
  for (var i = 0; i < a.length; i++) {
    if (a[i][0] !== b[i][0] || a[i][1] !== b[i][1]) {
      var sa = String(a[i][1])
      var sb = String(b[i][1])
      var hint = ''
      if (sa.length > 160 || sb.length > 160) {
        // find first differing char
        var n = Math.min(sa.length, sb.length), k = 0
        while (k < n && sa[k] === sb[k]) k++
        hint = '\n  first diff at char ' + k +
          '\n  chunked : ' + JSON.stringify(sa.slice(Math.max(0, k - 60), k + 120)) +
          '\n  oneshot : ' + JSON.stringify(sb.slice(Math.max(0, k - 60), k + 120))
      }
      return 'at event #' + i + ' [' + a[i][0] + ' vs ' + b[i][0] + ']\n  chunked : ' + sa.slice(0, 500) + '\n  oneshot : ' + sb.slice(0, 500) + hint
    }
  }
  return null
}

// ---- option matrix --------------------------------------------------------

var OPT_SETS = [
  {},
  { trim: true },
  { normalize: true },
  { trim: true, normalize: true },
  { position: false },
  { position: false, trim: true },
  { position: false, normalize: true },
  { position: false, trim: true, normalize: true },
  { xmlns: true },
  { xmlns: true, trim: true, normalize: true },
  { xmlns: true, position: false, trim: true, normalize: true },
  { strictEntities: true },
  { strictEntities: true, trim: true, normalize: true },
  { noscript: true },
  { unquotedAttributeValues: false },
]
var MAX_BUFS = QUICK ? [65536, 16] : [65536, 5, 16, 33]

var totalChecks = 0
var legacyOnly = 0
var legacyMaxEvents = 0

docs.forEach(function (doc) {
  if (DOC_FILTER && doc.name.indexOf(DOC_FILTER) === -1) return
  var plans = chunkPlans(doc)
  OPT_SETS.forEach(function (opt) {
    ;[true, false].forEach(function (strict) {
      MAX_BUFS.forEach(function (maxBuf) {
        var ref = run(doc.xml, strict, opt, maxBuf, [doc.xml])
        var refCan = semanticCanonical(ref.log)
        legacyMaxEvents += countLegacyMaxErrors(ref.log)
        if (ref.thrown) {
          // one-shot itself throws (should not happen in recovered harness); record
        }
        plans.forEach(function (plan) {
          runs++
          totalChecks++
          var got = run(doc.xml, strict, opt, maxBuf, plan.chunks)
          var gotCan = semanticCanonical(got.log)
          legacyMaxEvents += countLegacyMaxErrors(got.log)
          var label = doc.name + ' strict=' + strict + ' opt=' + JSON.stringify(opt) + ' max=' + maxBuf + ' plan=' + plan.name
          var d = diffLogs(gotCan, refCan)
          if (d || got.thrown !== ref.thrown) {
            failures.push({
              label: label,
              detail: (got.thrown ? ' THREW ' + got.thrown : '') + '\n' + d,
            })
          } else if (diffLogs(canonical(got.log), canonical(ref.log))) {
            // Semantic streams match; the raw difference is only the legacy
            // chunk-boundary MAX_BUFFER_LENGTH safety errors.
            legacyOnly++
          }
        })
      })
    })
  })
})

console.log('sax: ' + saxPath)
console.log('documents: ' + docs.length + (DOC_FILTER ? ' (filter=' + DOC_FILTER + ')' : '') + '  parser runs: ' + runs + '  semantic failures: ' + failures.length + '  legacy-max-only diffs: ' + legacyOnly + '  legacy max-errors seen: ' + legacyMaxEvents)
if (failures.length) {
  var hist = {}
  failures.forEach(function (f) {
    var key = f.label.replace(/plan=.*$/, '').replace(/max=(\d+)/, 'max=M')
    hist[key] = (hist[key] || 0) + 1
  })
  console.log('\n===== FAILURE GROUPS =====')
  Object.keys(hist)
    .sort(function (a, b) {
      return hist[b] - hist[a]
    })
    .forEach(function (k) {
      console.log(String(hist[k]).padStart(4) + '  ' + k)
    })
  console.log('\n===== FAILURE DETAILS (first 12) =====')
  failures.slice(0, 12).forEach(function (f, i) {
    console.log('\n--- #' + (i + 1) + ' ' + f.label)
    console.log(f.detail)
  })
  process.exit(1)
}
console.log('ALL DIFFERENTIAL CHECKS PASSED')
