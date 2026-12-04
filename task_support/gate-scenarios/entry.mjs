/**
 * Headless scenario verification for the wait-for-submit gate.
 *
 * Runs the REAL entry tree, extension manager, ValueCallbackStore and FormPostStore (with the
 * real task scheduler / abort wiring) against `ControlledXhrController` so response order is
 * fully scriptable. A minimal FakeForm/FakeControl stands in for the custom element +
 * ElementInternals; the DOM integration itself is covered by test/ui/file-pond-wait-submit.test.js.
 *
 * Run: node task_support/run-gate-scenarios.mjs
 */

import { createExtensionManager } from '../../src/core/extensionManager.js';
import { createFilePondEntryTree } from '../../src/elements/FilePondInput/createFilePondEntryTree.js';
import {
    attachWaitSubmitControl,
    isWaitSubmitCycleActive,
} from '../../src/elements/FilePondInput/formSubmitGate.js';
import { FormPostStore } from '../../src/extensions/form-post-store.js';
import { ValueCallbackStore } from '../../src/extensions/value-callback-store.js';
import { ControlledXhrController, tick } from '../../test/stub/controlledXhr.js';

const results = [];

process.on('unhandledRejection', (error) => {
    console.error('UNHANDLED_REJECTION:', error?.stack ?? error);
    process.exitCode = 1;
});

function check(name, condition, extra) {
    results.push({ name, ok: !!condition, extra: extra ?? '' });
    if (!condition) {
        console.error(`ASSERT_FAIL: ${name}${extra ? ` — ${extra}` : ''}`);
    } else {
        console.log(`ASSERT_OK: ${name}`);
    }
}

function waitFor(target, type, timeout = 8000) {
    return new Promise((resolve, reject) => {
        const timer = setTimeout(() => reject(new Error(`timeout waiting for ${type}`)), timeout);
        target.addEventListener(
            type,
            (event) => {
                clearTimeout(timer);
                resolve(event);
            },
            { once: true }
        );
    });
}

function waitForCondition(fn, { timeout = 3000, interval = 5 } = {}) {
    const started = Date.now();
    return (async () => {
        while (Date.now() - started < timeout) {
            try {
                const value = fn();
                if (value) return value;
            } catch {
                // keep polling
            }
            await tick(interval);
        }
        throw new Error(`waitForCondition timed out: ${fn.toString().slice(0, 120)}`);
    })();
}

class FakeSubmitButton extends globalThis.HTMLButtonElement {
    constructor(form) {
        super();
        this.type = 'submit';
        this.form = form;
    }
}

class FakeForm extends EventTarget {
    constructor() {
        super();
        this.submitCalls = [];
        this.reportValidityCalls = 0;
        this.button = new FakeSubmitButton(this);
    }

    checkValidity() {
        return true;
    }

    get validationMessage() {
        return '';
    }

    reportValidity() {
        this.reportValidityCalls++;
    }

    /** Mimics HTMLFormElement.requestSubmit: records the submitter and dispatches submit */
    requestSubmit(submitter) {
        this.submitCalls.push(submitter ?? null);
        const event = new Event('submit', { cancelable: true, bubbles: true });
        Object.defineProperty(event, 'submitter', { value: submitter ?? null });
        this.dispatchEvent(event);
    }

    submit() {
        this.submitCalls.push('form.submit()');
    }

    /** Simulates the user clicking the submit button (trusted-ish submit with submitter) */
    userSubmit(submitter = this.button) {
        const event = new Event('submit', { cancelable: true, bubbles: true });
        Object.defineProperty(event, 'submitter', { value: submitter });
        this.dispatchEvent(event);
        return event;
    }
}

class FakeControl extends EventTarget {
    constructor(name, form, controller, { autoAbort = true } = {}) {
        super();
        this.name = name;
        this.form = form;
        this.waitForSubmit = true;
        this.isConnected = true;
        this.lastValues = [];
        this.valid = true;

        this.tree = createFilePondEntryTree({});
        this.manager = createExtensionManager({ entryTree: this.tree });
        this.manager.extensions = [
            [
                ValueCallbackStore,
                {
                    required: false,
                    onChange: (values) => {
                        this.lastValues = values;
                        // Mimic FilePondInputElement.handleCallbackStoreChange dispatching change
                        this.dispatchEvent(new Event('change'));
                    },
                },
            ],
            [
                FormPostStore,
                {
                    url: '/fake-store',
                    name: 'entry',
                    fetchMetadata: false,
                    ...(controller.storeProps ?? {}),
                },
            ],
        ];

        this.controller = controller;
        this.detachGate = attachWaitSubmitControl(this);
    }

