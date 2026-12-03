import {registerHooks} from 'node:module';
import {readFileSync, existsSync, statSync} from 'node:fs';
import {fileURLToPath} from 'node:url';
const root=new URL('../',import.meta.url);
const packages={
 'happy-dom':'testdata/dom-runtime/packages/happy-dom/lib/index.js',
 'dompurify':'vendor/dompurify/dist/purify.es.mjs',
 'ws':'testdata/dom-runtime/packages/ws/wrapper.mjs',
 'whatwg-mimetype':'testdata/dom-runtime/packages/whatwg-mimetype/lib/mime-type.js'
};
registerHooks({
 resolve(spec,context,next){
  if(packages[spec])return {url:new URL(packages[spec],root).href,shortCircuit:true};
  if(spec==='entities'||spec.startsWith('entities/'))return {url:new URL('testdata/dom-runtime/packages/entities/dist/esm/'+(spec==='entities'?'index':spec.slice(9))+'.js',root).href,shortCircuit:true};
  let url;
  if(spec.startsWith('trix/'))url=new URL('src/'+spec,root);
  else if(context.parentURL?.startsWith(new URL('src/',root).href)&&!spec.startsWith('node:'))url=new URL(spec.startsWith('.')?spec:'./'+spec,context.parentURL);
  if(url){
   const path=fileURLToPath(url);
   if(existsSync(path+'.js'))url=new URL(url.href+'.js');
   else if(existsSync(path)&&statSync(path).isDirectory())url=new URL(url.href+'/index.js');
   return {url:url.href,shortCircuit:true};
  }
  return next(spec,context);
 },
 load(url,context,next){
  if(url===new URL('package.json',root).href){const value=JSON.parse(readFileSync(new URL(url),'utf8'));return {format:'module',source:'export const version='+JSON.stringify(value.version)+'; export default '+JSON.stringify(value)+';',shortCircuit:true};}
  if(url.startsWith(new URL('src/',root).href)&&url.endsWith('.js'))return {format:'module',source:readFileSync(new URL(url),'utf8'),shortCircuit:true};
  return next(url,context);
 }
});
