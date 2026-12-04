var ARENA_ROLE_DRAG = 'drag';
var ARENA_ROLE_TRANSFORM = 'transform';

var ARENA_STATE_ACTIVE = 'active';
var ARENA_STATE_DONE = 'done';
var ARENA_STATE_CANCELLED = 'cancelled';

var ARENA_LOST_EVENT = 'lostpointercapture';

/**
 * PointerArena
 * Coordinates pointer ownership between several Managers that share one arena.
 * A Manager joins an arena with `{pointerArena: arena, pointerRole: 'drag'|'transform'}`
 * and is then routed through the arena instead of handling pointer events on its own.
 * Managers without these options are completely unaffected, and separate arenas
 * never contend with each other for contact points.
 *
 * Ownership rules inside one arena:
 * - the first finger selects the nearest `drag` manager found by walking from the
 *   pointerdown target outwards; parents that receive the same bubbling event stay silent.
 * - when a second finger joins and both start targets share a `transform` manager
 *   ancestor, the whole contact group migrates to the deepest one, even if the
 *   previous owner already emitted panstart.
 * - further fingers are only tracked until they lift.
 * @constructor
 */
function PointerArena() {
    this.managers = [];
    this.group = null;
    this.lastEvent = null;
}

PointerArena.prototype = {
    constructor: PointerArena,

    /**
     * register a manager, called by the PointerEventInput of arena managers
     * @param {Manager} manager
     */
    addManager: function(manager) {
        if (inArray(this.managers, manager) < 0) {
            this.managers.push(manager);
        }
    },

    /**
     * unregister a manager. destroying the current owner cancels the whole group once.
     * @param {Manager} manager
     */
    removeManager: function(manager) {
        var index = inArray(this.managers, manager);
        if (index > -1) {
            this.managers.splice(index, 1);
        }
        var group = this.group;
        if (group && group.owner === manager) {
            releaseGroupCaptures(group, manager.element);
            group.owner = null;
            this.cancelGroup(group);
        }
    },

    /**
     * entry point for the PointerEventInput of every manager in this arena
     * @param {Manager} manager the manager whose dom listener delivered the event
     * @param {Object} ev
     */
    handlePointerEvent: function(manager, ev) {
        var eventTypeNormalized = ev.type.toLowerCase().replace('ms', '');

        if (eventTypeNormalized === ARENA_LOST_EVENT) {
            this.handleLostCapture(manager, ev);
            return;
        }

        var eventType = POINTER_INPUT_MAP[eventTypeNormalized];
        if (!eventType) {
            return;
        }

        // the same bubbling event is offered by every arena manager in the
        // propagation path; only the first delivery is processed, so a parent
        // never recognizes input that a child already claimed.
        if (ev === this.lastEvent) {
            return;
        }
        this.lastEvent = ev;

        var pointerType = IE10_POINTER_TYPE_ENUM[ev.pointerType] || ev.pointerType;
        var group = this.group;

        if (eventType & INPUT_START) {
            if (ev.button !== 0 && pointerType !== INPUT_TYPE_TOUCH) {
                return;
            }
            if (!group) {
                this.startGroup(ev);
            } else {
                this.joinGroup(group, ev);
            }
            return;
        }

        if (!group) {
            return;
        }

        var pointer = findArenaPointer(group, ev.pointerId);
        if (!pointer) {
            return;
        }

        if (eventType & INPUT_MOVE && pointerType === INPUT_TYPE_MOUSE && ev.buttons === 0) {
            eventType = INPUT_END;
        }

        if (eventType & INPUT_MOVE) {
            pointer.event = ev;
            if (pointer.participating) {
                updateArenaStore(group, ev);
                if (group.state === ARENA_STATE_ACTIVE && group.owner) {
                    this.dispatch(group, group.owner, INPUT_MOVE, ev);
                }
            }
            return;
        }

        // INPUT_END or INPUT_CANCEL
        if ((eventType & INPUT_CANCEL) && pointer.participating && group.state === ARENA_STATE_ACTIVE) {
            // pointercancel of a participating pointer cancels the whole group once
            this.cancelGroup(group, ev);
            this.removePointer(group, ev.pointerId);
            return;
        }

        if (pointer.participating && group.owner && group.state === ARENA_STATE_ACTIVE) {
            updateArenaStore(group, ev);
            var pointers = group.store.slice();
            removeFromArenaStore(group, ev.pointerId);
            pointer.participating = false;
            pointer.captured = false; // the browser releases capture automatically on pointerup
            this.dispatch(group, group.owner, eventType, ev, pointers);
            if (group.state === ARENA_STATE_ACTIVE) {
                if (group.transform) {
                    // one of the two transform fingers lifted: the transform ends and
                    // the remaining finger is not allowed to turn into a new drag.
                    this.endTransform(group);
                } else if (!countParticipating(group)) {
                    group.owner = null;
                    group.state = ARENA_STATE_DONE;
                }
            }
        }
        this.removePointer(group, ev.pointerId);
    },

    /**
     * a lostpointercapture notification reached one of the arena managers.
     * only a loss reported by the current owner element itself for a pointer it
     * still holds is real; stale notifications (our own release during migration,
     * a delayed lost on the old element, automatic release after pointerup)
     * must not cancel the current owner.
     * @param {Manager} manager
     * @param {Object} ev
     */
    handleLostCapture: function(manager, ev) {
        var group = this.group;
        if (!group || group.state !== ARENA_STATE_ACTIVE || group.owner !== manager) {
            return; // stale notification, not aimed at the current owner
        }
        if (ev.target !== manager.element) {
            return; // a lost that bubbled through from the previous owner's element
        }
        var pointer = findArenaPointer(group, ev.pointerId);
        if (!pointer || !pointer.participating || !pointer.captured) {
            return; // automatic release after pointerup, or nothing was captured
        }
        // the current holder truly lost a participating pointer
        pointer.captured = false;
        this.cancelGroup(group, ev);
    },

    /**
     * start a new contact group from the first pointerdown
     * @param {Object} ev
     */
    startGroup: function(ev) {
        var group = {
            pointers: [makeArenaPointer(ev, true)],
            owner: null,
            state: ARENA_STATE_ACTIVE,
            transform: false,
            store: []
        };
        this.group = group;
        group.store.push(ev);

        var owner = this.findDragManager(ev.target);
        if (!owner) {
            return; // tracked until a second finger selects a transform manager
        }
        group.owner = owner;
        try {
            group.pointers[0].captured = capturePointer(owner.element, ev.pointerId);
        } catch (err) {
            // a host that throws on capture cancels the group; it is not
            // treated as a host without capture support.
            this.cancelGroup(group, ev);
            return;
        }
        this.dispatch(group, owner, INPUT_START, ev);
    },

    /**
     * an additional finger went down inside an existing group
     * @param {Object} group
     * @param {Object} ev
     */
    joinGroup: function(group, ev) {
        if (findArenaPointer(group, ev.pointerId)) {
            return;
        }
        var transformer = null;
        if (group.state === ARENA_STATE_ACTIVE && !group.transform && countParticipating(group) === 1) {
            transformer = this.findTransformManager(firstParticipatingTarget(group), ev.target);
        }
        var pointer = makeArenaPointer(ev, !!transformer);
        group.pointers.push(pointer);
        if (transformer) {
            this.migrate(group, transformer, ev);
        }
        // without a common transform ancestor the extra finger is only tracked
        // until it lifts; the current owner is not changed.
    },

    /**
     * migrate the whole contact group to a transform manager. the previous owner's
     * started recognizers are cancelled once; the new owner builds its center, delta,
     * scale and rotation baseline from the current pointer positions.
     * @param {Object} group
     * @param {Manager} newOwner
     * @param {Object} ev the joining pointerdown event
     */
    migrate: function(group, newOwner, ev) {
        var oldOwner = group.owner;

        // switch ownership before touching capture, so lostpointercapture
        // notifications aimed at the old element are recognized as stale.
        group.owner = newOwner;

        // cancel the recognizers that already started on the previous owner;
        // recognizers that never started stay quiet.
        if (oldOwner && oldOwner.element && group.store.length) {
            this.dispatch(group, oldOwner, INPUT_CANCEL, group.store[0]);
        }

        // cancel callbacks are allowed to destroy managers; never notify a
        // destroyed object and never hand the group to a parent afterwards.
        if (group.state !== ARENA_STATE_ACTIVE || group.owner !== newOwner ||
                !newOwner.element || inArray(this.managers, newOwner) < 0) {
            this.cancelGroup(group, ev);
            return;
        }

        releaseGroupCaptures(group, oldOwner && oldOwner.element);

        try {
            each(group.pointers, function(pointer) {
                if (pointer.participating) {
                    pointer.captured = capturePointer(newOwner.element, pointer.id);
                }
            });
        } catch (err) {
            this.cancelGroup(group, ev);
            return;
        }

        // seed the new owner with a fresh session so its first input has
        // scale 1 and rotation 0 at the current pointer positions.
        group.transform = true;
        group.store = [];
        newOwner.session = {};
        var seeds = [];
        each(group.pointers, function(pointer) {
            if (pointer.participating) {
                seeds.push(pointer.event);
            }
        });
        for (var i = 0; i < seeds.length; i++) {
            group.store.push(seeds[i]);
            this.dispatch(group, newOwner, INPUT_START, seeds[i]);
        }
    },

    /**
     * the transform ended because one of the two fingers lifted. the remaining
     * fingers are only tracked; a new owner can only be selected once the whole
     * group has lifted.
     * @param {Object} group
     */
    endTransform: function(group) {
        group.transform = false;
        group.state = ARENA_STATE_DONE;
        var owner = group.owner;
        group.owner = null;
        releaseGroupCaptures(group, owner && owner.element);
        each(group.pointers, function(pointer) {
            pointer.participating = false;
        });
        group.store = [];
    },

    /**
     * cancel the whole group once: started recognizers on the current owner receive
     * a single cancel, captures are released, and pointers that are still down stay
     * isolated until the group has drained.
     * @param {Object} group
     * @param {Object} [ev]
     */
    cancelGroup: function(group, ev) {
        if (group.state === ARENA_STATE_CANCELLED) {
            return;
        }
        group.state = ARENA_STATE_CANCELLED;
        group.transform = false;
        var owner = group.owner;
        group.owner = null;
        if (owner && owner.element && group.store.length) {
            this.dispatch(group, owner, INPUT_CANCEL, ev || group.store[0]);
        }
        // the cancel callback may have destroyed the owner; only release
        // captures when the element is still there.
        releaseGroupCaptures(group, owner && owner.element);
        each(group.pointers, function(pointer) {
            pointer.participating = false;
        });
        group.store = [];
    },

    /**
     * feed an input event into the owning manager, through the regular inputHandler
     * @param {Object} group
     * @param {Manager} manager
     * @param {Number} eventType
     * @param {Object} ev
     * @param {Array} [pointers] snapshot, defaults to the current store
     */
    dispatch: function(group, manager, eventType, ev, pointers) {
        if (!manager || !manager.element || !manager.input) {
            return;
        }
        var input = manager.input;
        input.store = group.store;
        input.callback(manager, eventType, {
            pointers: pointers || group.store.slice(),
            changedPointers: [ev],
            pointerType: IE10_POINTER_TYPE_ENUM[ev.pointerType] || ev.pointerType,
            srcEvent: ev
        });
    },

    /**
     * find the nearest drag manager by walking from the target outwards
     * @param {HTMLElement} target
     * @returns {Manager|Null}
     */
    findDragManager: function(target) {
        var node = target;
        while (node) {
            for (var i = 0; i < this.managers.length; i++) {
                var manager = this.managers[i];
                if (manager.element === node && manager.options.pointerRole === ARENA_ROLE_DRAG) {
                    return manager;
                }
            }
            node = node.parentNode;
        }
        return null;
    },

    /**
     * find the deepest transform manager whose element contains both start targets
     * @param {HTMLElement} targetA
     * @param {HTMLElement} targetB
     * @returns {Manager|Null}
     */
    findTransformManager: function(targetA, targetB) {
        var found = null;
        var foundDepth = -1;
        each(this.managers, function(manager) {
            var element = manager.element;
            if (!element || manager.options.pointerRole !== ARENA_ROLE_TRANSFORM) {
                return;
            }
            if (!hasParent(targetA, element) || !hasParent(targetB, element)) {
                return;
            }
            var depth = 0;
            for (var node = element; node; node = node.parentNode) {
                depth++;
            }
            if (depth > foundDepth) {
                found = manager;
                foundDepth = depth;
            }
        });
        return found;
    },

    /**
     * stop tracking a pointer; the group ends when it has drained completely
     * @param {Object} group
     * @param {Number} pointerId
     */
    removePointer: function(group, pointerId) {
        for (var i = 0; i < group.pointers.length; i++) {
            if (group.pointers[i].id === pointerId) {
                group.pointers.splice(i, 1);
                break;
            }
        }
        if (!group.pointers.length && this.group === group) {
            this.group = null;
        }
    }
};

