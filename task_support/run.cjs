const path=require('node:path');
const fs=require('node:fs');
const {makeCheck}=require('./check.cjs');
const mode=process.argv[2];
(async()=>{
  if(!['baseline','target'].includes(mode))throw Error('choose baseline or target');
  const entry=path.resolve(__dirname,mode==='baseline'?'baseline.cjs':'../tests/quit-session.cjs');
  if(!fs.existsSync(entry))throw Error('missing '+path.basename(entry));
  const check=makeCheck(mode==='baseline'?['window-close','document-decisions','starting-gap']
    :['prepare-cancel','revision-save','membership-lifecycle']);
  const {run}=require(entry);if(typeof run!=='function')throw Error('run export is required');
  await run(check);
  console.log(JSON.stringify({ok:true,groups:check.finish()}));
  console.log(mode==='baseline'?'DESKTOP_BASELINE_OK':'DESKTOP_TARGET_OK');
})().catch(error=>{console.error(error.stack);process.exitCode=1;});