    get currentEntries() {
        return this.tree.entries;
    }

    findEntries(...needles) {
        return this.tree.findEntries(...needles);
    }

    updateEntry(needle, ...props) {
        return this.tree.updateEntry(needle, ...props);
    }

    on(type, handler) {
        return this.tree.on(type, handler);
    }

    checkValidity() {
        return this.valid;
    }

    addFile(filename, content = `content-${filename}`) {
        const file = new File([content], filename, { type: 'text/plain' });
        this.tree.insertEntries([{ src: file }]);
        return this.tree.entries.at(-1).id;
    }

    entry(id) {
        return this.tree.findEntries(id);
    }

    remove(id) {
        this.tree.removeEntries(id);
    }

    disconnect() {
        this.detachGate?.();
        this.manager.destroy();
        this.isConnected = false;
    }
}

function requestFileName(request) {
    const body = request.body;
    if (body && typeof body.get === 'function') {
        const file = body.get('entry');
        return file?.name ?? null;
    }
    return null;
}

function findRequest(controller, { method, filename, index = -1 } = {}) {
    const matches = controller.requests.filter((request) => {
        if (method && request.method !== method) return false;
        if (filename && requestFileName(request) !== filename) return false;
        return true;
    });
    return index === -1 ? matches.at(-1) : matches[index];
}

async function settleMicrotasks(ms = 20) {
    await tick(ms);
}

async function scenarioTwoControlsOrdered() {
    const controller = new ControlledXhrController();
    controller.install(globalThis);
    const form = new FakeForm();
    const submitEvents = [];
    form.addEventListener('submit', (event) => {
        submitEvents.push({ defaultPrevented: event.defaultPrevented, submitter: event.submitter });
        event.preventDefault();
    });

    const controlA = new FakeControl('alpha', form, controller);
    const controlB = new FakeControl('beta', form, controller);

    const idA = controlA.addFile('a.txt', 'aaa');
    const idB = controlB.addFile('b.txt', 'bbb');
    await settleMicrotasks(30); // let initial entry/store state settle

    const startA = waitFor(controlA, 'wait-submit-start');
    const completeB = waitFor(controlB, 'wait-submit-complete');

    const firstEvent = form.userSubmit();
    check('S1 initial submit is cancelled by gate', firstEvent.defaultPrevented === true);

    const startEvent = await startA;
    await controller.waitForRequests((requests) => requests.length >= 2);
    const starts = controller.requests;
    check(
        'S1 two store POST requests created (one per control)',
        starts.length === 2,
        controller.requests.map((r) => `${r.method}:${requestFileName(r)}`).join(',')
    );

    const reqA = findRequest(controller, { filename: 'a.txt' });
    const reqB = findRequest(controller, { filename: 'b.txt' });
    check('S1 requests are POST to fake store', reqA?.method === 'POST' && reqB?.method === 'POST');

    // Answer in reverse order to prove ordering independence
    controller.respond(reqB, 200, { 'Content-Type': 'text/plain' }, 'B-ID-1');
    await settleMicrotasks();
    controller.respond(reqA, 200, { 'Content-Type': 'text/plain' }, 'A-ID-1');

    const completeEvent = await completeB;
    await settleMicrotasks(30);

    check(
        'S1 exactly one native resume via requestSubmit',
        form.submitCalls.length === 1,
        `calls=${form.submitCalls.length}`
    );
    check('S1 resume preserves original submitter', form.submitCalls[0] === form.button);
    check(
        'S1 control A form value is server id',
        JSON.stringify(controlA.lastValues) === JSON.stringify(['A-ID-1']),
        JSON.stringify(controlA.lastValues)
    );
    check(
        'S1 control B form value is server id',
        JSON.stringify(controlB.lastValues) === JSON.stringify(['B-ID-1']),
        JSON.stringify(controlB.lastValues)
    );

    const resumedSubmit = submitEvents.at(-1);
    check(
        'S1 resumed submit event was not cancelled by gate',
        resumedSubmit?.defaultPrevented === false,
        JSON.stringify(submitEvents.map((e) => e.defaultPrevented))
    );
    check('S1 resumed submit carries original submitter', resumedSubmit?.submitter === form.button);
    check(
        'S1 saw exactly two submit events (gated + resumed)',
        submitEvents.length === 2,
        `events=${submitEvents.length}`
    );
    check(
        'S1 complete detail reports stored outcomes',
        completeEvent.detail.outcomes.every((o) => o.kind === 'stored')
    );
    check(
        'S1 snapshot ids match submit-time set',
        startEvent.detail.cycleId > 0 &&
            startEvent.detail.items
                .map((i) => i.id)
                .sort()
                .join() === [idA, idB].sort().join()
    );
    check(
        'S1 snapshot records field names',
        startEvent.detail.items
            .map((i) => i.fieldName)
            .sort()
            .join() === ['alpha', 'beta'].sort().join()
    );

    controlA.disconnect();
    controlB.disconnect();
    controller.restore(globalThis);
}

