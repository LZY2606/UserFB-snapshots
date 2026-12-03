import http from 'node:http';
import {readFile, mkdtemp, rm, stat} from 'node:fs/promises';
import {spawn} from 'node:child_process';
import {tmpdir} from 'node:os';
import {resolve, extname, sep} from 'node:path';
const root = resolve(new URL('..', import.meta.url).pathname);
const mode = process.argv[2] || 'baseline';
if (!['baseline','target'].includes(mode)) throw new Error('baseline or target required');
if (mode === 'target' && !(await stat(resolve(root,'test/documents.browser.js'))).size) throw new Error('empty target');
const server = http.createServer(async (req,res) => {
  const pathname = decodeURIComponent(new URL(req.url,'http://localhost').pathname);
  const file = resolve(root,'.'+pathname);
  if (!file.startsWith(root+sep)) {res.writeHead(403).end(); return;}
  try {res.setHeader('Content-Type',({'.js':'text/javascript','.mjs':'text/javascript','.css':'text/css','.html':'text/html'})[extname(file)] || 'application/octet-stream');res.end(await readFile(file));}
  catch {res.writeHead(404).end();}
});
await new Promise(ok => server.listen(0,'127.0.0.1',ok));
const profile = await mkdtemp(resolve(tmpdir(),'window-browser-'));
try {
  const chrome = process.env.CHROME_BIN || (process.platform === 'darwin' ? '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome' : 'chromium');
  const args = ['--headless=new','--no-sandbox','--disable-gpu','--disable-background-networking','--no-first-run','--no-default-browser-check','--window-size=1280,800','--virtual-time-budget=6000','--user-data-dir='+profile,'--dump-dom',`http://127.0.0.1:${server.address().port}/task_support/host.html?mode=${mode}`];
  const child = spawn(chrome,args); let output='', errors='';
  child.stdout.on('data',b=>output+=b); child.stderr.on('data',b=>errors+=b);
  const timer = setTimeout(()=>child.kill('SIGKILL'),25000);
  const code = await new Promise((ok,fail)=>{child.once('error',fail);child.once('close',(code,signal)=>ok(code === null ? signal : code));});clearTimeout(timer);
  if(code !== 0) throw new Error('browser exit '+code+' '+errors.slice(-1200));
  const match = output.match(/<pre id="task-result">([\s\S]*?)<\/pre>/);
  if (!match) throw new Error('browser report absent');
  const data = JSON.parse(match[1].replaceAll('&quot;','"').replaceAll('&lt;','<').replaceAll('&gt;','>').replaceAll('&amp;','&'));
  console.log(JSON.stringify(data)); if (!data.ok) process.exitCode=1;
} finally {server.close(); await rm(profile,{recursive:true,force:true,maxRetries:4,retryDelay:150});}
