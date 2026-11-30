// Fixed assertion-counting driver; tests provide data-dependent assertions.
const path = require('node:path')
const { cases } = require(path.resolve(process.argv[2]))
const groups = ['kinematics', 'continuation', 'geometry']
if (!Array.isArray(cases) || cases.length === 0 || cases.length > 10000) throw Error('NO_CASES')
let total = 0
;(async () => {
 for (const group of groups) {
  const selected = cases.filter((c) => c.group === group)
  if (!selected.length) throw Error(`MISSING_GROUP ${group}`)
  let checks = 0
  for (const c of selected) {
   if (typeof c.name !== 'string' || !c.name || typeof c.run !== 'function' || c.skip) throw Error('INVALID_CASE')
   let local = 0
   await c.run((value, message = 'assertion') => { ++local; if (!value) throw Error(`CHECK_FAIL ${group}/${c.name}: ${message}`) })
   if (local === 0) throw Error(`NO_ASSERTIONS ${group}/${c.name}`)
   checks += local; ++total
   console.log(`CASE ${group} ${c.name} checks=${local}`)
  }
  console.log(`GROUP ${group} cases=${selected.length} checks=${checks} COMPLETE`)
 }
 if (total !== cases.length) throw Error('UNKNOWN_GROUP')
 console.log(`TARGET_COMPLETE cases=${total}`)
})().catch((e) => { console.error(e.stack); process.exitCode = 1 })
