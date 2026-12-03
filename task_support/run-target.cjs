'use strict';
const path = require('node:path');
const {fork} = require('node:child_process');
const assert = require('node:assert/strict');
const target = '../regression/scopes.cjs';
const groups = ['shadowing', 'ownership', 'composition'];

if (process.argv[2] === '--child') {
  (async () => {
    const suite = require(path.resolve(__dirname, target));
    const counts = {};
    for (const name of groups) {
      assert.equal(typeof suite[name], 'function', `Missing check group: ${name}`);
      let count = 0, failure;
      const check = (condition, message) => {
        count++;
        try { assert.ok(condition, message); }
        catch (error) { failure ||= error; throw error; }
      };
      await suite[name](check);
      if (failure) throw failure;
      assert.ok(count > 0, `No checks ran in ${name}`);
      counts[name] = count;
    }
    process.send({type: 'checks-complete', counts});
    process.disconnect();
  })().catch(error => {
    console.error(error.stack || error);
    process.exitCode = 1;
    if (process.connected) process.disconnect();
  });
} else {
  let report;
  const child = fork(__filename, ['--child'], {
    cwd: path.resolve(__dirname, '..'),
    execArgv: ['--experimental-vm-modules'],
    stdio: ['ignore', 'inherit', 'inherit', 'ipc']
  });
  const timer = setTimeout(() => child.kill('SIGKILL'), 30000);
  child.on('message', message => { if (message.type === 'checks-complete') report = message; });
  child.on('error', error => { console.error(error); process.exitCode = 1; });
  child.on('exit', (code, signal) => {
    clearTimeout(timer);
    if (code !== 0 || signal || !report || !groups.every(name => report.counts[name] > 0)) {
      console.error('Target checks did not complete all groups.');
      process.exitCode = 1;
    } else {
      console.log('PASS target:', JSON.stringify(report.counts));
    }
  });
}
