import ejs from '../lib/esm/ejs.js';
import {fileURLToPath} from 'node:url';
export const reportPath=fileURLToPath(new URL('./views/report.ejs',import.meta.url));
export const streamReportPath=fileURLToPath(new URL('./views/report-stream.ejs',import.meta.url));

// Buffered path kept as the reference implementation.
export async function sendBufferedReport(res,data,{onError=()=>{}}={}) {
 try {const html=await ejs.renderFile(reportPath,data,{async:true,_with:false,localsName:'locals'});res.setHeader('Content-Type','text/html; charset=utf-8');res.end(html);}
 catch(error){onError(error);res.statusCode=500;res.end('Report failed');}
}

// Resolves on drain, or on close if the response goes away first, so a
// disconnect never leaves the pump suspended on a drain that will not come.
function onceWritable(res) {
 return new Promise(resolve=>{
  const finish=()=>{
   res.removeListener('drain',onDrain);
   res.removeListener('close',onClose);
   resolve();
  };
  const onDrain=finish;
  const onClose=finish;
  res.on('drain',onDrain);
  res.on('close',onClose);
 });
}

export async function sendReport(res,data,{onError=()=>{},loadTemplate}={}) {
 const options={filename:streamReportPath,async:true,_with:false,localsName:'locals'};
 if(loadTemplate)options.loadTemplate=loadTemplate;
 const iterator=ejs.renderStream(undefined,data,options);
 let bodyStarted=false;
 let onClose;
 try {
  res.setHeader('Content-Type','text/html; charset=utf-8');
  await new Promise((resolve,reject)=>{
   // A normal client disconnect closes the iterator and settles the pump
   // without an error, so onError is not called.
   onClose=()=>{iterator.return().then(resolve,reject);};
   res.on('close',onClose);
   (async()=>{
    for await (const chunk of iterator) {
     bodyStarted=true;
     if(!res.write(chunk)) {
      await onceWritable(res);
     }
    }
    resolve();
   })().catch(reject);
  });
 }
 catch(error) {
  if(!bodyStarted) {
   // Nothing reached the client: the caller can still answer with a 500.
   res.statusCode=500;
   res.end('Report failed');
   onError(error);
  }
  else {
   // Headers/body already left the process. Keep the sent bytes, tear the
   // connection down and hand the original error over; no error page.
   res.destroy();
   onError(error);
  }
  return;
 }
 finally {
  if(onClose)res.removeListener('close',onClose);
 }
 // A normal disconnect settles the loop via the close listener without an
 // error, so onError is not invoked and res.end() is not called again.
 if(!res.writableEnded && !res.destroyed) {
  res.end();
 }
}
