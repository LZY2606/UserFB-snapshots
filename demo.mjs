/**
 * Console demonstration of the four required cases. Each scenario resets the
 * broker, drives the exact engine used by the web UI, and prints the steps and
 * assertions. Run: `node demo.mjs` (optionally `node demo.mjs cycle`).
 */

import {DialogBroker} from './lib/engine.js';
import {runScenario, SCENARIO_ORDER, SCENARIOS} from './lib/scenarios.js';

const wanted = process.argv[2];
const names = wanted ? [wanted] : SCENARIO_ORDER;

for (const name of names) {
  if (!SCENARIOS[name]) {
    console.error(`unknown scenario "${name}". Choose one of: ${SCENARIO_ORDER.join(', ')}`);
    process.exitCode = 1;
    continue;
  }
  const broker = new DialogBroker();
  const result = runScenario(name, broker);
  const width = 66;
  console.log(`\n${'═'.repeat(width)}`);
  console.log(`场景 ${name}: ${result.title}`);
  console.log('─'.repeat(width));
  for (const step of result.steps) {
    console.log(`  seq ${String(step.seq).padStart(2)}  ${step.action}`);
  }
  console.log('─'.repeat(width));
  result.assertions.forEach((ok, index) => {
    console.log(`  ${ok ? '✓' : '✗'} 断言 ${index + 1}`);
  });
  console.log(`  ${result.detail}`);

  const snap = broker.snapshot();
  const open = snap.requests.filter((r) => !r.terminal);
  console.log(
    `  终态 ${snap.stats.terminals} 次 · 迟到 ${snap.stats.lateEvents} 次 · 拒绝等待 ${snap.stats.rejectedWaits} 次` +
      ` · 仍打开 ${open.length} 个${snap.cycle ? ` · 最近环路 ${snap.cycle.display}` : ''}`,
  );
}

if (!wanted) {
  console.log(`\n所有 ${names.length} 个演示完成。浏览器界面：node server.mjs 4173 后访问 http://127.0.0.1:4173/`);
}
