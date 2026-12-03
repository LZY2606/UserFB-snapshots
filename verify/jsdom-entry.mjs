import { createApp, reactive } from '../src/index'
import { parseBindDirectiveName } from '../src/binding-layers'
import { runBindingLayersTests } from '../tests/binding-layers.spec.js'

async function main() {
  const doc = globalThis.__BL_DOC__
  const results = await runBindingLayersTests({
    createApp,
    reactive,
    parseBindDirectiveName,
    doc
  })

  let failed = 0
  for (const r of results) {
    if (r.ok) {
      console.log(`PASS  - ${r.name}`)
    } else {
      failed++
      console.log(`FAIL  - ${r.name}`)
      console.error(r.error)
    }
  }
  console.log(`\n${results.length - failed}/${results.length} bindingLayers scenarios passed`)
  if (failed) {
    console.log('JSDOM_BINDING_LAYERS_FAIL')
    process.exit(1)
  }
  console.log('JSDOM_BINDING_LAYERS_ALL_PASS')
  process.exit(0)
}

main().catch((e) => {
  console.error(e)
  console.log('JSDOM_BINDING_LAYERS_FAIL')
  process.exit(1)
})
