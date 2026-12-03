export async function runChecked(load, expected) {
    const result = {ok:false, groups:{}, observations:{}}
    let active = null
    const check = {
        async group(name, fn) {
            if (!expected.includes(name) || active || name in result.groups) throw Error('Invalid group: '+name)
            active = name; result.groups[name] = 0
            try { await fn() } finally { active = null }
        },
        ok(condition, message) {
            if (!active) throw Error('Assertion outside group')
            if (!condition) throw Error(message || 'Assertion failed')
            result.groups[active]++
        },
        observe(name, value) {result.observations[name] = value},
    }
    try {
        const mod = await load()
        if (typeof mod.run !== 'function') throw Error('Export async run(check)')
        await mod.run(check)
        for (const group of expected) if (!(result.groups[group] >= 3)) throw Error('Need three assertions: '+group)
        result.ok = true
    } catch (error) {result.error = String(error.stack || error)}
    return result
}
