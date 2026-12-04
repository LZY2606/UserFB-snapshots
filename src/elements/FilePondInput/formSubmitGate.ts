import type { FilePondEntry } from '../../types/index.js';
import type { FilePondInputElement } from './index.js';

import { dispatchCustomEvent } from '../../utils/dom.js';
import { eachTree } from '../../utils/tree.js';
import { isFileEntry, isNullOrUndefined } from '../../utils/test.js';

/**
 * Wait-for-submit form gate
 *
 * In the default FilePond mode the form associated value (the server ids returned by a store
 * extension) is pushed to the native `ElementInternals` form value whenever entries change and
 * the browser submits the form immediately.
 *
 * When a form associated `<file-pond>` control opts into `wait-for-submit` the gate below takes
 * over the form's `submit` event:
 *
 * 1. The submit is cancelled and the original `submitter` is remembered.
 * 2. The set of file entries currently held by every participating control in the form is
 *    snapshotted by entry id. Files added later are never added to this wait.
 * 3. Storage is kicked off for snapshot items that are not stored yet and the gate waits for
 *    every snapshot item to reach a terminal state: stored (server id available), removed,
 *    cleanly reverted, or failed.
 * 4. Removed items and late store successes can never write a value back: the gate only ever
 *    resolves items against the live entry tree by id.
 * 5. A store/release/validation failure or a participating control disconnect ends the wait
 *    without resubmitting, so the user can fix the state and submit again.
 * 6. When every snapshot item settled successfully the native form submission is resumed exactly
 *    once via `form.requestSubmit(originalSubmitter)`.
 *
 * A single coordinator is shared by all wait-enabled controls of one form so multiple controls
 * never trigger more than one resumed submission.
 */

/** Terminal state of a single snapshotted entry */
export type WaitSubmitItemOutcomeKind =
    | 'stored'
    | 'removed'
    | 'reverted'
    | 'aborted'
    | 'error'
    | 'cancelled';

export interface WaitSubmitItemOutcome {
    kind: WaitSubmitItemOutcomeKind;

    /** The final form value (server id) when the item was stored */
    value?: unknown;

    /** Store/validation status code that caused an error or abort */
    code?: string;
}

export interface WaitSubmitSnapshotItem {
    /** The control that owns the entry */
    control: FilePondInputElement;

    /** Stable entry id captured at submit time */
    id: string;

    /** Entry name for debugging / event details */
    name?: string;
}

export interface WaitSubmitStartDetail {
    /** Unique id of this wait cycle */
    cycleId: number;

    /** The snapshotted file set */
    items: Array<{ name: string | null; fieldName: string | undefined; id: string }>;

    /** The original submitter element (button/input) when available */
    submitter: HTMLElement | null;
}

export interface WaitSubmitCompleteDetail {
    cycleId: number;

    /** The submitter passed to the resumed native submission */
    submitter: HTMLElement | null;

    /** Outcomes of every snapshotted item */
    outcomes: WaitSubmitItemOutcome[];
}

export interface WaitSubmitFailureDetail {
    cycleId: number;

    /** Why the wait ended without resubmitting */
    reason: 'validation' | 'store-error' | 'release-error' | 'aborted' | 'disconnected' | 'error';

    /** Human readable message when available */
    message?: string;

    /** The entry status code that failed, when known */
    code?: string;
}

export interface WaitSubmitCancelDetail {
    cycleId: number;
    reason: 'disconnected' | 'error';
}

interface ItemEvaluation {
    pending: boolean;
    outcome?: WaitSubmitItemOutcome;
}

type CycleFailureReason = WaitSubmitFailureDetail['reason'];

class CycleError extends Error {
    readonly reason: CycleFailureReason;
    readonly code?: string;

    constructor(reason: CycleFailureReason, message?: string, code?: string) {
        super(message);
        this.name = 'WaitSubmitCycleError';
        this.reason = reason;
        this.code = code;
    }
}

