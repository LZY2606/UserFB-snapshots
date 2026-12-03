import { readFile } from 'node:fs/promises';
const production = new URL('../src/', import.meta.url).href;
export async function resolve(specifier, context, nextResolve) {
  if (context.parentURL?.startsWith(production) && specifier.startsWith('.') && !/\.[a-z]+$/i.test(specifier)) {
    return nextResolve(specifier + '.js', context);
  }
  return nextResolve(specifier, context);
}
export async function load(url, context, nextLoad) {
  if (url.startsWith(production) && url.endsWith('.js')) {
    return { format: 'module', source: await readFile(new URL(url), 'utf8'), shortCircuit: true };
  }
  return nextLoad(url, context);
}
