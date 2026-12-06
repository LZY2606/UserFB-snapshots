// Test-only module hooks so the editor's TypeScript sources can be imported
// directly from Node's built-in test runner:
//  - extensionless TS imports (the codebase writes "./assets" style specifiers)
//  - SVG text imports (esbuild handles these in the browser bundle)
import { registerHooks } from 'node:module';

registerHooks({
	resolve(specifier, context, nextResolve) {
		try {
			return nextResolve(specifier, context);
		} catch (e) {
			if(e.code === 'ERR_MODULE_NOT_FOUND' && !/\.[a-zA-Z0-9]+$/.test(specifier)) {
				try {
					return nextResolve(specifier + '.ts', context);
				} catch {
					return nextResolve(specifier + '.js', context);
				}
			}
			throw e;
		}
	},
	load(url, context, nextLoad) {
		if(url.endsWith('.svg')) {
			return { format: 'module', source: 'export default "";', shortCircuit: true };
		}
		return nextLoad(url, context);
	}
});
