import { skipDuringClone } from "../clone"
import { directive } from "../directives"
import { evaluateLater } from "../evaluator"
import { initTree, destroyTree } from "../lifecycle"
import { mutateDom } from "../mutation"
import { addScopeToNode } from "../scope"
import { warn } from "../utils/warn"

directive('teleport', (el, { modifiers, expression }, { effect, cleanup }) => {
    if (el.tagName.toLowerCase() !== 'template') warn('x-teleport can only be used on a <template> tag', el)

    let isDynamic = modifiers.includes('target')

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

    // While a dynamic target is missing from the document, the live clone is
    // parked in this detached element instead of being destroyed, so all of
    // its state (input values, local x-data, reactive subscriptions) survives.
    let hostWatcher = null
    let destroyed = false

    cleanup(() => {
        destroyed = true

        hostWatcher?.disconnect()

        // Let destroyTree() know this clone really is being torn down now, so
        // it no longer protects it as a live teleported clone.
        el._x_teleportDestroying = true

        mutateDom(() => {
            clone.remove()
            destroyTree(clone)
        })
    })

    if (isDynamic) {
        let holding = document.createElement('div')
        let currentTarget = null
        let lastSelector = null
        let lastMissingSelector = null

        let evaluate = evaluateLater(el, expression)

        let moveClone = (target) => {
            mutateDom(() => {
                // Moving an already initialised node shows up in the mutation
                // observer as both a removal and an addition and is ignored
                // there, so the clone keeps its markers, bindings and effects.
                placeInDom(clone, target, modifiers)
            })
        }

        let parkClone = () => {
            if (clone.parentElement !== holding) {
                mutateDom(() => holding.appendChild(clone))
            }
        }

        let resolveTarget = (selector) => {
            let target = skipDuringClone(() => {
                return document.querySelector(selector)
            }, () => {
                return teleportContainerDuringClone
            })()

            if (target) {
                lastMissingSelector = null
            } else if (selector !== lastMissingSelector) {
                // Warn once per distinct missing selector instead of spamming
                // on every reactive re-evaluation.
                warn(`Cannot find x-teleport element for selector: "${selector}"`)

                lastMissingSelector = selector
            }

            return target
        }

        let syncTarget = (selector) => {
            lastSelector = selector

            if (typeof selector !== 'string' || selector === '') {
                // No usable selector yet: park the clone without warning.
                parkClone()

                currentTarget = null

                return
            }

            let target = resolveTarget(selector)

            if (! target) {
                // Host isn't in the document right now: park the clone and wait
                // for a later reactive change (or the host coming back).
                parkClone()

                currentTarget = null

                return
            }

            if (target === currentTarget && clone.isConnected) return

            moveClone(target)

            currentTarget = target
        }

        // The expression is evaluated like any other Alpine expression and is
        // re-run whenever its reactive dependencies change. The single clone is
        // moved between hosts instead of being recreated. Its first run is
        // synchronous, so it lands in its target before being initialised.
        skipDuringClone(() => {
            effect(() => evaluate(selector => syncTarget(selector)))
        })()

        // The clone is initialised exactly once. From here on it is only moved,
        // so relocating never re-runs x-init, bindings or cleanups.
        mutateDom(() => {
            skipDuringClone(() => initTree(clone))()
        })

        // External code can remove the current host without any reactive
        // dependency changing. This observer keeps the clone parked in that
        // case and reconciles it again when a host reappears, instead of
        // letting the panel be destroyed or stranded outside the document.
        hostWatcher = new MutationObserver(() => {
            if (destroyed) return

            if (! clone.isConnected) parkClone()

            // A host matching the latest selector may have (re)appeared.
            if (lastSelector) syncTarget(lastSelector)
        })

        skipDuringClone(() => {
            hostWatcher.observe(document, { subtree: true, childList: true })
        })()

        el._x_teleportPutBack = () => {
            let selector

            evaluate(value => selector = value)

            if (typeof selector !== 'string' || selector === '') return

            let target = resolveTarget(selector)

            if (target) moveClone(target)
        }
    } else {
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
    }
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
