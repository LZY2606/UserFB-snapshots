const fs = require('node:fs');
const path = require('node:path');
const css2json = require('css2json');
function walk(dir) {
  for (const entry of fs.readdirSync(dir,{withFileTypes:true})) {
    const file=path.join(dir,entry.name);
    if(entry.isDirectory())walk(file);
    else if(file.endsWith('.css')) {
      // Same conversion as upstream build/CssToJson.js; no editor behavior changes.
      const quote=s=>s.replace(/"/g,"'");
      const rules=Object.entries(css2json(fs.readFileSync(file,'utf8'))).map(([selector,block])=>`"${quote(selector).replace(/\r?\n/g,' ')}":"${quote(Object.entries(block).map(([p,v])=>`${p}:${encodeURIComponent(v)}`).join(';'))}"`).join(',');
      fs.writeFileSync(file+'.js',`export default {${rules}}\n`);
    }
  }
}
walk('src');
console.log('CSS_GENERATED');