/** Collects every file entry id currently present in a control (including nested tree entries) */
function collectSnapshotItems(control: FilePondInputElement): WaitSubmitSnapshotItem[] {
    const items: WaitSubmitSnapshotItem[] = [];

    eachTree(control.currentEntries, (entry: FilePondEntry) => {
        if (!isFileEntry(entry)) {
            return;
        }

        items.push({
            control,
            id: entry.id,
            name: entry.name,
        });
    });

    return items;
}

/** Finds the active store extension status on an entry, if any */
function getStoreStatus(entry: FilePondEntry) {
    for (const extensionState of Object.values(entry.extensionState ?? {})) {
        const status = extensionState?.status;
        if (status && typeof status.code === 'string' && status.code.startsWith('STORE_')) {
            return status;
        }
    }
    return undefined;
}

/**
 * Evaluates a snapshotted item against the live tree. The item is identified by its stable id,
 * so a removed entry (or a late success updating a detached entry object) can never be mistaken
 * for a live stored item.
 */
function evaluateSnapshotItem(control: FilePondInputElement, id: string): ItemEvaluation {
    const entry = control.findEntries(id) as FilePondEntry | undefined;

    // The entry was removed from the tree (or replaced). Its late store response cannot write
    // back into the form value because the form value is derived from live entries only.
    if (!entry) {
        return { pending: false, outcome: { kind: 'removed' } };
    }

    const status = getStoreStatus(entry);
    const code = status?.code ?? '';
    const value = entry.state?.value;
    const hasValue = !isNullOrUndefined(value) && value !== '';

    // A store/release operation failed. For a release (undo save) failure the server still holds
    // the file and `state.value` keeps the real server id: the caller must block the submit
    // instead of pretending the field was cleared.
    if (status?.type === 'error' && code.startsWith('STORE_')) {
        return {
            pending: false,
            outcome: {
                kind: 'error',
                code,
            },
        };
    }

    // The user aborted an in-flight store; the item is no longer being saved for this cycle.
    if (code === 'STORE_ABORT') {
        return { pending: false, outcome: { kind: 'aborted', code } };
    }

    // A successful release clears the server id and leaves the entry in the list: the item is
    // intentionally no longer part of the form value.
    if (code === 'STORE_RELEASE_COMPLETE') {
        return { pending: false, outcome: { kind: 'reverted' } };
    }

    // Store/release work still in progress (queued, busy, releasing, limbo, ready, idle).
    if (
        code === 'STORE_QUEUED' ||
        code === 'STORE_BUSY' ||
        code === 'STORE_RELEASE_BUSY' ||
        code === 'STORE_LIMBO' ||
        code === 'STORE_READY' ||
        code === 'STORE_IDLE'
    ) {
        return { pending: true };
    }

    // A server id is the final form value: the item is saved, unless a release is in flight which
    // is handled by the status checks above.
    if (hasValue) {
        return { pending: false, outcome: { kind: 'stored', value } };
    }

    // No server id and no terminal status yet: storage has not completed.
    return { pending: true };
}

/** Waits for the ValueCallbackStore debounced change to push the final FormData to internals */
function waitForFormValueSync(control: FilePondInputElement, timeout = 80): Promise<void> {
    return new Promise((resolve) => {
        let settled = false;
        const handleChange = () => finish();
        const finish = () => {
            if (settled) {
                return;
            }
            settled = true;
            control.removeEventListener('change', handleChange);
            clearTimeout(timer);
            resolve();
        };

        control.addEventListener('change', handleChange);
        const timer = setTimeout(finish, timeout);
    });
}

class WaitSubmitCycle {
    readonly cycleId: number;
    readonly controls: Set<FilePondInputElement>;
    readonly items: WaitSubmitSnapshotItem[];

    cancelled = false;
    cancelReason: WaitSubmitCancelDetail['reason'] = 'error';

