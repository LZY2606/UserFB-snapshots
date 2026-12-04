import { registerHooks } from 'node:module';
registerHooks({resolve(specifier, context, nextResolve) {
  if (specifier === 'path-to-regexp') return {url: new URL('../vendor/path-to-regexp/index.js',import.meta.url).href,shortCircuit:true};
  if (specifier.startsWith('.') && !/\.[a-z]+$/i.test(specifier)) return nextResolve(specifier+'.js',context);
  return nextResolve(specifier,context);
}});
