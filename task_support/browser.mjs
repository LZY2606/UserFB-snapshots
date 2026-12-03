import { chromium } from 'playwright-core';
import { build } from 'esbuild';
import fs from 'node:fs';
export async function browser() {
  return chromium.launch({executablePath:process.env.CHROME_BIN || 'chromium',headless:true,args:['--no-sandbox']});
}
export async function runtime() {
  const result=await build({entryPoints:['src/index.js'],bundle:true,format:'iife',globalName:'Paged',write:false});
  return result.outputFiles[0].text;
}