    private readonly cancelPromise: Promise<void>;
    private resolveCancel!: () => void;
    private readonly teardowns: Array<() => void> = [];

    constructor(
        cycleId: number,
        controls: FilePondInputElement[],
        items: WaitSubmitSnapshotItem[]
    ) {
        this.cycleId = cycleId;
        this.controls = new Set(controls);
        this.items = items;
        this.cancelPromise = new Promise<void>((resolve) => {
            this.resolveCancel = resolve;
        });
    }

    get cancelledPromise(): Promise<void> {
        return this.cancelPromise;
    }

    addTeardown(teardown: () => void) {
        this.teardowns.push(teardown);
    }

    cancel(reason: WaitSubmitCancelDetail['reason']) {
        if (this.cancelled) {
            return;
        }
        this.cancelled = true;
        this.cancelReason = reason;
        this.teardown();
        this.resolveCancel();
    }

    /** Runs all registered subscriptions cleanups (safe to call repeatedly) */
    teardown() {
        while (this.teardowns.length) {
            const teardown = this.teardowns.pop();
            try {
                teardown?.();
            } catch {
                // subscriptions are best-effort during teardown
            }
        }
    }
}

/**
 * Live settlement barrier for a snapshot set.
 *
 * Every tree event re-evaluates all snapshot items against the live tree. An item that already
 * reached `stored` can still move back to `pending` (a revert/release started) or to `error` /
 * `reverted` / `removed` while the cycle is running, so the barrier only settles when the whole
 * set is currently terminal.
 */
class SettlementBarrier {
    private readonly outcomes = new Map<string, WaitSubmitItemOutcome>();
    private waiters: Array<(outcomes: Map<string, WaitSubmitItemOutcome>) => void> = [];

    constructor(
        private readonly cycle: WaitSubmitCycle,
        private readonly items: WaitSubmitSnapshotItem[]
    ) {}

    /** Subscribes to the tree events of every participating control */
    subscribe() {
        const unsubs: Array<() => void> = [];

        for (const item of this.items) {
            const { control, id } = item;

            unsubs.push(
                control.on('updateEntry', (entry: FilePondEntry) => {
                    if (entry.id === id) {
                        this.evaluate();
                    }
                })
            );
            unsubs.push(
                control.on(
                    'removeEntry',
                    ({ entry }: { entry: FilePondEntry; index: number[] }) => {
                        if (entry.id === id) {
                            this.evaluate();
                        }
                    }
                )
            );
            unsubs.push(control.on('updateEntries', () => this.evaluate()));
        }

        this.cycle.addTeardown(() =>
            unsubs.forEach((unsub) => {
                try {
                    unsub();
                } catch {
                    // ignore unsubscription errors
                }
            })
        );
    }

    /** Re-evaluates every item and resolves waiting callers once the set is terminal */
    evaluate() {
        let allTerminal = true;
        let hasFailure = false;

        for (const item of this.items) {
            const evaluation = evaluateSnapshotItem(item.control, item.id);

            if (evaluation.pending || !evaluation.outcome) {
                this.outcomes.delete(item.id);
                allTerminal = false;
                continue;
            }

            this.outcomes.set(item.id, evaluation.outcome);

            // A store/release/abort failure ends the cycle immediately even when other snapshot
            // items are still in flight: the submit must be blocked and the user can retry.
            if (evaluation.outcome.kind === 'error' || evaluation.outcome.kind === 'aborted') {
                hasFailure = true;
            }
        }

        if (allTerminal || hasFailure) {
            const waiters = this.waiters;
            this.waiters = [];
            waiters.forEach((resolve) => resolve(this.outcomes));
        }
    }

    get allTerminal(): boolean {
        return this.outcomes.size === this.items.length;
    }

    get hasFailure(): boolean {
        return [...this.outcomes.values()].some(
            (outcome) => outcome.kind === 'error' || outcome.kind === 'aborted'
        );
    }

