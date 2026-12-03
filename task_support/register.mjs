import {registerHooks} from 'node:module';
registerHooks({
  resolve(specifier, context, next) {
    if(specifier==='element-class') return next(new URL('./element-class.mjs',import.meta.url).href,context);
    if (specifier.startsWith('.') && !/\.[a-z]+$/i.test(specifier))
      specifier += '.js';
    return next(specifier, context);
  },
  load(url, context, next) {
    if (url.endsWith('.css')) return {format:'module', source:'export default "";', shortCircuit:true};
    return next(url, context);
  },
});
