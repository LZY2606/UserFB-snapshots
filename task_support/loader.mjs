import { registerHooks, createRequire } from 'node:module';
import { readFileSync, existsSync, statSync } from 'node:fs';
import { fileURLToPath, pathToFileURL } from 'node:url';
import path from 'node:path';
const require = createRequire(import.meta.url);
const ts = require('./typescript.cjs');
const root = path.resolve(fileURLToPath(new URL('..', import.meta.url)));
const aliases = {
  'tabbable': 'vendor/tabbable.mjs',
  '@floating-ui/core': 'packages/core/src/index.ts',
  '@floating-ui/dom': 'packages/dom/src/index.ts',
  '@floating-ui/utils': 'packages/utils/src/index.ts',
  '@floating-ui/utils/dom': 'packages/utils/src/dom.ts',
  'linkifyjs': 'packages/linkifyjs/src/linkify.mjs'
};
function locate(base) {
 for (const p of [base,base+'.ts',base+'.js',base+'.mjs',path.join(base,'index.ts'),path.join(base,'index.js')])
  if(existsSync(p)&&statSync(p).isFile())return p;
 if(base.endsWith('.js')&&existsSync(base.slice(0,-3)+'.ts'))return base.slice(0,-3)+'.ts';
}
registerHooks({
 resolve(specifier,context,nextResolve) {
  let p=aliases[specifier] ? locate(path.join(root,aliases[specifier])) : specifier.startsWith('.')&&context.parentURL?.startsWith('file:') ? locate(path.resolve(path.dirname(fileURLToPath(context.parentURL)),specifier)) : null;
  if(p)return {url:pathToFileURL(p).href,shortCircuit:true};
  return nextResolve(specifier,context);
 },
 load(url,context,nextLoad) {
  // Third-party packages (e.g. the isolated jsdom environment used by the
  // contracts) keep their own module format; only the workspace TypeScript
  // sources are transpiled here.
  if(url.startsWith('file:')&&/\.(?:ts|js)$/.test(url)&&!url.includes('/vendor/')&&!url.includes('/node_modules/')) {
   const p=fileURLToPath(url);const text=readFileSync(p,'utf8');
   return {format:'module',source:ts.transpileModule(text,{fileName:p.replace(/\.js$/,'.ts'),compilerOptions:{target:ts.ScriptTarget.ES2022,module:ts.ModuleKind.ESNext,esModuleInterop:true,allowJs:true}}).outputText,shortCircuit:true};
  }
  return nextLoad(url,context);
 }
});
