// `node --import ./bench/register.mjs <script>` lets Node run src/*.ts directly:
// extensionless relative imports resolve to .ts files and `media-captions` maps to src/index.ts.
import { registerHooks } from 'node:module';
import { existsSync } from 'node:fs';
import { fileURLToPath, pathToFileURL } from 'node:url';
import path from 'node:path';

globalThis.__DEV__ = process.env.MEDIA_CAPTIONS_DEV === '1';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');

registerHooks({
  resolve(specifier, context, next) {
    if (specifier === 'media-captions') {
      return next(pathToFileURL(path.join(root, 'src/index.ts')).href, context);
    }
    if ((specifier.startsWith('./') || specifier.startsWith('../')) && context.parentURL?.startsWith('file:')) {
      const base = path.resolve(path.dirname(fileURLToPath(context.parentURL)), specifier);
      if (!path.extname(base) || !existsSync(base)) {
        for (const cand of [base + '.ts', path.join(base, 'index.ts')]) {
          if (existsSync(cand)) return next(pathToFileURL(cand).href, context);
        }
      }
    }
    return next(specifier, context);
  },
});
