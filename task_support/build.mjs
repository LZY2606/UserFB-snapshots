import * as esbuild from 'esbuild-wasm';
import {readFile,mkdir} from 'node:fs/promises';
const baseline=process.argv.includes('--baseline');
const plugins=baseline?[{name:'existing-function-visibility',setup(build){
  build.onLoad({filter:/src\/windows\/ExportWindow\.jsx$/},async args=>({contents:(await readFile(args.path,'utf8'))+'\nexport {makeToml};\n',loader:'jsx'}));
  build.onLoad({filter:/src\/panels\/colors\.jsx$/},async args=>({contents:(await readFile(args.path,'utf8'))+'\nexport {reflowInheritedColors,setInherited};\n',loader:'jsx'}));
}}]:[];
await esbuild.build({entryPoints:[baseline?'task_support/baseline-entry.mjs':'src/main.js'],bundle:true,format:'iife',target:'es2022',outfile:'www/js/main.js',jsxFactory:'Ui.quickh',plugins});
console.log('BUILD_OK '+(baseline?'baseline visibility only':'application'));

// Node test helper bundle: real importToml/makeToml plus the State/bridge used
// by test/token-project.test.mjs (zip-roundtrip and cycles-history groups).
await mkdir('test/.build',{recursive:true});
const helperPlugins=[{name:'test-helper-visibility',setup(build){
  build.onLoad({filter:/src\/windows\/ExportWindow\.jsx$/},async args=>({contents:(await readFile(args.path,'utf8'))+'\nexport {makeToml};\n',loader:'jsx'}));
}}];
await esbuild.build({
	entryPoints:['task_support/test-helper-entry.mjs'],
	bundle:true,
	format:'esm',
	platform:'node',
	target:'es2022',
	outfile:'test/.build/token-helpers.mjs',
	jsxFactory:'Ui.quickh',
	plugins:helperPlugins,
	logLevel:'warning',
});
console.log('BUILD_OK test-helpers');
