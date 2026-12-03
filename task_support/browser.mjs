import {spawn} from 'node:child_process';
import {mkdtemp,rm} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
export async function browser(){
  const profile=await mkdtemp(join(tmpdir(),'reader-browser-'));
  const child=spawn(process.env.CHROME_BIN||'/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',[
    '--headless=new','--no-first-run','--no-default-browser-check','--disable-background-networking',
    '--disable-component-update','--allow-file-access-from-files','--remote-debugging-pipe',
    ...(process.env.CHROME_SINGLE_PROCESS==='1'?['--single-process','--no-sandbox','--no-zygote']:[]),`--user-data-dir=${profile}`
  ],{stdio:['ignore','ignore','pipe','pipe','pipe']});
  let serial=0,buf='',stderr=''; const pending=new Map();
  let sessionId=null;
  child.stderr.on('data',b=>{stderr=(stderr+b).slice(-4096)});
  child.on('error',e=>{for(const p of pending.values())p.reject(e);pending.clear()});
  child.on('exit',(code,signal)=>{for(const p of pending.values()){clearTimeout(p.timer);p.reject(Error(`browser exited ${code}/${signal}: ${stderr}`))}pending.clear()});
  child.stdio[4].on('data',b=>{
    buf+=b;let n;
    while((n=buf.indexOf('\0'))>=0){
      const s=buf.slice(0,n);buf=buf.slice(n+1);if(!s)continue;
      const msg=JSON.parse(s);
      if(msg.id!==undefined){
        const p=pending.get(msg.id);
        if(p){pending.delete(msg.id);clearTimeout(p.timer);msg.error?p.reject(Error(JSON.stringify(msg.error))):p.resolve(msg.result)}
      } else if(msg.method==='Page.javascriptDialogOpening' && sessionId){
        // Headless automation: dismiss alert/confirm/prompt so handlers never block.
        send('Page.handleJavaScriptDialog',{accept:true},sessionId).catch(()=>{});
      }
    }
  });
  function send(method,params={},sid){
    return new Promise((resolve,reject)=>{
      const id=++serial,timer=setTimeout(()=>{pending.delete(id);reject(Error(`CDP timeout ${method}: ${stderr}`))},30000);
      pending.set(id,{resolve,reject,timer});child.stdio[3].write(JSON.stringify({id,method,params,...(sid?{sessionId:sid}:{})})+'\0');
    });
  }
  const {targetId}=await send('Target.createTarget',{url:'about:blank'});
  const attached=await send('Target.attachToTarget',{targetId,flatten:true});
  sessionId=attached.sessionId;
  const call=(method,params)=>send(method,params,sessionId);
  await call('Page.enable');await call('Runtime.enable');
  async function evaluate(expression){
    const r=await call('Runtime.evaluate',{expression,awaitPromise:true,returnByValue:true,userGesture:true});
    if(r.exceptionDetails)throw Error(r.exceptionDetails.exception?.description||r.exceptionDetails.text);
    return r.result.value;
  }
  return {call,sendBrowser:(method,params)=>send(method,params),evaluate,
    async setDownloadPath(downloadPath){
      await send('Browser.setDownloadBehavior',{behavior:'allow',downloadPath,eventsEnabled:true});
    },
    async open(url){
      await call('Page.navigate',{url});
      for(let n=0;n<200;n++){
        if(await evaluate('document.readyState === "complete"'))return;
        await new Promise(r=>setTimeout(r,25));
      }
      throw Error('page load timeout');
    },async close(){
      child.kill('SIGTERM');await new Promise(r=>child.exitCode!==null?r():child.once('exit',r));
      await rm(profile,{recursive:true,force:true,maxRetries:3});
    }};
};
