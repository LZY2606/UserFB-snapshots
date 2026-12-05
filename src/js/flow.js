        /**
         * AlertifyJS flow wizard engine.
         *
         * alertify.flow({ start, steps }) -> { done, back(), cancel(reason) }
         *
         * The engine is built on top of the existing dialog registration, button
         * dispatcher and close path: a single 'flowStep' dialog is registered through
         * alertify.dialog(...) and every input channel (OK / Back / Cancel buttons,
         * the window close box, the dimmer, Escape and alertify.closeAll) funnels
         * through the controller entry below. Ordinary prompt/confirm/alert dialogs
         * are untouched.
         */
        (function () {
            'use strict';

            // At most one flow per document (this closure is re-created per window).
            var activeFlow = null;

            function isPlainObject(value) {
                return value !== null && typeof value === 'object' && !Array.isArray(value);
            }

            /**
             * Minimal AbortSignal-like object handed to prepare(context).
             */
            function createSignal() {
                var listeners = [];
                var signal = {
                    aborted: false,
                    reason: undefined,
                    addEventListener: function (type, fn) {
                        if (type === 'abort' && typeof fn === 'function') {
                            listeners.push(fn);
                        }
                    },
                    removeEventListener: function (type, fn) {
                        var index = listeners.indexOf(fn);
                        if (index > -1) {
                            listeners.splice(index, 1);
                        }
                    },
                    abort: function (reason) {
                        if (signal.aborted) {
                            return;
                        }
                        signal.aborted = true;
                        signal.reason = reason;
                        var current = listeners.slice();
                        for (var i = 0; i < current.length; i += 1) {
                            try {
                                current[i].call(signal, { type: 'abort', target: signal });
                            } catch (e) { /* listener errors must not break teardown */ }
                        }
                    }
                };
                return signal;
            }

            /**
             * Validates the flow configuration synchronously. Any problem throws
             * before prepare is called or a dialog is initialized/shown.
             */
            function validateConfig(config) {
                if (!isPlainObject(config)) {
                    throw new Error('alertify.flow: config must be an object {start, steps}');
                }
                var start = config.start;
                var steps = config.steps;
                if (typeof start !== 'string' || start === '') {
                    throw new Error('alertify.flow: start must be a non-empty step id string');
                }
                if (!isPlainObject(steps)) {
                    throw new Error('alertify.flow: steps must be an object keyed by unique step id');
                }
                var ids = Object.keys(steps);
                if (ids.length === 0) {
                    throw new Error('alertify.flow: steps must contain at least one step');
                }
                if (!Object.prototype.hasOwnProperty.call(steps, start)) {
                    throw new Error('alertify.flow: start step "' + start + '" is not defined in steps');
                }
                for (var i = 0; i < ids.length; i += 1) {
                    var id = ids[i];
                    var step = steps[id];
                    if (!isPlainObject(step)) {
                        throw new Error('alertify.flow: step "' + id + '" must be an object');
                    }
                    if (step.kind !== 'prompt' && step.kind !== 'confirm') {
                        throw new Error('alertify.flow: step "' + id + '" has invalid kind "' +
                            step.kind + '": expected "prompt" or "confirm"');
                    }
                    if (typeof step.title !== 'string') {
                        throw new Error('alertify.flow: step "' + id + '" title must be a string');
                    }
                    if (typeof step.message !== 'string') {
                        throw new Error('alertify.flow: step "' + id + '" message must be a string');
                    }
                    if (typeof step.next !== 'function') {
                        throw new Error('alertify.flow: step "' + id + '" next must be a function');
                    }
                    if (step.prepare !== undefined && typeof step.prepare !== 'function') {
                        throw new Error('alertify.flow: step "' + id + '" prepare must be a function when provided');
                    }
                }
            }

            /**
             * One live step on the resource path. Resources (the value returned by
             * prepare and its optional cleanup) follow the committed path and are
             * released in reverse entry order. Drafts are cached separately and may
             * survive a rollback, but resources never do.
             */
            function createNode(id, step, draft) {
                return {
                    id: id,
                    step: step,
                    draft: draft,
                    signal: createSignal(),
                    resource: undefined,
                    readyPromise: null,
                    releasePromise: null,
                    cleanupCalled: false,
                    cleanupError: null
                };
            }

            function FlowController(config, dialog) {
                this.config = config;
                this.steps = config.steps;
                this.startId = config.start;
                this.dlg = dialog;

                // Ordered live resource path; the last node is the current step.
                this.path = [];
                // Committed answers of the valid prefix (the current step is not in here).
                this.answers = {};
                // Input draft cache keyed by step id (input only, never resources).
                this.draftStore = new Map();
                // Last next() id returned by each step (branch memory).
                this.edgeStore = new Map();

                // boot | ready | transition | backing | finishing | cancelling | failed | done
                this.phase = 'boot';
                this.cancelAccepted = false;
                this.cancelReason = null;
                this.settled = false;

                var self = this;
                this.done = new Promise(function (resolve, reject) {
                    self._resolveDone = resolve;
                    self._rejectDone = reject;
                });
            }

            /** Independent snapshot of the currently valid committed answers. */
            FlowController.prototype._snapshotAnswers = function () {
                return Object.assign({}, this.answers);
            };

            /** Builds the prepare(context) argument for a node. */
            FlowController.prototype._context = function (node) {
                return {
                    id: node.id,
                    answers: this._snapshotAnswers(),
                    draft: node.draft,
                    signal: node.signal
                };
            };

            /**
             * Invokes a step's prepare once for this node generation. The returned
             * promise settles when the resource (or the empty resource) is ready.
             */
            FlowController.prototype._invokePrepare = function (node) {
                var ret;
                try {
                    ret = typeof node.step.prepare === 'function'
                        ? node.step.prepare(this._context(node))
                        : undefined;
                } catch (err) {
                    node.prepareError = err;
                    node.readyPromise = Promise.reject(err);
                    node.readyPromise.catch(function () { /* handled by the navigation chain */ });
                    return node.readyPromise;
                }
                var ready = Promise.resolve(ret).then(function (value) {
                    // prepare omitted / returned nothing -> empty resource.
                    node.resource = (value === undefined || value === null) ? {} : value;
                    return node.resource;
                }, function (err) {
                    node.prepareError = err;
                    throw err;
                });
                node.readyPromise = ready;
                return ready;
            };

            /**
             * Releases a single node exactly once: aborts its signal, waits for a
             * pending prepare to settle (a late resource is still cleaned), then runs
             * the resource cleanup at most once. The returned promise never rejects
             * for a pending prepare failure; cleanup failures reject and are kept.
             */
            FlowController.prototype._releaseNode = function (node) {
                if (node.releasePromise) {
                    return node.releasePromise;
                }
                var release = (async function () {
                    try {
                        node.signal.abort('flow-released');
                    } catch (e) { /* ignore */ }
                    if (node.readyPromise) {
                        try {
                            await node.readyPromise;
                        } catch (prepareErr) {
                            // A failed prepare yields no resource; the navigation/cancel
                            // owner reports the business error. Teardown still continues.
                            node.prepareError = node.prepareError || prepareErr;
                        }
                    }
                    var resource = node.resource;
                    if (resource && typeof resource.cleanup === 'function' && !node.cleanupCalled) {
                        node.cleanupCalled = true;
                        var cleanupResult;
                        try {
                            cleanupResult = resource.cleanup();
                        } catch (cleanupErr) {
                            node.cleanupError = cleanupErr;
                            throw cleanupErr;
                        }
                        if (cleanupResult !== undefined && cleanupResult !== null &&
                            typeof cleanupResult.then === 'function') {
                            try {
                                await cleanupResult;
                            } catch (cleanupErr) {
                                node.cleanupError = cleanupErr;
                                throw cleanupErr;
                            }
                        }
                    }
                    node.released = true;
                })();
                node.releasePromise = release;
                return release;
            };

            /** Releases every node on the path in reverse entry order. */
            FlowController.prototype._teardownAll = async function () {
                var nodes = this.path.slice();
                var cleanupErrors = [];
                for (var i = nodes.length - 1; i >= 0; i -= 1) {
                    try {
                        await this._releaseNode(nodes[i]);
                    } catch (err) {
                        cleanupErrors.push(err);
                    }
                }
                this.path = [];
                return cleanupErrors;
            };

            /** Creates a fresh node for an id, restoring any cached input draft. */
            FlowController.prototype._makeNode = function (id) {
                var step = this.steps[id];
                var draft;
                if (step.kind === 'prompt') {
                    if (this.draftStore.has(id)) {
                        draft = this.draftStore.get(id);
                    } else if (step.initial !== undefined && step.initial !== null) {
                        draft = String(step.initial);
                    } else {
                        draft = '';
                    }
                } else {
                    // confirm ignores initial and has no text input.
                    draft = undefined;
                }
                return createNode(id, step, draft);
            };

            /** Configures the shared dialog for the given node while it is hidden. */
            FlowController.prototype._render = function (node) {
                var dlg = this.dlg;
                var step = node.step;
                dlg.set('title', step.title);
                dlg.set('message', step.message);

                var input = dlg.__flowInput;
                if (step.kind === 'prompt') {
                    input.style.display = '';
                    input.value = node.draft === undefined || node.draft === null ? '' : String(node.draft);
                    dlg.__internal.focus.element = input;
                    dlg.__internal.focus.select = true;
                } else {
                    input.style.display = 'none';
                    dlg.__internal.focus.element = 0; // focus the OK button
                    dlg.__internal.focus.select = false;
                }
            };

            /** Closes the shared dialog through the native close path with a marker. */
            FlowController.prototype._closeWithMarker = function (marker) {
                var dlg = this.dlg;
                if (dlg.__internal && dlg.isOpen()) {
                    dlg.__flowCloseMarker = marker;
                    dlg.close();
                }
            };

            /**
             * Awaits a node's prepare, then shows its window. The window is never
             * shown before prepare settles. Cancellation / superseding terminal
             * state prevents a stale window from appearing.
             */
            FlowController.prototype._enter = async function (node) {
                await this._invokePrepare(node);
                if (this.settled || this.cancelAccepted) {
                    this._kickShutdown();
                    return;
                }
                if (this.path[this.path.length - 1] !== node) {
                    return;
                }
                this._render(node);
                this.dlg.show();
                this.phase = 'ready';
            };

            FlowController.prototype.start = function () {
                var node = this._makeNode(this.startId);
                this.path.push(node);
                var self = this;
                this._enter(node).catch(function (err) {
                    self._fail(err);
                });
            };

            /** Current submit value for the active step kind. */
            FlowController.prototype._currentValue = function () {
                var node = this.path[this.path.length - 1];
                if (node && node.step.kind === 'prompt' && this.dlg.__flowInput) {
                    return this.dlg.__flowInput.value;
                }
                return true; // confirm OK always submits true
            };

            /**
             * Single submit entry (OK button). Runs next() with the snapshot that
             * includes this submission, commits the answer and advances / completes.
             */
            FlowController.prototype.onSubmit = function () {
                if (this.settled || this.cancelAccepted || this.phase !== 'ready') {
                    return;
                }
                var self = this;
                this.phase = 'transition';
                // The engine takes over the close decision (callback sets cancel).
                this._closeWithMarker('advance');
                this._submit().catch(function (err) {
                    self._fail(err);
                });
            };

            FlowController.prototype._submit = async function () {
                var node = this.path[this.path.length - 1];
                var value = this._currentValue();

                // Snapshot for next(): previously committed answers plus this answer.
                var snapshot = this._snapshotAnswers();
                snapshot[node.id] = value;

                var nextId;
                try {
                    nextId = node.step.next(value, snapshot);
                } catch (err) {
                    return this._fail(err);
                }

                if (nextId === null) {
                    // Completion: commit the final answer, then release everything.
                    this.answers[node.id] = value;
                    if (node.step.kind === 'prompt') {
                        this.draftStore.set(node.id, String(value));
                    }
                    return this._complete(this._snapshotAnswers());
                }

                if (typeof nextId !== 'string' || !Object.prototype.hasOwnProperty.call(this.steps, nextId)) {
                    return this._fail(new Error(
                        'alertify.flow: next() returned unknown step id "' + String(nextId) + '"'));
                }
                for (var i = 0; i < this.path.length; i += 1) {
                    if (this.path[i].id === nextId) {
                        return this._fail(new Error(
                            'alertify.flow: next() returned step "' + nextId +
                            '" which is already on the current path (loop)'));
                    }
                }

                // Commit current answer and leave its input draft cached.
                this.answers[node.id] = value;
                if (node.step.kind === 'prompt') {
                    this.draftStore.set(node.id, String(value));
                }

                // Branch change: the previously taken edge from this step is abandoned.
                // Discard the whole old successor segment's cached inputs.
                var previousEdge = this.edgeStore.get(node.id);
                this.edgeStore.set(node.id, nextId);
                if (previousEdge !== undefined && previousEdge !== nextId) {
                    var prefixIds = {};
                    this.path.forEach(function (n) { prefixIds[n.id] = true; });
                    this.draftStore.forEach(function (_draft, id) {
                        if (!prefixIds[id]) {
                            this.draftStore.delete(id);
                        }
                    }, this);
                }

                var nextNode = this._makeNode(nextId);
                this.path.push(nextNode);
                await this._enter(nextNode);
            };

            /**
             * Back entry used by the Back button and handle.back().
             * Returns true only for the first valid jump; false at the start, while a
             * jump is in progress, or after termination/cancellation.
             */
            FlowController.prototype.requestBack = function () {
                if (this.settled || this.cancelAccepted) {
                    return false;
                }
                if (this.phase === 'backing' || this.phase === 'transition' ||
                    this.phase === 'finishing' || this.phase === 'cancelling' ||
                    this.phase === 'failed') {
                    return false;
                }
                if (this.phase !== 'ready') {
                    return false;
                }
                if (this.path.length < 2) {
                    return false; // start step has no predecessor
                }

                this.phase = 'backing';
                var self = this;
                // Run the rollback (its synchronous prefix saves drafts and aborts
                // signals) before/alongside closing the current window.
                this._runBack().catch(function (err) {
                    self._fail(err);
                });
                this._closeWithMarker('back');
                return true;
            };

            FlowController.prototype._runBack = async function () {
                var current = this.path[this.path.length - 1];
                var target = this.path[this.path.length - 2];

                // Save the not-yet-submitted input of the leaving (current) step.
                if (current.step.kind === 'prompt' && this.dlg.__flowInput) {
                    current.draft = this.dlg.__flowInput.value;
                    this.draftStore.set(current.id, current.draft);
                }
                delete this.answers[current.id];

                // Returning to the target revokes its committed answer but keeps its
                // draft so the restored window shows the previous input.
                delete this.answers[target.id];
                if (target.step.kind === 'prompt') {
                    var targetDraft = this.draftStore.has(target.id)
                        ? this.draftStore.get(target.id)
                        : target.draft;
                    target.draft = targetDraft;
                    this.draftStore.set(target.id, targetDraft);
                }

                // Revoked resource segment = target + current (from the path's tail).
                var revoked = [target, current];
                revoked.forEach(function (node) {
                    try {
                        node.signal.abort('back');
                    } catch (e) { /* ignore */ }
                });

                // Reverse order: wait for prepare settlement and run cleanup once.
                for (var i = revoked.length - 1; i >= 0; i -= 1) {
                    try {
                        await this._releaseNode(revoked[i]);
                    } catch (cleanupErr) {
                        // Collected via node.cleanupError; finalization aggregates.
                    }
                }

                if (this.cancelAccepted || this.settled) {
                    // A cancel won the race; the cancel shutdown owns finalization and
                    // must not re-prepare the target.
                    this._kickShutdown();
                    return;
                }

                var cleanupFailed = revoked.some(function (node) { return !!node.cleanupError; });
                if (cleanupFailed) {
                    // Cleanup failure stops the back navigation; release the remaining
                    // prefix in reverse and reject with the collected errors.
                    return this._failWithCollectedCleanup();
                }

                // Drop the leaving node; replace the target with a fresh generation so
                // it is prepared again (its old resource was released and is not reused).
                this.path.pop(); // remove current
                var freshTarget = this._makeNode(target.id);
                this.path[this.path.length - 1] = freshTarget;
                this.phase = 'backing';
                await this._enter(freshTarget);
            };

            /**
             * Cancel entry. The window Cancel button, close box, dimmer, Escape and
             * alertify.closeAll all arrive here with reason 'dismissed'. The public
             * cancel(reason) uses the caller-supplied reason.
             */
            FlowController.prototype.requestCancel = function (reason, fromCloseHook) {
                if (this.settled) {
                    return false;
                }
                if (this.cancelAccepted) {
                    return false;
                }
                this.cancelAccepted = true;
                this.cancelReason = (reason === undefined || reason === null || reason === '')
                    ? 'dismissed'
                    : reason;

                // Abort every live signal immediately so pending prepares observe it.
                this.path.forEach(function (node) {
                    try {
                        node.signal.abort('cancel');
                    } catch (e) { /* ignore */ }
                });

                if (!fromCloseHook) {
                    this._closeWithMarker('cancel');
                }
                this._kickShutdown();
                return true;
            };

            /** Native onclosing hook: marker means a flow-initiated close; otherwise
             *  this is closeAll()/direct close() and must route through cancel. */
            FlowController.prototype.onDialogClosing = function (dlg) {
                var marker = dlg.__flowCloseMarker;
                dlg.__flowCloseMarker = null;
                if (marker) {
                    return; // flow engine initiated this close
                }
                this.requestCancel('dismissed', true);
            };

            FlowController.prototype._kickShutdown = function () {
                if (this.shutdownPromise) {
                    return this.shutdownPromise;
                }
                var self = this;
                this.phase = 'cancelling';
                this.shutdownPromise = this._finishCancelled().catch(function (err) {
                    self._fail(err);
                });
                return this.shutdownPromise;
            };

            FlowController.prototype._finishCancelled = async function () {
                if (this.settled) {
                    return;
                }
                this.settled = true;
                this.phase = 'cancelling';
                this._closeWithMarker('cancel');
                var answers = this._snapshotAnswers();
                var cleanupErrors = await this._teardownAll();
                if (cleanupErrors.length > 0) {
                    this._rejectWithErrors(undefined, cleanupErrors);
                    return;
                }
                this._resolveDone({ status: 'cancelled', reason: this.cancelReason, answers: answers });
            };

            FlowController.prototype._complete = async function (answers) {
                if (this.settled) {
                    return;
                }
                this.settled = true;
                this.phase = 'finishing';
                this._closeWithMarker('finish');
                var cleanupErrors = await this._teardownAll();
                if (cleanupErrors.length > 0) {
                    this._rejectWithErrors(undefined, cleanupErrors);
                    return;
                }
                this._resolveDone({ status: 'completed', answers: answers });
            };

            FlowController.prototype._fail = async function (businessError) {
                if (this.settled) {
                    return;
                }
                // If cancellation was accepted first, cancellation outcome wins and
                // its shutdown reports any cleanup errors.
                if (this.cancelAccepted) {
                    this._kickShutdown();
                    return;
                }
                this.settled = true;
                this.phase = 'failed';
                this._closeWithMarker('error');
                var cleanupErrors = await this._teardownAll();
                this._rejectWithErrors(businessError, cleanupErrors);
            };

            /** Back cleanup failed: release the whole remaining path and reject. */
            FlowController.prototype._failWithCollectedCleanup = async function () {
                if (this.settled) {
                    return;
                }
                this.settled = true;
                this.phase = 'failed';
                var cleanupErrors = await this._teardownAll();
                this._rejectWithErrors(undefined, cleanupErrors);
            };

            /**
             * Rejection aggregation: a single error is rejected as-is; multiple errors
             * become an AggregateError with the business error first followed by
             * cleanup errors in the actual reverse cleanup order.
             */
            FlowController.prototype._rejectWithErrors = function (businessError, cleanupErrors) {
                var errors = [];
                if (businessError) {
                    errors.push(businessError);
                }
                for (var i = 0; i < cleanupErrors.length; i += 1) {
                    if (cleanupErrors[i]) {
                        errors.push(cleanupErrors[i]);
                    }
                }
                if (errors.length === 0) {
                    this._resolveDone({ status: 'cancelled', reason: this.cancelReason || 'dismissed', answers: this._snapshotAnswers() });
                    return;
                }
                if (errors.length === 1) {
                    this._rejectDone(errors[0]);
                    return;
                }
                var AggregateErrorCtor = (typeof AggregateError === 'function') ? AggregateError : Error;
                if (AggregateErrorCtor === Error) {
                    var combined = new Error('alertify.flow failed with multiple errors');
                    combined.errors = errors;
                    this._rejectDone(combined);
                } else {
                    this._rejectDone(new AggregateErrorCtor(errors, 'alertify.flow failed'));
                }
            };

            /**
             * Registers the single dialog used by every flow step. It is wired into
             * the existing registration / button dispatch / close machinery; the flow
             * controller drives its callback and onclosing hook.
             */
            alertify.dialog('flowStep', function () {
                var flowInput = document.createElement('INPUT');
                var flowMessage = document.createElement('P');
                return {
                    main: function () {
                        return this;
                    },
                    setup: function () {
                        return {
                            buttons: [
                                {
                                    text: '确定',
                                    key: keys.ENTER,
                                    className: alertify.defaults.theme.ok
                                },
                                {
                                    text: '上一步',
                                    key: null,
                                    className: 'ajs-flow-back'
                                },
                                {
                                    text: '取消',
                                    key: keys.ESC,
                                    invokeOnClose: true,
                                    className: alertify.defaults.theme.cancel
                                }
                            ],
                            focus: {
                                element: flowInput,
                                select: true
                            },
                            options: {
                                maximizable: false,
                                resizable: false,
                                pinnable: false
                            }
                        };
                    },
                    build: function () {
                        flowInput.className = alertify.defaults.theme.input;
                        flowInput.setAttribute('type', 'text');
                        flowMessage.className = 'ajs-flow-message';
                        this.elements.content.appendChild(flowMessage);
                        this.elements.content.appendChild(flowInput);
                        this.__flowInput = flowInput;
                        this.__flowMessage = flowMessage;
                    },
                    settings: {
                        message: undefined
                    },
                    settingUpdated: function (key, oldValue, newValue) {
                        if (key === 'message' && this.__flowMessage) {
                            this.__flowMessage.innerHTML = (newValue === undefined || newValue === null)
                                ? ''
                                : String(newValue);
                        }
                    },
                    callback: function (closeEvent) {
                        var controller = activeFlow;
                        if (!controller) {
                            closeEvent.cancel = true;
                            return;
                        }
                        if (closeEvent.index === 0) {
                            controller.onSubmit();
                        } else if (closeEvent.index === 1) {
                            controller.requestBack();
                        } else {
                            controller.requestCancel('dismissed');
                        }
                        // The flow engine owns closing through its single entry so the
                        // same control path handles every channel consistently.
                        closeEvent.cancel = true;
                    }
                };
            });

            /**
             * Public entry: alertify.flow({ start, steps }).
             * Validates synchronously and throws on bad config or a concurrent flow.
             */
            alertify.flow = function (config) {
                validateConfig(config);
                if (activeFlow) {
                    throw new Error('alertify.flow: another flow is already active in this document');
                }

                var dialog = alertify.dialog('flowStep');
                if (!dialog.__flowCloseHooked) {
                    dialog.__flowCloseHooked = true;
                    dialog.set('onclosing', function () {
                        if (activeFlow) {
                            activeFlow.onDialogClosing(dialog);
                        }
                    });
                }

                var controller = new FlowController(config, dialog);
                activeFlow = controller;

                controller.done.then(function () {
                    if (activeFlow === controller) {
                        activeFlow = null;
                    }
                }, function () {
                    if (activeFlow === controller) {
                        activeFlow = null;
                    }
                });

                controller.start();

                return {
                    done: controller.done,
                    back: function () {
                        return controller.requestBack();
                    },
                    cancel: function (reason) {
                        return controller.requestCancel(reason);
                    }
                };
            };
        }());
