const {fork} = require('node:child_process');
const path = require('node:path');
if (process.argv[2] !== '--worker') {
  const child = fork(__filename, ['--worker'], {stdio:['inherit','inherit','inherit','ipc']});
  let complete = false;
  child.on('message', m => { if (m && m.type === 'checks-complete' && m.groups === 3) complete = true; });
  child.on('exit', code => { process.exitCode = code === 0 && complete ? 0 : 1; });
} else {
  (async () => {
    require('./baseline.cjs');
    const real = require('node:assert/strict');
    const {environment} = require('./terminal.cjs');
    const env = environment();
    try {
      const cases = require(path.resolve(__dirname, '../test/selection-replay.cjs'));
      for (const group of ['projection', 'live_state', 'lifecycle']) {
        real.equal(typeof cases[group], 'function', 'missing group ' + group);
        let count = 0;
        const check = {};
        for (const name of ['ok','equal','deepEqual','throws','notEqual'])
          check[name] = (...args) => { count++; return real[name](...args); };
        await cases[group]({...env, check});
        real.ok(count > 0, 'no assertions in ' + group);
        console.log('CHECK', group, count);
      }
      process.send({type:'checks-complete', groups:3});
    } finally { env.close(); process.disconnect(); }
  })().catch(e => { console.error(e); process.exitCode = 1; });
}
