export function makeCheck(required) {
    const groups = new Map()
    let current
    return {
        async group(name, callback) {
            if (groups.has(name)) throw Error('duplicate group: ' + name)
            current = name
            groups.set(name, 0)
            await callback()
            current = undefined
        },
        ok(value, message = 'assertion') {
            if (!current) throw Error('assertion outside group')
            groups.set(current, groups.get(current) + 1)
            if (!value) throw Error(message)
        },
        equal(actual, expected, message = 'equality') {
            this.ok(JSON.stringify(actual) === JSON.stringify(expected),
                `${message}: ${JSON.stringify(actual)} != ${JSON.stringify(expected)}`)
        },
        finish() {
            for (const name of required)
                if (!(groups.get(name) > 0)) throw Error('missing assertions: ' + name)
            return Object.fromEntries(groups)
        },
    }
}