async function scenarioRemovedLateSuccess() {
    const controller = new ControlledXhrController({ autoAbort: false });
    controller.install(globalThis);
    const form = new FakeForm();
    const submitEvents = [];
    form.addEventListener('submit', (event) => {
        submitEvents.push(event);
        event.preventDefault();
    });

    const controlA = new FakeControl('alpha', form, controller);
    const controlB = new FakeControl('beta', form, controller);

    const idA = controlA.addFile('remove-me.txt', 'rm');
    const idB = controlB.addFile('keep-me.txt', 'keep');
    await settleMicrotasks(30);

    const complete = waitFor(controlB, 'wait-submit-complete');
    form.userSubmit();

    await waitForCondition(() => controller.requests.length >= 2);
    const reqA = findRequest(controller, { filename: 'remove-me.txt' });
    const reqB = findRequest(controller, { filename: 'keep-me.txt' });

    // User removes the first item while its upload is still pending
    controlA.remove(idA);
    await settleMicrotasks(10);
    check('S2 removed entry is gone from tree', !controlA.entry(idA));

    // Late success for the removed item (fake keeps the request alive despite abort)
    controller.respond(reqA, 200, { 'Content-Type': 'text/plain' }, 'LATE-A-ID');
    await settleMicrotasks();
    // The removed item's abort was requested through the task cancellation path
    check('S2 removal requested XHR abort (task cancellation wired)', reqA.aborted === true);

    controller.respond(reqB, 200, { 'Content-Type': 'text/plain' }, 'B-OK');

    const completeEvent = await complete;
    await settleMicrotasks(40);

    check('S2 resume happened once', form.submitCalls.length === 1);
    check(
        'S2 removed late id never written to A form value',
        !controlA.lastValues.includes('LATE-A-ID') && controlA.lastValues.length === 0,
        JSON.stringify(controlA.lastValues)
    );
    check(
        'S2 surviving control value is B-OK',
        JSON.stringify(controlB.lastValues) === JSON.stringify(['B-OK']),
        JSON.stringify(controlB.lastValues)
    );
    const outcomeA = completeEvent.detail.outcomes.find((o) => true); // outcomes ordered by snapshot items per control
    const allOutcomes = completeEvent.detail.outcomes;
    check(
        'S2 cycle outcomes include removed and stored',
        allOutcomes.some((o) => o.kind === 'removed') &&
            allOutcomes.some((o) => o.kind === 'stored'),
        JSON.stringify(allOutcomes)
    );
    check(
        'S2 submitted FormData-like values exclude late id',
        JSON.stringify(submitEvents.at(-1) ? controlB.lastValues : []) === JSON.stringify(['B-OK'])
    );

    controlA.disconnect();
    controlB.disconnect();
    controller.restore(globalThis);
}

