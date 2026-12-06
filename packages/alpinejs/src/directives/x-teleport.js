import { skipDuringClone } from "../clone"
import { directive } from "../directives"
import { evaluateLater } from "../evaluator"
import { initTree, destroyTree } from "../lifecycle"
import { mutateDom } from "../mutation"
import { addScopeToNode } from "../scope"
import { warn } from "../utils/warn"

directive('teleport', (el, { modifiers, expression }, { cleanup, effect }) => {
    if (el.tagName.toLowerCase() !== 'template') warn('x-teleport can only be used on a <template> tag', el)

    // The ".dynamic" modifier treats the expression as an Alpine expression
    // that evaluates to the target selector (re-evaluating it reactively),
    // instead of treating the expression itself as a static selector...
    let isDynamic = modifiers.includes('dynamic')

    let evaluateSelector = isDynamic ? evaluateLater(el, expression) : null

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

    let selector = isDynamic ? undefined : expression
    let target = null
    let isParked = false
    let isInitialized = false
    let hasWarnedAboutMissingTarget = false
    let released = false

    let findTarget = () => {
        if (! selector) return null

        return skipDuringClone(() => {
            try {
                return document.querySelector(selector)
            } catch (e) {
                // An invalid selector (possible with ".dynamic" since the
                // selector is the result of an expression) is treated the
                // same as a missing one: park and wait for a valid one...
                return null
            }
        }, () => {
            return teleportContainerDuringClone
        })()
    }

    // Move the clone to wherever it belongs right now: inside the matching
    // target, or into a hidden "parking lot" (keeping it alive, initialized,
    // and reactive) if no target exists on the page at the moment...
    let sync = () => {
        if (released) return

        // If the clone itself was deliberately removed and destroyed
        // (e.g. via "$refs.foo.remove()"), there's nothing left to move...
        if (isInitialized && ! clone._x_marker) return

        let newTarget = findTarget()

        mutateDom(() => {
            if (newTarget) {
                // Moving an element within a single mutation batch is
                // recognized by Alpine as a "move", so the clone is not
                // re-initialized or torn down: its state is preserved...
                if (target !== newTarget || isParked || ! clone.isConnected) {
                    placeInDom(clone, newTarget, modifiers)
                }

                isParked = false
            } else {
                if (selector && ! hasWarnedAboutMissingTarget) {
                    hasWarnedAboutMissingTarget = true

                    warn(`Cannot find x-teleport element for selector: "${selector}". Waiting for it to appear on the page...`)
                }

                if (clone.parentNode !== teleportParkingLot()) {
                    teleportParkingLot().appendChild(clone)
                }

                isParked = true
            }

            target = newTarget
        })
    }

    // If the element the clone currently lives in gets removed from the page,
    // the clone would normally be destroyed along with it. Instead, "rescue"
    // it by parking it and waiting for a new target. Its lifecycle is owned
    // by the <template>, not by whatever element is hosting it...
    let armRescue = () => {
        clone._x_teleportRescue = () => {
            target = null

            sync()
        }
    }

    // Watch the document for a matching target appearing (or the current
    // host disappearing) so the clone can be moved accordingly. Note: the
    // clone being removed from a healthy host on its own is left alone,
    // so things like "$refs.foo.remove()" keep working as expected...
    let observer = new MutationObserver(() => {
        if (isParked || (target && ! target.isConnected)) sync()
    })

    mutateDom(() => {
        skipDuringClone(() => {
            if (isDynamic) {
                // Effects run immediately, so this also performs
                // the initial placement of the clone...
                effect(() => evaluateSelector(value => {
                    selector = value

                    sync()
                }))
            } else {
                sync()
            }

            initTree(clone)

            isInitialized = true

            armRescue()

            observer.observe(document, { childList: true, subtree: true })
        })()
    })

    el._x_teleportPutBack = () => {
        sync()
    }

    cleanup(() => {
        released = true

        observer.disconnect()

        // The template itself is being destroyed: disarm the rescue hook so
        // the clone (and the waiting logic) is released along with it...
        delete clone._x_teleportRescue

        mutateDom(() => {
            clone.remove()
            destroyTree(clone)
        })
    })
})

let teleportContainerDuringClone = document.createElement('div')

let parkingLot = null

// A hidden, connected element that temporarily holds teleported clones
// whose target is missing from the page, so they stay alive (initialized,
// reactive, subscriptions intact) until a suitable target appears...
function teleportParkingLot() {
    if (! parkingLot || ! parkingLot.isConnected) {
        parkingLot = document.createElement('div')
        parkingLot.setAttribute('data-teleport-parking-lot', true)
        parkingLot.style.display = 'none'

        document.body.appendChild(parkingLot)
    }

    return parkingLot
}
