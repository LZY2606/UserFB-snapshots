import http from 'node:http'
import { readFileSync, existsSync, mkdtempSync, rmSync } from 'node:fs'
import { resolve, extname, dirname, sep } from 'node:path'
import { fileURLToPath } from 'node:url'
import { spawn } from 'node:child_process'
import { tmpdir } from 'node:os'
const root = resolve(dirname(fileURLToPath(import.meta.url)), '..')
const mode = process.argv[2]
if (!['baseline','target'].includes(mode)) throw Error('choose baseline or target')
if (mode === 'target' && !existsSync(resolve(root,'tests/visible-fragments.js')))
    throw Error('missing tests/visible-fragments.js')
const binary = process.env.CHROME_BIN || [
    '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
    '/usr/bin/chromium','/usr/bin/chromium-browser','/usr/bin/google-chrome',
].find(existsSync)
if (!binary) throw Error('Set CHROME_BIN to Chrome/Chromium')
const server = http.createServer((req,res) => {
    try {
        const path = resolve(root, '.' + decodeURIComponent(new URL(req.url,'http://localhost').pathname))
        if (!path.startsWith(root + sep)) throw Error('outside root')
        const body = readFileSync(path)
        res.setHeader('Content-Type', ({'.js':'text/javascript','.html':'text/html','.css':'text/css'})[extname(path)] || 'text/plain')
        res.end(body)
    } catch { res.statusCode=404; res.end('not found') }
})
await new Promise(resolve => server.listen(0,'127.0.0.1',resolve))
const profile = mkdtempSync(resolve(tmpdir(),'reader-browser-'))
try {
    const address = `http://127.0.0.1:${server.address().port}/task_support/page.html?mode=${mode}`
    const result = await new Promise((resolve,reject) => {
        const child = spawn(binary,['--headless=new','--no-sandbox','--disable-gpu',
            '--disable-background-networking','--disable-component-update','--no-first-run',
            '--no-default-browser-check',`--user-data-dir=${profile}`,
            '--virtual-time-budget=12000','--dump-dom',address],{stdio:['ignore','pipe','pipe']})
        let out='',err=''
        child.stdout.on('data',chunk=>out+=chunk)
        child.stderr.on('data',chunk=>err+=chunk)
        const timer=setTimeout(()=>{child.kill('SIGKILL');reject(Error('browser timeout'))},45000)
        child.on('error',reject)
        child.on('exit',code=>{clearTimeout(timer);resolve({code,out,err})})
    })
    if (result.code !== 0) throw Error('browser failed: '+result.err.slice(-1500))
    const raw = result.out.match(/<pre id="result">([^<]*)<\/pre>/)?.[1]
    if (!raw || raw === 'PENDING') throw Error('browser produced no completed result')
    const decoded=raw.replaceAll('&quot;','"').replaceAll('&gt;','>').replaceAll('&lt;','<').replaceAll('&amp;','&')
    const report=JSON.parse(decoded)
    if (!report.ok) throw Error(JSON.stringify(report))
    console.log(JSON.stringify(report))
    console.log(mode === 'baseline' ? 'READER_BASELINE_OK' : 'READER_TARGET_OK')
} finally { server.close(); rmSync(profile,{recursive:true,force:true}) }