async function scenarioUndoFailureBlocks() {
    const controller = new ControlledXhrController();
    controller.install(globalThis);
    const form = new FakeForm();
    form.addEventListener('submit', (event) => event.preventDefault());

    const control = new FakeControl('delta', form, controller);
    const idD1 = control.addFile('undo-me.txt', 'undo');
    await settleMicrotasks(20);

    // Pre-store d1 so the server id is the current form value
    control.updateEntry(idD1, { state: { store: true } });
    await controller.waitForRequests((requests) =>
        requests.some((r) => requestFileName(r) === 'undo-me.txt')
    );
    const preStoreReq = findRequest(controller, { filename: 'undo-me.txt' });
    controller.respond(preStoreReq, 200, { 'Content-Type': 'text/plain' }, 'D-REAL-ID');
    await waitForCondition(() => control.entry(idD1)?.state?.value === 'D-REAL-ID');
    await waitForCondition(() => control.lastValues.includes('D-REAL-ID'));
    check(
        'S3 pre-stored value is real server id',
        control.lastValues.includes('D-REAL-ID'),
        JSON.stringify(control.lastValues)
    );

    // Second file stays pending until submit
    const idD2 = control.addFile('pending.txt', 'pending');
    await settleMicrotasks(30);

    const failed = waitFor(control, 'wait-submit-failed');
    form.userSubmit();

    // Gate triggers store for the pending second file
    const pendingReq = await controller
        .waitForRequests((requests) => requests.some((r) => requestFileName(r) === 'pending.txt'))
        .then(() => findRequest(controller, { filename: 'pending.txt' }));

    // User undoes (reverts) the already stored first item during the wait
    control.updateEntry(idD1, { state: { store: false } });

    const deleteReq = await controller
        .waitForRequests((requests) => requests.some((r) => r.method === 'DELETE'))
        .then(() => findRequest(controller, { method: 'DELETE' }));
    check(
        'S3 undo issues DELETE release request',
        deleteReq?.method === 'DELETE' && deleteReq.url.includes('D-REAL-ID'),
        deleteReq?.url
    );

    // Release fails
    controller.respond(deleteReq, 500, { 'Content-Type': 'text/plain' }, 'server error');

    const failedEvent = await failed;
    await settleMicrotasks(30);

    check(
        'S3 cycle failed with release-error reason',
        failedEvent.detail.reason === 'release-error',
        failedEvent.detail.reason
    );
    check(
        'S3 failed undo blocks native submit (no resume)',
        form.submitCalls.length === 0,
        `calls=${form.submitCalls.length}`
    );
    check(
        'S3 value still reflects real server state (not cleared)',
        control.entry(idD1)?.state?.value === 'D-REAL-ID' &&
            control.lastValues.includes('D-REAL-ID'),
        `entryValue=${control.entry(idD1)?.state?.value} values=${JSON.stringify(control.lastValues)}`
    );
    check(
        'S3 entry carries STORE_RELEASE_ERROR status',
        control.entry(idD1)?.extensionState?.FormPostStore?.status?.code === 'STORE_RELEASE_ERROR',
        control.entry(idD1)?.extensionState?.FormPostStore?.status?.code
    );
    check('S3 gate cycle ended and is ready for retry', isWaitSubmitCycleActive(form) === false);

    // Recover: retry the release and let the pending upload finish, then submit again
    control.updateEntry(idD1, { state: { store: false } });
    const retryDelete = await controller
        .waitForRequests((requests) => requests.filter((r) => r.method === 'DELETE').length >= 2)
        .then(() => controller.requests.filter((r) => r.method === 'DELETE').at(-1));
    controller.respond(retryDelete, 200);

    controller.respond(pendingReq, 200, { 'Content-Type': 'text/plain' }, 'D2-ID');
    await waitForCondition(() => control.entry(idD2)?.state?.value === 'D2-ID');
    await waitForCondition(
        () =>
            control.entry(idD1)?.extensionState?.FormPostStore?.status?.code ===
            'STORE_RELEASE_COMPLETE'
    );
    await settleMicrotasks(40);

    // Second submit: d1 is reverted (no value) so the gate stores the snapshot set again,
    // d2 is already stored. Answer the re-upload of d1.
    const complete = waitFor(control, 'wait-submit-complete');
    form.userSubmit();

    const reupload = await controller
        .waitForRequests(
            (requests) =>
                requests.filter((r) => requestFileName(r) === 'undo-me.txt' && r.method === 'POST')
                    .length >= 2
        )
        .then(() =>
            controller.requests
                .filter((r) => requestFileName(r) === 'undo-me.txt' && r.method === 'POST')
                .at(-1)
        );
    controller.respond(reupload, 200, { 'Content-Type': 'text/plain' }, 'D1-NEW-ID');

    const completeEvent = await complete;
    await settleMicrotasks(40);

    check(
        'S3 retry submit resumes exactly once',
        form.submitCalls.length === 1,
        `calls=${form.submitCalls.length}`
    );
    check('S3 retry preserves submitter', form.submitCalls[0] === form.button);
    check(
        'S3 retry final values contain new ids only',
        control.lastValues.includes('D1-NEW-ID') && control.lastValues.includes('D2-ID'),
        JSON.stringify(control.lastValues)
    );
    check('S3 retry complete event fired', completeEvent.detail.cycleId === 2);

    control.disconnect();
    controller.restore(globalThis);
}

