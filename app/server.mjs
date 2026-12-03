import {createServer} from 'node:http';
import {sendReport} from './send.mjs';
createServer((req,res)=>{
 if(req.url!=='/report'){res.statusCode=404;res.end('Not found');return;}
 void sendReport(res,{title:'root',value:async()=>42},{onError:e=>console.error(e.message)});
}).listen(4174,'127.0.0.1',()=>console.log('http://127.0.0.1:4174/report'));
