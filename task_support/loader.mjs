import fs from 'node:fs';
import {fileURLToPath,pathToFileURL} from 'node:url';
import path from 'node:path';
const root=fileURLToPath(new URL('../',import.meta.url));
export async function resolve(specifier,context,next){
 if(specifier.startsWith('node:'))return next(specifier,context);
 let p;
 if(specifier.startsWith('three/'))p=path.join(root,'vendor/node_modules',specifier);
 else if(specifier.startsWith('glsl-tokenizer/')||specifier.startsWith('@sicmutils/glsl-parser/'))p=path.join(root,'vendor/node_modules',specifier);
 else if(specifier.startsWith('.')&&context.parentURL?.startsWith('file:'))p=fileURLToPath(new URL(specifier,context.parentURL));
 if(p){if(fs.existsSync(p)&&fs.statSync(p).isDirectory())p=path.join(p,'index.js');else if(!path.extname(p))p+='.js';if(fs.existsSync(p))return {url:pathToFileURL(p).href,shortCircuit:true};}
 return next(specifier,context);
}
export async function load(url,context,next){if(url.startsWith('file:')){const p=fileURLToPath(url);if((p.startsWith(path.join(root,'src')+path.sep)||p.includes('/vendor/node_modules/three/src/'))&&p.endsWith('.js'))return {format:p.endsWith('/src/linker/priority.js')?'commonjs':'module',source:fs.readFileSync(p,'utf8'),shortCircuit:true};}return next(url,context);}