    getOutcomes(): WaitSubmitItemOutcome[] {
        return this.items.map((item) => this.outcomes.get(item.id) ?? { kind: 'cancelled' });
    }

    /** Resolves with the current outcomes once every snapshot item is terminal or a failure occurred */
    wait(): Promise<Map<string, WaitSubmitItemOutcome>> {
        this.evaluate();

        if (this.allTerminal || this.hasFailure) {
            return Promise.resolve(this.outcomes);
        }

        return new Promise((resolve) => {
            this.waiters.push(resolve);
        });
    }
}

/**
 * Coordinates wait-for-submit cycles for all wait-enabled controls of a single form.
 */
class FormSubmitCoordinator {
    readonly form: HTMLFormElement;

    private readonly controls = new Set<FilePondInputElement>();
    private cycle: WaitSubmitCycle | null = null;
    private cycleSequence = 0;

    /** Set while we re-dispatch the native submission so our own listener does not gate it */
    private resuming = false;

    private readonly handleSubmit = (event: SubmitEvent) => {
        // This submit event is the resumed native submission: let it proceed.
        if (this.resuming) {
            return;
        }

        const enabledControls = [...this.controls].filter(
            (control) => control.isConnected && control.form === this.form && control.waitForSubmit
        );

        // No opt-in control participating in this submit: preserve default behavior.
        if (enabledControls.length === 0) {
            return;
        }

        // A wait cycle is already running. Swallow the repeated submit but keep the original
        // submitter for the single resumed submission.
        if (this.cycle) {
            event.preventDefault();
            return;
        }

        // Take over this submission, the cycle decides when (or whether) to resume.
        event.preventDefault();

        const submitter =
            event.submitter instanceof HTMLElement ? (event.submitter as HTMLElement) : null;

        void this.runCycle(enabledControls, submitter);
    };

    constructor(form: HTMLFormElement) {
        this.form = form;
        form.addEventListener('submit', this.handleSubmit);
    }

    get active(): boolean {
        return this.cycle !== null;
    }

    attach(control: FilePondInputElement) {
        this.controls.add(control);
    }

    detach(control: FilePondInputElement) {
        this.controls.delete(control);

        // A participating control going away ends the current wait; the gate is ready for a
        // later submit once the control is reconnected or the state is fixed.
        if (this.cycle && this.cycle.controls.has(control)) {
            this.cycle.cancel('disconnected');
        }
    }

    private emit(controls: FilePondInputElement[], type: string, detail: unknown) {
        // Broadcast on every participating control so control-level and bubbling document
        // listeners can observe the cycle.
        for (const control of controls) {
            dispatchCustomEvent(control, type, { detail, bubbles: true });
        }
    }

    /** Triggers the store pipeline for snapshot items that do not have a server value yet */
    private ensureSnapshotStored(items: WaitSubmitSnapshotItem[]) {
        for (const item of items) {
            try {
                const entry = item.control.findEntries(item.id) as FilePondEntry | undefined;

                // Already stored (or the entry vanished and will be reported as removed): only
                // kick off storage when there is no final server id.
                if (!entry || !isNullOrUndefined(entry.state?.value)) {
                    continue;
                }

                // Same state toggle as the entry store button; idempotent for queued/busy items
                // and retries a previously failed store task.
                item.control.updateEntry(item.id, { state: { store: true } });
            } catch {
                // A control/entry that vanished while starting the cycle is handled by the
                // barrier evaluation (removed / cancelled).
            }
        }
    }

