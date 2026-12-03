/* eslint-env jasmine */
/* global Split */
/* eslint-disable no-var, func-names, prefer-arrow-callback, object-shorthand, prefer-template */

function calcParts(expr) {
    var re = /calc\(([\d]*\.?[\d]*?)%\s?-\s?([\d]+)px\)/
    var m = re.exec(expr)

    return {
        percentage: parseFloat(m[1]),
        pixels: parseInt(m[2], 10),
    }
}

describe('Split', function() {
    beforeEach(function() {
        document.body.style.width = '800px'
        document.body.style.height = '600px'

        this.a = document.createElement('div')
        this.b = document.createElement('div')
        this.c = document.createElement('div')

        this.a.id = 'a'
        this.b.id = 'b'
        this.c.id = 'c'

        document.body.appendChild(this.a)
        document.body.appendChild(this.b)
        document.body.appendChild(this.c)
    })

    afterEach(function() {
        document.body.removeChild(this.a)
        document.body.removeChild(this.b)
        document.body.removeChild(this.c)
    })

    it('splits in two when given two elements', function() {
        Split(['#a', '#b'])

        expect(this.a.style.width).toContain('calc(50% - 5px)')
        expect(this.b.style.width).toContain('calc(50% - 5px)')
    })

    it('splits in three when given three elements', function() {
        Split(['#a', '#b', '#c'])

        expect(calcParts(this.a.style.width).percentage).toBeCloseTo(33.33)
        expect(calcParts(this.b.style.width).percentage).toBeCloseTo(33.33)
        expect(calcParts(this.c.style.width).percentage).toBeCloseTo(33.33)

        expect(calcParts(this.a.style.width).pixels).toBe(5)
        expect(calcParts(this.b.style.width).pixels).toBe(10)
        expect(calcParts(this.c.style.width).pixels).toBe(5)
    })

    it('splits vertically when direction is vertical', function() {
        Split(['#a', '#b'], {
            direction: 'vertical',
        })

        expect(this.a.style.height).toContain('calc(50% - 5px)')
        expect(this.b.style.height).toContain('calc(50% - 5px)')
    })

    it('splits in percentages when given sizes', function() {
        Split(['#a', '#b'], {
            sizes: [25, 75],
        })

        expect(this.a.style.width).toContain('calc(25% - 5px)')
        expect(this.b.style.width).toContain('calc(75% - 5px)')
    })

    it('splits in percentages when given sizes', function() {
        Split(['#a', '#b'], {
            sizes: [25, 75],
        })

        expect(this.a.style.width).toContain('calc(25% - 5px)')
        expect(this.b.style.width).toContain('calc(75% - 5px)')
    })

    it('accounts for gutter size', function() {
        Split(['#a', '#b'], {
            gutterSize: 20,
        })

        expect(this.a.style.width).toContain('calc(50% - 10px)')
        expect(this.b.style.width).toContain('calc(50% - 10px)')
    })

    it('accounts for gutter size with more than two elements', function() {
        Split(['#a', '#b', '#c'], {
            gutterSize: 20,
        })

        expect(calcParts(this.a.style.width).percentage).toBeCloseTo(33.33)
        expect(calcParts(this.b.style.width).percentage).toBeCloseTo(33.33)
        expect(calcParts(this.c.style.width).percentage).toBeCloseTo(33.33)

        expect(calcParts(this.a.style.width).pixels).toBe(10)
        expect(calcParts(this.b.style.width).pixels).toBe(20)
        expect(calcParts(this.c.style.width).pixels).toBe(10)
    })

    it('accounts for gutter size when direction is vertical', function() {
        Split(['#a', '#b'], {
            direction: 'vertical',
            gutterSize: 20,
        })

        expect(this.a.style.height).toContain('calc(50% - 10px)')
        expect(this.b.style.height).toContain('calc(50% - 10px)')
    })

    it('accounts for gutter size with more than two elements when direction is vertical', function() {
        Split(['#a', '#b', '#c'], {
            direction: 'vertical',
            gutterSize: 20,
        })

        expect(calcParts(this.a.style.height).percentage).toBeCloseTo(33.33)
        expect(calcParts(this.b.style.height).percentage).toBeCloseTo(33.33)
        expect(calcParts(this.c.style.height).percentage).toBeCloseTo(33.33)

        expect(calcParts(this.a.style.height).pixels).toBe(10)
        expect(calcParts(this.b.style.height).pixels).toBe(20)
        expect(calcParts(this.c.style.height).pixels).toBe(10)
    })

    it('set size directly when given css values', function() {
        Split(['#a', '#b'], {
            sizes: ['150px', '640px'],
        })

        expect(this.a.style.width).toBe('150px')
        expect(this.b.style.width).toBe('640px')
    })

    it('adjusts sizes using setSizes', function() {
        var split = Split(['#a', '#b'])

        split.setSizes([70, 30])

        expect(this.a.style.width).toContain('calc(70% - 5px)')
        expect(this.b.style.width).toContain('calc(30% - 5px)')
    })

    it('collapse splits', function() {
        var split = Split(['#a', '#b'])

        split.collapse(0)

        expect(this.a.getBoundingClientRect().width).toBeCloseTo(100, 0)
        expect(this.b.getBoundingClientRect().width).toBeCloseTo(800 - 100 - 10, 0)

        split.collapse(1)

        expect(this.a.getBoundingClientRect().width).toBeCloseTo(800 - 100 - 10, 0)
        expect(this.b.getBoundingClientRect().width).toBeCloseTo(100, 0)
    })

    it('returns sizes', function() {
        var split = Split(['#a', '#b'])
        var sizes = split.getSizes()

        expect(sizes).toEqual([50, 50])

        split.setSizes([70, 30])

        sizes = split.getSizes()

        expect(sizes).toEqual([70, 30])
    })

    it('sets element styles using the elementStyle function', function() {
        Split(['#a', '#b'], {
            elementStyle: function(dimension, size) {
                return {
                    width: size + '%',
                }
            },
        })

        expect(this.a.style.width).toBe('50%')
        expect(this.b.style.width).toBe('50%')
    })
})

