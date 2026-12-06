// Asynchronous ko.computed support.
//
// An async computed is still a normal ko.computed (subscribable, readable by
// bindings such as "text"), but its read function is an async evaluator:
//
//     ko.computed({
//         async: true,
//         initialValue: 0,
//         read: async function (read, signal) { ... }
//     })
//
// All dependencies of the evaluator must be obtained through the supplied
// read(dep) function.  Plain observables and synchronous computeds resolve to
// their current value; asynchronous computeds resolve to the value committed
// by their current evaluation round (or reject with that round's error).
// read() registers the real dependency both before and after any await,
// independently of the synchronous dependency-detection stack, so separate
// forms can never collect each other's dependencies.
//
// Every evaluation runs as an isolated "round" with its own dependency set and
// AbortSignal.  As soon as any read dependency changes, the round is aborted
// and a fresh round takes over; promises belonging to an abandoned round can
// no longer change the computed's state.

(function () {
    var asyncState = ko.utils.createSymbolOrString('_asyncState');
    var roundInvalidatedEvent = 'asyncRoundInvalidated';

    function createAbortError() {
        var error;
        if (typeof DOMException === 'function') {
            try {
                error = new DOMException('The async computed evaluation was aborted.', 'AbortError');
            } catch (e) {
                error = null;
            }
        }
        if (!error) {
            error = new Error('The async computed evaluation was aborted.');
            error.name = 'AbortError';
        }
        return error;
    }

    function makeSafePromise(promise) {
        // The evaluator may ignore the signal and never await a rejected read;
        // make sure such a rejection cannot surface as an unhandled one.
        promise.catch(function () { });
        return promise;
    }

    // Minimal AbortController/AbortSignal, matching the native API closely
    // enough for evaluators that listen for the 'abort' event.
    function createAbortController() {
        var listeners = [];
        var signal = {
            aborted: false,
            reason: undefined,
            onabort: null,
            addEventListener: function (event, handler) {
                if (event === 'abort') {
                    listeners.push(handler);
                }
            },
            removeEventListener: function (event, handler) {
                if (event === 'abort') {
                    var index = ko.utils.arrayIndexOf(listeners, handler);
                    if (index >= 0) {
                        listeners.splice(index, 1);
                    }
                }
            },
            dispatchEvent: function () { return true; }
        };
        var controller = {
            signal: signal,
            abort: function (reason) {
                if (signal.aborted) {
                    return;
                }
                signal.aborted = true;
                signal.reason = reason || createAbortError();
                var handlers = listeners.slice(0);
                listeners = [];
                for (var i = 0; i < handlers.length; i++) {
                    try {
                        handlers[i]({ type: 'abort', target: signal });
                    } catch (e) {
                        ko.utils.deferError(e);
                    }
                }
                if (typeof signal.onabort === 'function') {
                    try {
                        signal.onabort({ type: 'abort', target: signal });
                    } catch (e) {
                        ko.utils.deferError(e);
                    }
                }
            }
        };
        return controller;
    }

    // Resolve a dependency on behalf of a waiting round, registering it as a
    // real dependency of that round even when the call happens after an await.
    function readDependency(round, target) {
        if (!ko.isSubscribable(target)) {
            throw new Error('Only subscribable things can act as dependencies');
        }
        if (round.aborted) {
            // An abandoned evaluator that keeps running and reads again gets
            // an AbortError, without creating any new subscription.
            return makeSafePromise(Promise.reject(round.abortReason));
        }
        var sourceAsyncState = target[asyncState];
        if (sourceAsyncState && sourceAsyncState.disposed) {
            // A disposed source can never start another round or commit again.
            return makeSafePromise(Promise.reject(createAbortError()));
        }
        registerRoundDependency(round, target);

        if (sourceAsyncState) {
            return waitForAsyncTarget(round, sourceAsyncState);
        }
        // Plain observable or synchronous computed: its current value, read
        // without touching the synchronous dependency-detection stack.
        return Promise.resolve(ko.dependencyDetection.ignore(target));
    }

    function registerRoundDependency(round, target) {
        if (round.aborted || round.dependencies.has(target)) {
            return;
        }
        // Async sources announce recomputation through a dedicated event, even
        // when no value has changed or pending was already true; plain sources
        // use the ordinary change event.  Re-reading the same source within a
        // round keeps a single subscription.
        var event = target[asyncState] ? roundInvalidatedEvent : 'change';
        var subscription = target.subscribe(round.onDependencyChanged, round, event);
        round.dependencies.set(target, {
            target: target,
            order: round.dependenciesCount++,
            subscription: subscription
        });
    }

    // Readers live on the source's async state and survive round replacement,
    // so a downstream read issued while the source is briefly between rounds
    // is adopted by its next round instead of seeing the old displayed value
    // or a spurious abort.
    function waitForAsyncTarget(round, targetAsync) {
        if (round.aborted) {
            return makeSafePromise(Promise.reject(round.abortReason));
        }
        return makeSafePromise(new Promise(function (resolve, reject) {
            var reader = { round: round, resolve: resolve, reject: reject, settled: false };
            targetAsync.readers.push(reader);
            round.readers.push({ reader: reader, targetAsync: targetAsync });

            var snapshot = targetAsync.round;
            if (snapshot && snapshot.settled && !snapshot.aborted) {
                // Source is idle on a live committed round: settle immediately
                // with its latest success, or reject with that round's error.
                settleReader(reader, snapshot);
                pruneReaders(targetAsync);
            }
            // A pending round settles the reader when it commits; an aborted
            // round (source between rounds) is adopted by the next round.
        }));
    }

    function settleReader(reader, snapshot) {
        if (reader.settled || reader.round.aborted) {
            return;
        }
        reader.settled = true;
        if (snapshot.succeeded) {
            reader.resolve(snapshot.value);
        } else {
            reader.reject(snapshot.error);
        }
    }

    function pruneReaders(targetAsync) {
        targetAsync.readers = targetAsync.readers.filter(function (reader) {
            return !reader.settled && !reader.round.aborted;
        });
    }

    function settleAllReaders(targetAsync, snapshot) {
        var readers = targetAsync.readers;
        for (var i = 0; i < readers.length; i++) {
            settleReader(readers[i], snapshot);
        }
        pruneReaders(targetAsync);
    }

    var asyncComputedOverrides = {
        evaluatePossiblyAsync: function () {
            var async = this[asyncState];
            if (async && !async.disposed) {
                scheduleEvaluation(this);
            }
        },

        evaluateImmediate: function () {
            // Async computeds never evaluate synchronously.  Keep the
            // disposeWhenNodeIsRemoved/disposeWhen lifecycle checks from the
            // shared path, then schedule a round.
            var state = this[computedState];
            if (state.isBeingEvaluated || state.isDisposed) {
                return;
            }
            var disposeWhen = state.disposeWhen;
            if ((state.disposeWhenNodeIsRemoved &&
                    !ko.utils.domNodeIsAttachedToDocument(state.disposeWhenNodeIsRemoved)) ||
                    (disposeWhen && disposeWhen())) {
                if (!state.suppressDisposalUntilDisposeWhenReturnsFalse) {
                    this.dispose();
                    return;
                }
            } else {
                state.suppressDisposalUntilDisposeWhenReturnsFalse = false;
            }
            scheduleEvaluation(this);
        },

        peek: function () {
            return this[computedState].latestValue;
        },

        dispose: function () {
            var async = this[asyncState];
            if (async) {
                async.disposed = true;
                async.scheduled = false;
                if (async.round) {
                    abortRound(async.round);
                }
                // Release every downstream wait; no later callback may fire.
                var abortError = createAbortError();
                for (var i = 0; i < async.readers.length; i++) {
                    var reader = async.readers[i];
                    if (!reader.settled && !reader.round.aborted) {
                        reader.settled = true;
                        reader.reject(abortError);
                    }
                }
                async.readers = [];
                async.round = null;
            }
            return computedFn.dispose.call(this);
        },

        getDependenciesCount: function () {
            var async = this[asyncState];
            if (async && async.round) {
                return async.round.dependenciesCount;
            }
            return this[computedState].dependenciesCount;
        },

        getDependencies: function () {
            var async = this[asyncState];
            var result = [];
            if (async && async.round) {
                async.round.dependencies.forEach(function (entry) {
                    result[entry.order] = entry.target;
                });
            }
            return result;
        }
    };

    function scheduleEvaluation(computedObservable) {
        var async = computedObservable[asyncState];
        if (async.disposed || async.scheduled || (async.round && !async.round.settled && !async.round.aborted)) {
            // Coalesce inputs while a round has not started, but never borrow
            // the signal or dependencies of a running round.
            return;
        }
        async.scheduled = true;
        // The evaluator starts in a microtask after the constructor returns.
        Promise.resolve().then(function () {
            async.scheduled = false;
            if (!async.disposed) {
                startRound(computedObservable);
            }
        });
    }

    function startRound(computedObservable) {
        var state = computedObservable[computedState];
        var async = computedObservable[asyncState];
        if (async.disposed) {
            return;
        }
        // Honor the same lifecycle predicates as the synchronous computed.
        var disposeWhen = state.disposeWhen;
        if ((state.disposeWhenNodeIsRemoved &&
                !ko.utils.domNodeIsAttachedToDocument(state.disposeWhenNodeIsRemoved)) ||
                (disposeWhen && disposeWhen())) {
            if (!state.suppressDisposalUntilDisposeWhenReturnsFalse) {
                computedObservable.dispose();
                return;
            }
        } else {
            state.suppressDisposalUntilDisposeWhenReturnsFalse = false;
        }
        if (async.round) {
            // A new round re-collects dependencies from scratch; the old
            // round's subscriptions are withdrawn.
            disposeRoundSubscriptions(async.round);
        }

        var controller = createAbortController();
        var round = {
            computed: computedObservable,
            controller: controller,
            signal: controller.signal,
            aborted: false,
            abortReason: null,
            settled: false,
            succeeded: false,
            value: undefined,
            error: undefined,
            dependencies: new Map(),
            dependenciesCount: 0,
            readers: [],
            onDependencyChanged: function () { invalidateRound(computedObservable, round); }
        };
        async.round = round;
        state.dependencyTracking = {};
        state.dependenciesCount = 0;
        state.isStale = state.isDirty = true;

        async.pendingObservable(true);
        async.errorObservable(null);

        var readFunction = state.readFunction;
        var target = state.evaluatorFunctionTarget;
        var evaluatorPromise;
        try {
            evaluatorPromise = readFunction.call(target,
                function (dep) { return readDependency(round, dep); },
                controller.signal);
        } catch (error) {
            evaluatorPromise = Promise.reject(error);
        }
        if (!evaluatorPromise || typeof evaluatorPromise.then !== 'function') {
            evaluatorPromise = Promise.resolve(evaluatorPromise);
        }
        // Settlement handlers are attached up front, so a rejected evaluator
        // can never produce an unhandled rejection.
        evaluatorPromise.then(
            function (value) { commitRoundSuccess(round, value); },
            function (error) { commitRoundFailure(round, error); }
        );
    }

    function invalidateRound(computedObservable, round) {
        var async = computedObservable[asyncState];
        if (!async || async.disposed || round.aborted || async.round !== round) {
            return;
        }
        // Tell downstream async computeds immediately that this source is
        // recomputing, even before a new value (or pending state) exists and
        // even if the eventual value is equal to the old one.
        computedObservable.notifySubscribers(round, roundInvalidatedEvent);
        abortRound(round);
        // Enter the recomputing state at once; the replacement evaluator
        // itself starts in a microtask.
        async.pendingObservable(true);
        async.errorObservable(null);
        // Replace the round in a microtask, after the originating write's
        // whole notification cycle has finished, so cascading invalidations
        // all complete before replacement rounds read each other.
        scheduleEvaluation(computedObservable);
    }

    function abortRound(round) {
        if (round.aborted) {
            return;
        }
        round.aborted = true;
        round.abortReason = createAbortError();
        round.controller.abort(round.abortReason);
        disposeRoundSubscriptions(round);

        // Reject every read this round is still waiting on, and detach the
        // reader entries from their sources so a later commit cannot revive
        // them.  Entries belonging to other rounds are untouched.
        var reason = round.abortReason;
        for (var i = 0; i < round.readers.length; i++) {
            var item = round.readers[i];
            var reader = item.reader;
            if (!reader.settled) {
                reader.settled = true;
                reader.reject(reason);
            }
            ko.utils.arrayRemoveItem(item.targetAsync.readers, reader);
        }
        round.readers = [];
    }

    function disposeRoundSubscriptions(round) {
        round.dependencies.forEach(function (entry) {
            entry.subscription.dispose();
        });
    }

    function commitRoundSuccess(round, value) {
        if (round.aborted) {
            return;     // An abandoned evaluator cannot change current state.
        }
        var computedObservable = round.computed;
        var state = computedObservable[computedState];
        var async = computedObservable[asyncState];
        if (async.disposed || async.round !== round) {
            return;
        }

        round.settled = true;
        round.succeeded = true;
        round.value = value;
        settleAllReaders(async, round);
        round.readers = [];

        var previousValue = state.latestValue;
        // Clear status first, then notify only per the equality rules.
        async.pendingObservable(false);
        async.errorObservable(null);

        state.isStale = state.isDirty = false;
        state.dependenciesCount = round.dependenciesCount;
        mirrorDependenciesInState(round, state);

        if (computedObservable.isDifferent(previousValue, value)) {
            computedObservable.notifySubscribers(previousValue, 'beforeChange');
            state.latestValue = value;
            if (DEBUG) {
                computedObservable._latestValue = value;
            }
            computedObservable.notifySubscribers(value, 'spectate');
            computedObservable.notifySubscribers(value);
            if (computedObservable._recordUpdate) {
                computedObservable._recordUpdate();
            }
        } else {
            // A committed round still moves the version, so downstream
            // hasChanged() checks notice it even with equal values.
            computedObservable.updateVersion();
        }
    }

    function commitRoundFailure(round, error) {
        if (round.aborted) {
            return;
        }
        var computedObservable = round.computed;
        var state = computedObservable[computedState];
        var async = computedObservable[asyncState];
        if (async.disposed || async.round !== round) {
            return;
        }

        round.settled = true;
        round.succeeded = false;
        round.error = error;
        settleAllReaders(async, round);
        round.readers = [];

        // Keep the last successfully committed value and all dependency
        // subscriptions; a later source change can recompute and recover.
        state.isStale = state.isDirty = false;
        state.dependenciesCount = round.dependenciesCount;
        mirrorDependenciesInState(round, state);
        async.pendingObservable(false);
        async.errorObservable(error);
        computedObservable.updateVersion();
    }

    // The standard computed state/dispose path walks state.dependencyTracking.
    // Keep it pointing at the live round entries (with dispose functions)
    // without exposing the internal status observables as business deps.
    function mirrorDependenciesInState(round, state) {
        var tracking = state.dependencyTracking = {};
        var index = 0;
        round.dependencies.forEach(function (entry) {
            tracking['dep' + (index++)] = {
                _target: entry.target,
                _order: entry.order,
                dispose: function () { entry.subscription.dispose(); }
            };
        });
    }

    asyncComputedOverrides._asyncInitialize = function (options) {
        var computedObservable = this;
        var state = computedObservable[computedState];
        var pendingObservable = ko.observable(true);
        var errorObservable = ko.observable(null);
        computedObservable[asyncState] = {
            disposed: false,
            scheduled: false,
            round: null,
            readers: [],
            pendingObservable: pendingObservable,
            errorObservable: errorObservable
        };

        state.latestValue = options['initialValue'];
        if (DEBUG) {
            computedObservable._latestValue = state.latestValue;
        }

        // Read-only status accessors.  Their backing observables are internal
        // and are never reported as business dependencies.
        computedObservable.pending = function () { return pendingObservable(); };
        computedObservable.error = function () { return errorObservable(); };

        ko.utils.extend(computedObservable, asyncComputedOverrides);
        scheduleEvaluation(computedObservable);
    };

    ko._asyncComputed = {
        stateKey: asyncState,
        invalidatedEvent: roundInvalidatedEvent,
        overrides: asyncComputedOverrides
    };
})();
