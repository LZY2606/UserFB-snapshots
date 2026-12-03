import ejs from '../lib/esm/ejs.js';
import {fileURLToPath} from 'node:url';
export const reportPath=fileURLToPath(new URL('./views/report.ejs',import.meta.url));
export async function sendReport(res,data,{onError=()=>{},loadTemplate}={}) {
 try {const html=await ejs.renderFile(reportPath,data,{async:true,_with:false,localsName:'locals'});res.setHeader('Content-Type','text/html; charset=utf-8');res.end(html);}
 catch(error){onError(error);res.statusCode=500;res.end('Report failed');}
}
