const assert=require('node:assert/strict'),fs=require('node:fs');
const lines=fs.readFileSync(process.argv[2],'utf8').trim().split(/\r?\n/);
let v=0,vt=0,f=0,textured=0;
for(const line of lines){const t=line.trim().split(/\s+/);
 if(t[0]==='v'){assert(t.length>=4);assert(t.slice(1,4).every(x=>Number.isFinite(Number(x))));v++;}
 if(t[0]==='vt'){assert(t.length>=3);assert(t.slice(1,3).every(x=>Number.isFinite(Number(x))));vt++;}
}
for(const line of lines){const t=line.trim().split(/\s+/);if(t[0]!=='f')continue;
 assert.equal(t.length,4);let n=0;
 for(const token of t.slice(1)){
  const p=token.split('/');assert(Number.isInteger(+p[0])&&+p[0]>0&&+p[0]<=v);
  if(p.length>1&&p[1]!==''){assert(Number.isInteger(+p[1])&&+p[1]>0&&+p[1]<=vt);n++;}
 }
 assert(n===0||n===3);f++;if(n===3)textured++;
}
assert(v>=3&&vt>=3&&f>=1&&textured>=1);
console.log(`OBJ_OUTPUT_OK vertices=${v} texcoords=${vt} faces=${f} textured=${textured}`);
