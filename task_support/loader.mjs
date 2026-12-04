import fs from 'node:fs';
export async function resolve(specifier, context, next) {
  if (specifier.startsWith('.') && context.parentURL) {
    const url=new URL(specifier,context.parentURL);
    if ((!fs.existsSync(url) || !fs.statSync(url).isFile()) && fs.existsSync(new URL(url.href+'.js'))) return {url:url.href+'.js',shortCircuit:true};
  }
  return next(specifier,context);
}