/**
 * @param {Object} ev
 * @param {Boolean} participating
 * @returns {Object} tracked pointer record
 */
function makeArenaPointer(ev, participating) {
    return {
        id: ev.pointerId,
        target: ev.target,
        event: ev,
        participating: participating,
        captured: false
    };
}

/**
 * @param {Object} group
 * @param {Number} pointerId
 * @returns {Object|Null}
 */
function findArenaPointer(group, pointerId) {
    for (var i = 0; i < group.pointers.length; i++) {
        if (group.pointers[i].id === pointerId) {
            return group.pointers[i];
        }
    }
    return null;
}

/**
 * @param {Object} group
 * @returns {Number} amount of pointers that take part in the current gesture
 */
function countParticipating(group) {
    var count = 0;
    each(group.pointers, function(pointer) {
        if (pointer.participating) {
            count++;
        }
    });
    return count;
}

/**
 * @param {Object} group
 * @returns {HTMLElement|Null}
 */
function firstParticipatingTarget(group) {
    for (var i = 0; i < group.pointers.length; i++) {
        if (group.pointers[i].participating) {
            return group.pointers[i].target;
        }
    }
    return null;
}

/**
 * keep the last event of a participating pointer in the owner store
 * @param {Object} group
 * @param {Object} ev
 */