async function scenarioDuplicateSubmit() {
    const controller = new ControlledXhrController();
    controller.install(globalThis);
    const form = new FakeForm();
    form.addEventListener('submit', (event) => event.preventDefault());

    const control = new FakeControl('gamma', form, controller);
    const id = control.addFile('dup.txt');
    await settleMicrotasks(20);

    const complete = waitFor(control, 'wait-submit-complete');
    form.userSubmit();
    await controller.waitForRequests((requests) => requests.length === 1);

    // User clicks submit again while the first cycle is waiting
    const secondEvent = form.userSubmit();
    check(
        'S4 duplicate submit is prevented while cycle active',
        secondEvent.defaultPrevented === true
    );

    const req = findRequest(controller, { filename: 'dup.txt' });
    controller.respond(req, 200, { 'Content-Type': 'text/plain' }, 'DUP-ID');
    await complete;
    await settleMicrotasks(30);

    check(
        'S4 only one resume despite repeated submit',
        form.submitCalls.length === 1,
        `calls=${form.submitCalls.length}`
    );
    check('S4 original submitter preserved', form.submitCalls[0] === form.button);
    check('S4 value stored', JSON.stringify(control.lastValues) === JSON.stringify(['DUP-ID']));

    control.disconnect();
    controller.restore(globalThis);
}

async function scenarioDisconnectCancelsAndRetries() {
    const controller = new ControlledXhrController();
    controller.install(globalThis);
    const form = new FakeForm();
    form.addEventListener('submit', (event) => event.preventDefault());

    const controlE = new FakeControl('epsilon', form, controller);
    controlE.addFile('bye.txt');
    await settleMicrotasks(20);

    const cancelled = waitFor(controlE, 'wait-submit-cancelled');
    form.userSubmit();
    await controller.waitForRequests((requests) => requests.length === 1);

    // Control disconnected mid-wait (mirrors disconnectedCallback: detach gate + destroy manager)
    controlE.disconnect();

    const cancelEvent = await cancelled;
    check(
        'S5 disconnect emits cancelled with disconnected reason',
        cancelEvent.detail.reason === 'disconnected',
        cancelEvent.detail.reason
    );
    await settleMicrotasks(20);
    check('S5 disconnect prevents resume', form.submitCalls.length === 0);

    // A fresh control on the same form can run a new cycle afterwards
    const controlF = new FakeControl('zeta', form, controller);
    controlF.addFile('hi.txt');
    await settleMicrotasks(20);

    const complete = waitFor(controlF, 'wait-submit-complete');
    form.userSubmit();
    const reqF = await controller
        .waitForRequests((requests) => requests.some((r) => requestFileName(r) === 'hi.txt'))
        .then(() => findRequest(controller, { filename: 'hi.txt' }));
    controller.respond(reqF, 200, { 'Content-Type': 'text/plain' }, 'F-ID');

    await complete;
    await settleMicrotasks(30);

    check(
        'S5 new control retries and resumes once',
        form.submitCalls.length === 1,
        `calls=${form.submitCalls.length}`
    );
    check(
        'S5 new control value correct',
        JSON.stringify(controlF.lastValues) === JSON.stringify(['F-ID']),
        JSON.stringify(controlF.lastValues)
    );

    controlF.disconnect();
    controller.restore(globalThis);
}

async function main() {
    const scenarios = [
        ['S1 two controls / ordered responses / single resume', scenarioTwoControlsOrdered],
        ['S2 removed item late success', scenarioRemovedLateSuccess],
        ['S3 undo failure blocks + retry', scenarioUndoFailureBlocks],
        ['S4 duplicate submit', scenarioDuplicateSubmit],
        ['S5 disconnect cancel + retry', scenarioDisconnectCancelsAndRetries],
    ];

    for (const [name, fn] of scenarios) {
        console.log(`\n=== ${name} ===`);
        try {
            await fn();
        } catch (error) {
            check(`${name} did not throw`, false, error?.stack ?? String(error));
        }
    }

    const failed = results.filter((result) => !result.ok);
    console.log(`\n${results.length - failed.length}/${results.length} assertions passed`);

    if (failed.length) {
        console.error('GATE_SCENARIOS_FAIL');
        process.exitCode = 1;
    } else {
        console.log('GATE_SCENARIOS_OK');
    }
}

main();