    private async runCycle(
        enabledControls: FilePondInputElement[],
        submitter: HTMLElement | null
    ): Promise<void> {
        const cycleId = ++this.cycleSequence;

        // Snapshot the needed file set synchronously, before any await or state change.
        const items = enabledControls.flatMap((control) => collectSnapshotItems(control));
        const cycle = new WaitSubmitCycle(cycleId, enabledControls, items);
        this.cycle = cycle;

        const startDetail: WaitSubmitStartDetail = {
            cycleId,
            submitter,
            items: items.map((item) => ({
                id: item.id,
                name: item.name ?? null,
                fieldName: item.control.name ?? undefined,
            })),
        };
        this.emit(enabledControls, 'wait-submit-start', startDetail);

        const barrier = new SettlementBarrier(cycle, items);
        barrier.subscribe();

        try {
            // The browser only fires `submit` after constraint validation for button activated
            // submits, but programmatic dispatch bypasses that: re-check here.
            if (!this.form.checkValidity()) {
                throw new CycleError(
                    'validation',
                    this.form.validationMessage || 'Form is invalid'
                );
            }

            // Start the store pipeline for every not-yet-stored snapshot item before waiting so
            // no terminal event is missed.
            this.ensureSnapshotStored(items);

            // Wait until the whole snapshot set is terminal, re-evaluating after the form value
            // flush so a revert/remove happening during the flush is still observed.
            let outcomes: WaitSubmitItemOutcome[] = [];
            while (true) {
                const settlement = await Promise.race([
                    barrier.wait(),
                    cycle.cancelledPromise.then(() => null),
                ]);

                if (cycle.cancelled || settlement === null) {
                    this.emit(enabledControls, 'wait-submit-cancelled', {
                        cycleId,
                        reason: cycle.cancelReason,
                    } satisfies WaitSubmitCancelDetail);
                    return;
                }

                outcomes = barrier.getOutcomes();

                const failed = outcomes.find((outcome) => outcome.kind === 'error');
                if (failed) {
                    // Distinguish release (undo save) failures from store failures for clearer events.
                    const reason: CycleFailureReason =
                        failed.code === 'STORE_RELEASE_ERROR' ? 'release-error' : 'store-error';
                    throw new CycleError(
                        reason,
                        failed.code
                            ? `Store operation failed: ${failed.code}`
                            : 'Store operation failed',
                        failed.code
                    );
                }

                const aborted = outcomes.find((outcome) => outcome.kind === 'aborted');
                if (aborted) {
                    throw new CycleError('aborted', 'Store operation was aborted', aborted.code);
                }

                // Async validators / extension error states can surface while waiting.
                if (!this.form.checkValidity()) {
                    const invalidControl = enabledControls.find(
                        (control) => control.checkValidity() === false
                    );
                    throw new CycleError(
                        'validation',
                        invalidControl?.validationMessage ||
                            this.form.validationMessage ||
                            'Form is invalid'
                    );
                }

                // Let ValueCallbackStore flush the final values (server ids) into ElementInternals so
                // the resumed native submission serializes exactly the settled snapshot set.
                await Promise.all(enabledControls.map((control) => waitForFormValueSync(control)));

                // Re-evaluate against the live tree: a user action during the flush may have made
                // an item pending again (for example a revert just started).
                barrier.evaluate();

                if (cycle.cancelled) {
                    this.emit(enabledControls, 'wait-submit-cancelled', {
                        cycleId,
                        reason: cycle.cancelReason,
                    } satisfies WaitSubmitCancelDetail);
                    return;
                }

                if (barrier.allTerminal) {
                    outcomes = barrier.getOutcomes();
                    break;
                }
            }

            // Structural final check: never resume if any snapshot item ended in error/abort
            // while the value flush was settling.
            const finalFailure = outcomes.find((outcome) => outcome.kind === 'error');
            if (finalFailure) {
                const reason: CycleFailureReason =
                    finalFailure.code === 'STORE_RELEASE_ERROR' ? 'release-error' : 'store-error';
                throw new CycleError(
                    reason,
                    finalFailure.code
                        ? `Store operation failed: ${finalFailure.code}`
                        : 'Store operation failed',
                    finalFailure.code
                );
            }

            if (outcomes.some((outcome) => outcome.kind === 'aborted')) {
                throw new CycleError('aborted', 'Store operation was aborted');
            }

            // One last validation pass after the form value sync.
            if (!this.form.checkValidity()) {
                const invalidControl = enabledControls.find(
                    (control) => control.checkValidity() === false
                );
                throw new CycleError(
                    'validation',
                    invalidControl?.validationMessage ||
                        this.form.validationMessage ||
                        'Form is invalid'
                );
            }

            // Resume the native submission exactly once, preserving the original submitter.
            this.resuming = true;
            try {
                resumeNativeSubmit(this.form, submitter);
            } finally {
                // `requestSubmit` dispatches the submit event synchronously (or runs validation
                // first); the re-entry guard only needs to cover that dispatch.
                this.resuming = false;
            }

            this.emit(enabledControls, 'wait-submit-complete', {
                cycleId,
                submitter,
                outcomes,
            } satisfies WaitSubmitCompleteDetail);
        } catch (error) {
            if (cycle.cancelled) {
                this.emit(enabledControls, 'wait-submit-cancelled', {
                    cycleId,
                    reason: cycle.cancelReason,
                } satisfies WaitSubmitCancelDetail);
                return;
            }

            const reason: CycleFailureReason = error instanceof CycleError ? error.reason : 'error';
            const message = error instanceof Error ? error.message : undefined;
            const code = error instanceof CycleError ? error.code : undefined;

            this.emit(enabledControls, 'wait-submit-failed', {
                cycleId,
                reason,
                message,
                code,
            } satisfies WaitSubmitFailureDetail);

            // Show validation feedback when the cycle ended on a validity problem.
            if (reason === 'validation') {
                try {
                    this.form.reportValidity();
                } catch {
                    // reportValidity may throw in unusual environments; the event is enough.
                }
            }
        } finally {
            cycle.teardown();
            if (this.cycle === cycle) {
                this.cycle = null;
            }
        }
    }
}