describe('Split constraint layout', function() {
    beforeEach(function() {
        document.body.style.width = '800px'
        document.body.style.height = '600px'

        this.a = document.createElement('div')
        this.b = document.createElement('div')
        this.c = document.createElement('div')

        this.a.id = 'left'
        this.b.id = 'center'
        this.c.id = 'right'

        document.body.appendChild(this.a)
        document.body.appendChild(this.b)
        document.body.appendChild(this.c)
    })

    afterEach(function() {
        document.body.removeChild(this.a)
        document.body.removeChild(this.b)
        document.body.removeChild(this.c)
    })

    function resizeWindow(width) {
        document.body.style.width = width + 'px'
        window.dispatchEvent(new Event('resize'))
    }

    it('saves and restores layouts keyed by pane id', function() {
        var split = Split(['#left', '#center', '#right'], {
            sizes: [20, 50, 30],
            minSize: 10,
        })
        var layout = split.saveLayout()
        var sizes

        expect(layout.panes.map(function(pane) { return pane.id })).toEqual([
            'left',
            'center',
            'right',
        ])

        split.setSizes([10, 10, 80])
        split.restoreLayout(layout)

        sizes = split.getSizes()
        expect(sizes[0]).toBeCloseTo(20, 1)
        expect(sizes[1]).toBeCloseTo(50, 1)
        expect(sizes[2]).toBeCloseTo(30, 1)

        split.destroy()
    })

    it('saves the pre-collapse ratio and restores it on expand', function() {
        var split = Split(['#left', '#center', '#right'], {
            sizes: [30, 40, 30],
            minSize: 50,
        })
        var layout

        split.collapse(2)

        layout = split.saveLayout()
        expect(layout.panes[2].collapsed).toBe(true)
        expect(layout.panes[2].expandedSize).toBeCloseTo(30, 1)

        split.expand(2)
        expect(split.getSizes()[2]).toBeCloseTo(30, 1)

        split.destroy()
    })

    it('collapses collapsible panes by priority when the window shrinks', function() {
        var split = Split(['#left', '#center', '#right'], {
            sizes: [34, 33, 33],
            minSize: [200, 200, 200],
            collapsible: true,
            collapsePriority: ['right', 'center', 'left'],
        })
        var sizes

        resizeWindow(500)

        sizes = split.getSizes()
        expect(sizes[2]).toBe(0)
        expect(sizes[0]).toBeGreaterThan(0)
        expect(sizes[1]).toBeGreaterThan(0)

        resizeWindow(300)

        sizes = split.getSizes()
        expect(sizes[1]).toBe(0)
        expect(sizes[2]).toBe(0)
        expect(sizes[0]).toBeGreaterThan(0)

        resizeWindow(800)

        sizes = split.getSizes()
        expect(sizes[0]).toBeGreaterThan(0)
        expect(sizes[1]).toBeGreaterThan(0)
        expect(sizes[2]).toBeGreaterThan(0)

        split.destroy()
    })

    it('keeps user-collapsed panes collapsed when the window grows', function() {
        var split = Split(['#left', '#center', '#right'], {
            sizes: [34, 33, 33],
            minSize: [200, 200, 200],
            collapsible: true,
            collapsePriority: ['right', 'center', 'left'],
        })
        var sizes

        resizeWindow(500)
        expect(split.getSizes()[2]).toBe(0)

        split.collapse(1)

        resizeWindow(800)

        sizes = split.getSizes()
        expect(sizes[2]).toBeGreaterThan(0)
        expect(split.saveLayout().panes[1].collapsed).toBe(true)
        expect(sizes[1]).toBeLessThan(sizes[2])

        split.destroy()
    })

    it('restores layouts with removed panes keeping surviving ratios', function() {
        var split = Split(['#left', '#center', '#right'], {
            sizes: [20, 50, 30],
            minSize: 10,
        })
        var layout = split.saveLayout()
        var split2
        var sizes

        split.destroy()

        document.body.removeChild(this.b)

        split2 = Split(['#left', '#right'], {
            minSize: 10,
        })
        split2.restoreLayout(layout)

        sizes = split2.getSizes()
        expect(sizes[0]).toBeCloseTo(40, 1)
        expect(sizes[1]).toBeCloseTo(60, 1)

        split2.destroy()

        // restore the element for afterEach
        document.body.insertBefore(this.b, this.c)
    })

    it('clamps setSizes to minimum sizes without losing the total', function() {
        var split = Split(['#left', '#center', '#right'], {
            minSize: [100, 100, 100],
        })
        var sizes

        split.setSizes([5, 5, 90])

        sizes = split.getSizes()
        expect(sizes[0]).toBeCloseTo(((100 + 5) / 800) * 100, 1)
        expect(sizes[1]).toBeCloseTo(((100 + 10) / 800) * 100, 1)
        expect(sizes[0] + sizes[1] + sizes[2]).toBeCloseTo(100, 6)

        split.destroy()
    })
})
