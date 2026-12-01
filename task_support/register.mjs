import { registerHooks } from 'node:module';
import fs from 'node:fs';
registerHooks({resolve(specifier,context,nextResolve){if(specifier==='t3d')return {url:new URL('../src/main.js',import.meta.url).href,shortCircuit:true};return nextResolve(specifier,context);},load(url,context,nextLoad){
 if(url.endsWith('.glsl'))return {format:'module',source:'export default '+JSON.stringify(fs.readFileSync(new URL(url),'utf8'))+';',shortCircuit:true};
 return nextLoad(url,context);
}});