/**
 * Re-dispatches the native form submission. Uses `requestSubmit` so the original submitter is
 * preserved (and constraint validation runs again); falls back to a plain request when the
 * remembered submitter is no longer associated with the form.
 */
function resumeNativeSubmit(form: HTMLFormElement, submitter: HTMLElement | null) {
    if (submitter instanceof HTMLButtonElement || submitter instanceof HTMLInputElement) {
        // Only pass the submitter while it still belongs to this form; otherwise request a
        // submission without a submitter.
        const submitterForm = submitter.form ?? null;

        if (submitterForm === form && typeof form.requestSubmit === 'function') {
            form.requestSubmit(submitter as HTMLButtonElement);
            return;
        }
    }

    if (typeof form.requestSubmit === 'function') {
        form.requestSubmit();
        return;
    }

    form.submit();
}

const coordinators = new WeakMap<HTMLFormElement, FormSubmitCoordinator>();

function getCoordinator(form: HTMLFormElement): FormSubmitCoordinator {
    let coordinator = coordinators.get(form);
    if (!coordinator) {
        coordinator = new FormSubmitCoordinator(form);
        coordinators.set(form, coordinator);
    }
    return coordinator;
}

/**
 * Registers a wait-for-submit capable control with the coordinator of its current form.
 * Returns a detach function to call from `disconnectedCallback`.
 */
export function attachWaitSubmitControl(control: FilePondInputElement): () => void {
    const form = control.form;
    if (!form) {
        // No form association yet (or the element was detached before connect); nothing to gate.
        return () => {};
    }

    const coordinator = getCoordinator(form);
    coordinator.attach(control);

    return () => {
        coordinator.detach(control);
    };
}

/** Returns whether a form currently has an active wait cycle (useful for tests/UI state). */
export function isWaitSubmitCycleActive(form: HTMLFormElement | undefined): boolean {
    if (!form) {
        return false;
    }
    return coordinators.get(form)?.active ?? false;
}
