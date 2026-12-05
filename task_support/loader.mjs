import {readFile} from 'node:fs/promises';
import {extname} from 'node:path';
export async function resolve(specifier,context,next){
 if(specifier.startsWith('.') && !extname(specifier)) specifier+='.js';
 return next(specifier,context);
}
export async function load(url,context,next){
 if(url.endsWith('.less')) return {format:'module',source:'export default "";',shortCircuit:true};
 if(url.endsWith('.json')) return {format:'module',source:'export default '+await readFile(new URL(url),'utf8')+';',shortCircuit:true};
 return next(url,context);
}
