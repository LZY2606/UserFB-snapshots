import fs from 'node:fs';
import { parseDSL, formatDSL, assignmentAtRank } from '../web/editor.mjs';

const examples = JSON.parse(fs.readFileSync(new URL('../web/examples.json', import.meta.url), 'utf8'));
let failures = 0;
for (const ex of examples) {
  const parsed = parseDSL(ex.dsl);
  if (!parsed.ok) {
    console.log(`FAIL ${ex.id}: parse errors`, parsed.errors);
    failures++;
    continue;
  }
  const expected = ex.input;
  const flagsOk = JSON.stringify(parsed.flags) === JSON.stringify((expected.flags || []).slice().sort());
  const progOk = JSON.stringify(parsed.program) === JSON.stringify(expected.program);
  console.log(`${ex.id}: parsed ${parsed.program.length} top nodes, flags=${JSON.stringify(parsed.flags)} flagsMatch=${flagsOk} astMatch=${progOk}`);
  if (!flagsOk || !progOk) {
    failures++;
    if (!progOk) {
      console.log('  parsed  :', JSON.stringify(parsed.program));
      console.log('  expected:', JSON.stringify(expected.program));
    }
  }
  // format round-trip stays parseable and equivalent
  const formatted = formatDSL(ex.dsl);
  const reparsed = parseDSL(formatted);
  if (!reparsed.ok || JSON.stringify(reparsed.program) !== JSON.stringify(parsed.program)) {
    console.log(`FAIL ${ex.id}: format round-trip changed AST`, reparsed.errors);
    failures++;
  }
}

// Lex ordering check for 2 flags.
const order = [0, 1, 2, 3].map((r) => JSON.stringify(assignmentAtRank(['a', 'b'], r)));
const want = ['{"a":false,"b":false}', '{"a":false,"b":true}', '{"a":true,"b":false}', '{"a":true,"b":true}'];
if (JSON.stringify(order) !== JSON.stringify(want)) {
  console.log('FAIL lex order', order);
  failures++;
} else {
  console.log('lex order OK:', order.join(' '));
}

// Error cases.
const bad = parseDSL('own A\nmut A as\nif b\n  write A\n');
if (bad.ok) { console.log('FAIL: malformed DSL accepted'); failures++; }
else console.log('error detection OK:', bad.errors.length, 'errors ->', bad.errors.map((e) => `L${e.line}:${e.message}`).join(' | '));

const unclosed = parseDSL('own A\nif b\n  read A\n');
if (unclosed.ok) { console.log('FAIL: unclosed if accepted'); failures++; }
else console.log('unclosed-if detection OK');

process.exit(failures ? 1 : 0);
