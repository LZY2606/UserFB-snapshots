import { existsSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
export async function resolve(specifier, context, nextResolve) {
  if (context.parentURL?.includes('/lib/') && specifier.startsWith('.')) {
    const url = new URL(specifier, context.parentURL);
    if (!url.pathname.endsWith('.js') && existsSync(fileURLToPath(url) + '.js')) {
      return nextResolve(url.href + '.js', context);
    }
  }
  return nextResolve(specifier, context);
}
