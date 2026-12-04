import {build} from 'esbuild'
import {mkdir} from 'node:fs/promises'
export async function buildRuntime() {
  await mkdir('.task-build',{recursive:true})
  await build({entryPoints:['task_support/entry.ts'],outfile:'.task-build/runtime.mjs',bundle:true,format:'esm',platform:'node',packages:'external',logLevel:'warning'})
}
