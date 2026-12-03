import * as esbuild from 'esbuild-wasm';
import {readFile} from 'node:fs/promises';
const baseline=process.argv.includes('--baseline');
const plugins=baseline?[{name:'existing-function-visibility',setup(build){
  build.onLoad({filter:/src\/windows\/ExportWindow\.jsx$/},async args=>({contents:(await readFile(args.path,'utf8'))+'\nexport {makeToml};\n',loader:'jsx'}));
  build.onLoad({filter:/src\/panels\/colors\.jsx$/},async args=>({contents:(await readFile(args.path,'utf8'))+'\nexport {reflowInheritedColors,setInherited};\n',loader:'jsx'}));
}}]:[];
await esbuild.build({entryPoints:[baseline?'task_support/baseline-entry.mjs':'src/main.js'],bundle:true,format:'iife',target:'es2022',outfile:'www/js/main.js',jsxFactory:'Ui.quickh',plugins});
console.log('BUILD_OK '+(baseline?'baseline visibility only':'application'));
