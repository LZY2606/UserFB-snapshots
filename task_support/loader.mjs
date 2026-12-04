import {readFile} from 'node:fs/promises';
import {existsSync} from 'node:fs';
import {fileURLToPath} from 'node:url';
export async function resolve(specifier,context,next){
 if(specifier.startsWith('.')&&context.parentURL?.includes('/src/')){
  const url=new URL(specifier,context.parentURL);
  if(existsSync(fileURLToPath(url)+'.js'))return {url:url.href+'.js',shortCircuit:true};
 }
 return next(specifier,context);
}
export async function load(url,context,next){
 if(url.includes('/src/')&&url.endsWith('.js')){
  let source=await readFile(new URL(url),'utf8');
  // SCSS compilation and layout are outside this offline DOM host.
  source=source.replace(/require\(['"]([^'"]+\.scss)['"]\)/g,"''");
  const templates=[...source.matchAll(/require\(['"]([^'"]+\.hbs)['"]\)/g)];
  for(const match of templates){
   const template=await readFile(new URL(match[1],url),'utf8');
   source=source.replace(match[0],'Handlebars.compile('+JSON.stringify(template)+')');
  }
  if(templates.length)source="import Handlebars from 'handlebars'; import "+JSON.stringify(new URL('../src/lib/handlebars.js',import.meta.url).href)+";\n"+source;
  if(url.endsWith('/handlebars.js'))source=source.replace("require('handlebars/runtime')","require('handlebars')");
  if(source.includes('module.exports')){
   source="import {createRequire} from 'node:module'; const require=createRequire(import.meta.url);\n"+source;
   source=source.replace('module.exports =','export default');
  }
  return {format:'module',source,shortCircuit:true};
 }
 return next(url,context);
}
