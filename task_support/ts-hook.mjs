import { registerHooks, createRequire } from 'node:module';
import { readFileSync } from 'node:fs';
const require = createRequire(import.meta.url);
const ts = require('./compiler/lib/typescript.js');
const src = new URL('../src/', import.meta.url).href;
registerHooks({
  resolve(specifier, context, nextResolve) {
    if (context.parentURL?.startsWith(src) && /^\.\/[A-Za-z]+$/.test(specifier)) {
      return nextResolve(specifier + '.ts', context);
    }
    return nextResolve(specifier, context);
  },
  load(url, context, nextLoad) {
    if (url.startsWith(src) && url.endsWith('.ts')) {
      const source = readFileSync(new URL(url), 'utf8');
      const { outputText } = ts.transpileModule(source, { compilerOptions: {
        target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.ESNext
      } });
      return { format: 'module', source: outputText, shortCircuit: true };
    }
    return nextLoad(url, context);
  }
});