function updateArenaStore(group, ev) {
    for (var i = 0; i < group.store.length; i++) {
        if (group.store[i].pointerId === ev.pointerId) {
            group.store[i] = ev;
            return;
        }
    }
}

/**
 * @param {Object} group
 * @param {Number} pointerId
 */
function removeFromArenaStore(group, pointerId) {
    for (var i = 0; i < group.store.length; i++) {
        if (group.store[i].pointerId === pointerId) {
            group.store.splice(i, 1);
            return;
        }
    }
}

/**
 * capture a pointer on the owner element. hosts without the capture API keep
 * using the regular window listeners; a host that has the API but throws is
 * not treated as unsupported, the exception propagates to the caller.
 * @param {HTMLElement} element
 * @param {Number} pointerId
 * @returns {Boolean} true when capture was actually requested
 */
function capturePointer(element, pointerId) {
    if (element && typeof element.setPointerCapture === 'function') {
        element.setPointerCapture(pointerId);
        return true;
    }
    return false;
}

/**
 * @param {HTMLElement} element
 * @param {Number} pointerId
 */
function releasePointer(element, pointerId) {
    if (element && typeof element.releasePointerCapture === 'function') {
        try {
            element.releasePointerCapture(pointerId);
        } catch (err) {
            // the browser may throw when the pointer is no longer captured
        }
    }
}

/**
 * release every capture the group still holds on the given element
 * @param {Object} group
 * @param {HTMLElement} element
 */
function releaseGroupCaptures(group, element) {
    each(group.pointers, function(pointer) {
        if (pointer.captured) {
            pointer.captured = false;
            releasePointer(element, pointer.id);
        }
    });
}
