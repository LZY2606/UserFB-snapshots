// Initial-source witness, rather than a regression test for the future option.
import assert from 'node:assert/strict';
import { Writable } from 'node:stream';
import { h } from 'preact';
import { Suspense } from 'preact/compat';
import { renderToReadableStream } from '../src/stream.js';
import { renderToPipeableStream } from '../src/stream-node.js';
const view = () => h(Suspense, { fallback: 'wait' }, h('output', null, 6 * 7));
for (const kind of ['web', 'node']) {
  const outputs = [];
  for (const enabled of [false, true]) {
    let text = '';
    if (kind === 'web') {
      const stream = renderToReadableStream(view(), { boundaryHandoff: enabled });
      for await (const chunk of stream) text += new TextDecoder().decode(chunk);
      await stream.allReady;
    } else {
      await new Promise((resolve, reject) => {
        const target = new Writable({ write(chunk, encoding, next) { text += chunk; next(); } });
        target.on('finish', resolve); target.on('error', reject);
        renderToPipeableStream(view(), { boundaryHandoff: enabled }).pipe(target);
      });
    }
    outputs.push(text);
  }
  assert.equal(outputs[0], '<output>42</output>');
  assert.equal(outputs[1], outputs[0]);
  console.log(`SOURCE_GAP ${kind} normal=42 opt_in_ignored=1 synchronous_id=absent`);
}
