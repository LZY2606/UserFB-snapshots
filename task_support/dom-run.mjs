import {fork} from 'node:child_process';
import {stat} from 'node:fs/promises';
import {fileURLToPath} from 'node:url';
const mode=process.argv[2];if(!['baseline','target'].includes(mode))throw Error('Use baseline or target');
if(mode==='target'){const s=await stat(new URL('../test/documents.dom.mjs',import.meta.url));if(!s.isFile()||!s.size)throw Error('Target test is missing or empty');}
const child=fork(fileURLToPath(new URL('./dom-worker.mjs',import.meta.url)),[mode],{stdio:['ignore','inherit','inherit','ipc']});
let completed=false;const timeout=setTimeout(()=>child.kill('SIGKILL'),30000);
child.on('message',msg=>{if(msg?.kind==='WINBOX_DOM_COMPLETE'&&msg.mode===mode&&Number.isInteger(msg.checks)&&msg.checks>=(mode==='target'?20:13))completed=true;});
child.on('exit',(code,signal)=>{clearTimeout(timeout);if(code!==0||signal||!completed){console.error('DOM run failed or returned before completion',code,signal);process.exitCode=1;}});
