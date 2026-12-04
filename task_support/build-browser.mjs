import { stripTypeScriptTypes } from 'node:module';
import { readFileSync, mkdirSync, writeFileSync } from 'node:fs';
const root = new URL('../', import.meta.url);
const source = readFileSync(new URL('src/vanillatree.ts',root),'utf8');
mkdirSync(new URL('browser/',root), {recursive:true});
writeFileSync(new URL('browser/vanillatree.js',root), stripTypeScriptTypes(source));
console.log('BROWSER_MODULE_READY');
