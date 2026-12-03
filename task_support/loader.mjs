import {readFile} from 'node:fs/promises';
import {fileURLToPath} from 'node:url';
export async function resolve(specifier,context,next){
 if(specifier==='grid-template-utils')return {url:new URL('../packages/grid-template-utils/src/index.js',import.meta.url).href,shortCircuit:true};
 if(specifier.startsWith('.')&&!/\.[a-z]+$/i.test(specifier))specifier+='.js';
 return next(specifier,context);
}
export async function load(url,context,next){
 if(url.endsWith('/package.json'))return {format:'module',source:'export const version = '+JSON.stringify(JSON.parse(await readFile(fileURLToPath(url),'utf8')).version)+';',shortCircuit:true};
 if(url.endsWith('.js'))return {format:'module',source:await readFile(fileURLToPath(url),'utf8'),shortCircuit:true};
 return next(url,context);
}
