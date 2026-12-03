// Test-only loader: the sources import each other with ".js" specifiers while the tree
// contains ".ts" files. Rewrite an unresolved ".js" specifier next to a sibling ".ts" file
// so Node's native TypeScript type-stripping can run the sources directly, without a build
// step or third-party tooling.
import { registerHooks } from 'node:module';
import { existsSync } from 'node:fs';
import { fileURLToPath } from 'node:url';

registerHooks({
    resolve(specifier, context, nextResolve) {
        if (specifier.endsWith('.js') && (specifier.startsWith('./') || specifier.startsWith('../')) && context.parentURL) {
            const candidate = new URL(specifier.slice(0, -3) + '.ts', context.parentURL);
            if (existsSync(fileURLToPath(candidate))) {
                return nextResolve(candidate.href, context);
            }
        }
        return nextResolve(specifier, context);
    }
});
