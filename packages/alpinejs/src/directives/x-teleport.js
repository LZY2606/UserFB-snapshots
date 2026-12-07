import { isCloning, skipDuringClone } from "../clone"
import { directive } from "../directives"
import { initTree, destroyTree } from "../lifecycle"
import { mutateDom, onElRemoved } from "../mutation"
import { addScopeToNode } from "../scope"
import { warn } from "../utils/warn"

directive('teleport', (el, { modifiers, expression }, { effect, cleanup, evaluateLater }) => {
    if (el.tagName.toLowerCase() !== 'template') warn('x-teleport can only be used on a <template> tag', el)

    let clone = el.content.cloneNode(true).firstElementChild

    // Add reference to element on <template x-teleport, and visa versa.
    el._x_teleport = clone
    clone._x_teleportBack = el

    // Add the key to the DOM so they can be more easily searched for and linked up...
    el.setAttribute('data-teleport-template', true)
    clone.setAttribute('data-teleport-target', true)

    // Forward event listeners:
    if (el._x_forwardEvents) {
        el._x_forwardEvents.forEach(eventName => {
            clone.addEventListener(eventName, e => {
                e.stopPropagation()

                el.dispatchEvent(new e.constructor(e.type, e))
            })
        })
    }

    addScopeToNode(clone, {}, el)

    let placeInDom = (clone, target, modifiers) => {
        if (modifiers.includes('prepend')) {
            // insert element before the target
            target.parentNode.insertBefore(clone, target)
        } else if (modifiers.includes('append')) {
            // insert element after the target
            target.parentNode.insertBefore(clone, target.nextSibling)
        } else {
            // origin
            target.appendChild(clone)
        }
    }

    // Static teleport: the expression IS the selector itself...
    if (! modifiers.includes('reactive')) {
        let target = getTarget(expression)

        mutateDom(() => {
            skipDuringClone(() => {
                placeInDom(clone, target, modifiers)

                initTree(clone)
            })()
        })

        el._x_teleportPutBack = () => {
            let target = getTarget(expression)

            mutateDom(() => {
                placeInDom(el._x_teleport, target, modifiers)
            })
        }

        cleanup(() =>
          mutateDom(() => {
            clone.remove()
            destroyTree(clone)
          })
        )

        return
    }

    // Reactive teleport: the expression is evaluated as an Alpine expression
    // that resolves TO a selector (or element). Whenever the resolved target
    // changes, the existing clone is moved over to it, not recreated...
    let evaluate = evaluateLater(expression)

    // A detached element to "park" the clone in while no target is available.
    // This keeps the clone (and all its Alpine state) alive without being
    // part of the page...
    let holder = document.createElement('div')

    let selector
    let currentTarget = null
    let isPlaced = false
    let isDestroyed = false
    let observer = null

    let findTarget = value => skipDuringClone(() => {
        if (value instanceof Element) return value
        if (typeof value !== 'string' || value.trim() === '') return null

        try {
            return document.querySelector(value)
        } catch (e) {
            return null
        }
    }, () => {
        return teleportContainerDuringClone
    })()

    let parkClone = () => {
        if (clone.parentNode === holder) return

        mutateDom(() => holder.appendChild(clone))
    }

    let startWaiting = () => {
        if (observer || isCloning) return

        // Watch the page for a matching target to appear...
        observer = new MutationObserver(() => sync())

        observer.observe(document, { childList: true, subtree: true, attributes: true })
    }

    let stopWaiting = () => {
        if (! observer) return

        observer.disconnect()
        observer = null
    }

    let placeClone = target => {
        if (isPlaced && target === currentTarget) return

        currentTarget = target
        isPlaced = true

        mutateDom(() => placeInDom(clone, target, modifiers))

        // If the target is removed from the page, rescue the clone before it
        // gets destroyed along with the target, then wait for a new target...
        if (! isCloning) onElRemoved(target, () => {
            if (isDestroyed || target !== currentTarget) return

            currentTarget = null
            isPlaced = false

            parkClone()
            startWaiting()
        })
    }

    let sync = () => {
        if (isDestroyed) return

        let target = findTarget(selector)

        if (target) {
            stopWaiting()
            placeClone(target)
        } else {
            currentTarget = null
            isPlaced = false

            parkClone()
            startWaiting()
        }
    }

    // Registering the effect runs it immediately, so the clone gets
    // placed (or parked) before it is initialized, just like the
    // static path above...
    effect(() => evaluate(value => {
        selector = value

        sync()
    }), { priority: 'structural' })

    mutateDom(() => {
        skipDuringClone(() => {
            initTree(clone)
        })()
    })

    el._x_teleportPutBack = () => {
        if (! currentTarget) return

        mutateDom(() => {
            placeInDom(el._x_teleport, currentTarget, modifiers)
        })
    }

    cleanup(() => {
        isDestroyed = true

        stopWaiting()

        mutateDom(() => {
            clone.remove()
            destroyTree(clone)
          })
    })
})

let teleportContainerDuringClone = document.createElement('div')

function getTarget(expression) {
    let target = skipDuringClone(() => {
        return document.querySelector(expression)
    }, () => {
        return teleportContainerDuringClone
    })()

    if (! target) warn(`Cannot find x-teleport element for selector: "${expression}"`)

    return target
}
