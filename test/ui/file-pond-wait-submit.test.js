import { afterAll, beforeAll, afterEach, beforeEach, expect, test } from 'vitest';
import { page } from 'vitest/browser';
import { defineFilePond } from '../../src/index';
import { FormPostStore } from '../../src/extensions/form-post-store';
import { ControlledXhrController, tick, waitForEvent } from '../stub/controlledXhr.js';

/**
 * End-to-end coverage for the optional wait-for-submit mode of the form associated
 * `<file-pond>` control. All requests are answered by the local ControlledXhrController so
 * response order is scriptable and no upload server is needed.
 */

let controller;
let form;
let submitButton;
let ponds = [];
let submitEvents = [];

const STORE_OPTIONS = {
    url: '/fake-store',
    name: 'entry',
    fetchMetadata: false,
};

beforeAll(() => {
    defineFilePond({
        extensions: [[FormPostStore, STORE_OPTIONS]],
    });
});

beforeEach(() => {
    controller = new ControlledXhrController();
    controller.install(window);

    form = document.createElement('form');
    form.id = 'wait-submit-form';
    form.method = 'post';
    document.body.append(form);

    submitButton = document.createElement('button');
    submitButton.type = 'submit';
    submitButton.dataset.testSubmit = '';
    submitButton.textContent = 'Submit form';
    form.append(submitButton);

    submitEvents = [];
});

afterEach(async () => {
    form?.remove();
    ponds = [];
    controller?.restore(window);
    controller = null;
    await tick(10);
});

afterAll(() => {
    controller?.restore(window);
});

/**
 * Records submit events. Must be installed AFTER the ponds are appended so the gate's own form
 * listener (registered on connect) runs first and `defaultPrevented` reflects the gate decision.
 * The spy always prevents the default so the test page never navigates.
 */
function recordSubmits() {
    submitEvents = [];
    form.addEventListener('submit', (event) => {
        submitEvents.push({
            defaultPrevented: event.defaultPrevented,
            submitter: event.submitter ?? null,
            data: Array.from(new FormData(form).entries()).map(([key, value]) => [
                key,
                value instanceof File ? `[File:${value.name}]` : value,
            ]),
        });
        event.preventDefault();
    });
}

function createPond(name, { waitForSubmit = true } = {}) {
    const pond = document.createElement('file-pond');
    pond.name = name;
    if (waitForSubmit) {
        pond.setAttribute('wait-for-submit', '');
    }
    form.append(pond);
    ponds.push(pond);
    return pond;
}

function addFile(pond, filename, content = `content-${filename}`) {
    const file = new File([content], filename, { type: 'text/plain' });
    pond.entries = [file];
    return pond.currentEntries[0].id;
}

function requestFileName(request) {
    const body = request.body;
    if (body && typeof body.get === 'function') {
        return body.get('entry')?.name ?? null;
    }
    return null;
}

async function waitForRequests(predicate, timeout = 4000) {
    const started = Date.now();
    while (Date.now() - started < timeout) {
        if (predicate(controller.requests)) {
            return controller.requests;
        }
        await tick(5);
    }
    throw new Error(
        `timed out waiting for requests: ${controller.requests
            .map((r) => `${r.method} ${requestFileName(r)} settled=${r.settled}`)
            .join(', ')}`
    );
}

async function clickSubmit() {
    await page.locator('[data-test-submit]').click();
}

test('two controls share one form: snapshot waits for both, resumes once with submitter and server ids', async () => {
    const pondA = createPond('alpha');
    const pondB = createPond('beta');

    const idA = addFile(pondA, 'a.txt', 'aaa');
    const idB = addFile(pondB, 'b.txt', 'bbb');

    // Let debounced validity/value sync settle before the click.
    await tick(60);

    recordSubmits();
    const startEvent = waitForEvent(form, 'wait-submit-start');
    const completeEvent = waitForEvent(form, 'wait-submit-complete');

    await clickSubmit();

    const start = await startEvent;
    expect(start.detail.items.map((item) => item.id).sort()).toEqual([idA, idB].sort());

    await waitForRequests((requests) => requests.length === 2);

    const reqA = controller.requests.find((request) => requestFileName(request) === 'a.txt');
    const reqB = controller.requests.find((request) => requestFileName(request) === 'b.txt');
    expect(reqA.method).toBe('POST');
    expect(reqB.method).toBe('POST');

    // Answer in reverse order to prove ordering does not matter.
    controller.respond(reqB, 200, { 'Content-Type': 'text/plain' }, 'B-ID-1');
    await tick(10);
    controller.respond(reqA, 200, { 'Content-Type': 'text/plain' }, 'A-ID-1');

    const complete = await completeEvent;
    await tick(60); // let ValueCallbackStore flush into ElementInternals

    // Exactly one gated event and one resumed native submit.
    expect(submitEvents).toHaveLength(2);
    expect(submitEvents[0].defaultPrevented).toBe(true);
    expect(submitEvents[1].defaultPrevented).toBe(false);
    expect(submitEvents[1].submitter).toBe(submitButton);

    // The resumed native FormData carries the server-returned string ids, not File objects.
    const resumedData = new Map(submitEvents[1].data);
    expect(resumedData.get('alpha')).toBe('A-ID-1');
    expect(resumedData.get('beta')).toBe('B-ID-1');

    expect(complete.detail.outcomes.map((outcome) => outcome.kind)).toEqual(['stored', 'stored']);
}, 15000);

test('files added after submit are not joined to the snapshot wait', async () => {
    const pond = createPond('gamma');
    const id1 = addFile(pond, 'first.txt');
    await tick(60);

    recordSubmits();
    const completeEvent = waitForEvent(form, 'wait-submit-complete');
    await clickSubmit();

    await waitForRequests((requests) => requests.length === 1);
    const firstRequest = controller.requests[0];

    // Add a second file while the wait is in flight.
    pond.insertEntries([new File(['second'], 'second.txt', { type: 'text/plain' })]);
    const secondId = pond.currentEntries.find((entry) => entry.id !== id1)?.id;
    expect(secondId).toBeTruthy();

    controller.respond(firstRequest, 200, { 'Content-Type': 'text/plain' }, 'G1');

    await completeEvent;
    await tick(60);

    expect(submitEvents).toHaveLength(2);
    const resumedData = new Map(submitEvents[1].data);
    expect(resumedData.get('gamma')).toBe('G1');
    // The late-added file never triggered a store request and is not part of the submission.
    expect(controller.requests).toHaveLength(1);
}, 15000);

test('removed item late success never writes back form value; surviving control submits', async () => {
    // autoAbort: false keeps the fake request resolvable after removal so we can deliver the
    // late success and prove it cannot write the id back.
    controller.autoAbort = false;

    const pondA = createPond('alpha');
    const pondB = createPond('beta');

    const idA = addFile(pondA, 'remove-me.txt', 'rm');
    addFile(pondB, 'keep-me.txt', 'keep');
    await tick(60);

    recordSubmits();
    const completeEvent = waitForEvent(form, 'wait-submit-complete');
    await clickSubmit();

    await waitForRequests((requests) => requests.length === 2);
    const reqA = controller.requests.find(
        (request) => requestFileName(request) === 'remove-me.txt'
    );
    const reqB = controller.requests.find((request) => requestFileName(request) === 'keep-me.txt');

    // User removes the first item during the wait (task cancellation aborts its request).
    pondA.removeEntries(idA);
    await tick(20);
    expect(pondA.findEntries(idA)).toBeUndefined();
    expect(reqA.aborted).toBe(true);

    // Late success for the removed item.
    controller.respond(reqA, 200, { 'Content-Type': 'text/plain' }, 'LATE-A-ID');
    await tick(10);

    controller.respond(reqB, 200, { 'Content-Type': 'text/plain' }, 'B-OK');

    const complete = await completeEvent;
    await tick(60);

    expect(submitEvents).toHaveLength(2);
    const resumedData = new Map(submitEvents[1].data);
    expect(resumedData.get('beta')).toBe('B-OK');
    expect(resumedData.has('alpha')).toBe(false);
    expect(JSON.stringify(submitEvents[1].data)).not.toContain('LATE-A-ID');

    const kinds = complete.detail.outcomes.map((outcome) => outcome.kind);
    expect(kinds).toContain('removed');
    expect(kinds).toContain('stored');
}, 15000);

test('failed undo (release) keeps the real server id, blocks the submit and allows retry', async () => {
    const pond = createPond('delta');

    // Pre-store the first file so its server id is the current form value.
    const idD1 = addFile(pond, 'undo-me.txt', 'undo');
    pond.updateEntry(idD1, { state: { store: true } });
    await waitForRequests((requests) => requestFileName(requests[0]) === 'undo-me.txt');
    const preStoreRequest = controller.requests[0];
    controller.respond(preStoreRequest, 200, { 'Content-Type': 'text/plain' }, 'D-REAL-ID');
    await expect
        .poll(() => pond.currentEntries[0]?.state?.value, { timeout: 4000 })
        .toBe('D-REAL-ID');
    await tick(40);

    // Second file is still pending when submit is clicked.
    const idD2 = addFile(pond, 'pending.txt', 'pending');
    await tick(60);

    recordSubmits();
    const failedEvent = waitForEvent(pond, 'wait-submit-failed');
    await clickSubmit();

    const pendingRequest = await waitForRequests((requests) =>
        requests.some((request) => requestFileName(request) === 'pending.txt')
    ).then((requests) => requests.find((request) => requestFileName(request) === 'pending.txt'));

    // User undoes the stored item while the cycle waits for the pending file.
    pond.updateEntry(idD1, { state: { store: false } });

    const deleteRequest = await waitForRequests((requests) =>
        requests.some((request) => request.method === 'DELETE')
    ).then((requests) => requests.find((request) => request.method === 'DELETE'));
    expect(deleteRequest.url).toContain('D-REAL-ID');

    // Server rejects the release: the file remains stored and the id must stay the form value.
    controller.respond(deleteRequest, 500, { 'Content-Type': 'text/plain' }, 'release failed');

    const failure = await failedEvent;
    await tick(40);

    expect(failure.detail.reason).toBe('release-error');
    // Only the initial gated submit exists; no resumed submission.
    expect(submitEvents).toHaveLength(1);
    expect(submitEvents[0].defaultPrevented).toBe(true);

    const entryD1 = pond.findEntries(idD1);
    expect(entryD1.state.value).toBe('D-REAL-ID');
    expect(entryD1.extensionState.FormPostStore.status.code).toBe('STORE_RELEASE_ERROR');

    // The native form value still reflects the real server state.
    const currentFormData = new Map(Array.from(new FormData(form).entries()));
    expect(currentFormData.get('delta')).toBe('D-REAL-ID');

    // Recover: retry the release successfully and finish the pending upload, then resubmit.
    pond.updateEntry(idD1, { state: { store: false } });
    const retryDelete = await waitForRequests(
        (requests) => requests.filter((request) => request.method === 'DELETE').length >= 2
    ).then((requests) => requests.filter((request) => request.method === 'DELETE').at(-1));
    controller.respond(retryDelete, 200);

    controller.respond(pendingRequest, 200, { 'Content-Type': 'text/plain' }, 'D2-ID');
    await expect.poll(() => pond.findEntries(idD2)?.state?.value, { timeout: 4000 }).toBe('D2-ID');
    await expect
        .poll(() => pond.findEntries(idD1)?.extensionState?.FormPostStore?.status?.code, {
            timeout: 4000,
        })
        .toBe('STORE_RELEASE_COMPLETE');
    await tick(40);

    const completeEvent = waitForEvent(form, 'wait-submit-complete');
    await clickSubmit();

    // The second cycle snapshots both entries; the reverted d1 is stored again by the gate.
    const reupload = await waitForRequests(
        (requests) =>
            requests.filter(
                (request) => requestFileName(request) === 'undo-me.txt' && request.method === 'POST'
            ).length >= 2
    ).then((requests) =>
        requests
            .filter(
                (request) => requestFileName(request) === 'undo-me.txt' && request.method === 'POST'
            )
            .at(-1)
    );
    controller.respond(reupload, 200, { 'Content-Type': 'text/plain' }, 'D1-NEW-ID');

    await completeEvent;
    await tick(60);

    // The failed first cycle never resumed; the retry resumed exactly once.
    expect(submitEvents).toHaveLength(3);
    const resumed = submitEvents.at(-1);
    expect(resumed.defaultPrevented).toBe(false);
    expect(resumed.submitter).toBe(submitButton);
    // Two entries share the `delta` field: the re-uploaded d1 keeps its position before d2.
    const deltaValues = resumed.data.filter(([key]) => key === 'delta').map(([, value]) => value);
    expect(deltaValues).toEqual(['D1-NEW-ID', 'D2-ID']);
}, 20000);

test('default mode (no wait-for-submit attribute) keeps original immediate submit behavior', async () => {
    const pond = createPond('plain', { waitForSubmit: false });
    const id = addFile(pond, 'plain.txt', 'plain');

    // Pre-store so native validation passes and the current value is the server id.
    pond.updateEntry(id, { state: { store: true } });
    await waitForRequests((requests) => requests.length === 1);
    controller.respond(controller.requests[0], 200, { 'Content-Type': 'text/plain' }, 'PLAIN-ID');
    await expect
        .poll(() => pond.currentEntries[0]?.state?.value, { timeout: 4000 })
        .toBe('PLAIN-ID');
    await tick(60);

    recordSubmits();
    let startFired = false;
    form.addEventListener('wait-submit-start', () => {
        startFired = true;
    });

    await clickSubmit();
    await tick(80);

    expect(startFired).toBe(false);
    // The submit goes through natively (the test spy prevents actual navigation).
    expect(submitEvents).toHaveLength(1);
    expect(submitEvents[0].defaultPrevented).toBe(false);
    const data = new Map(submitEvents[0].data);
    expect(data.get('plain')).toBe('PLAIN-ID');
}, 15000);

test('repeated submit clicks during a wait do not create a second resume', async () => {
    const pond = createPond('dup');
    addFile(pond, 'dup.txt');
    await tick(60);

    recordSubmits();
    const completeEvent = waitForEvent(form, 'wait-submit-complete');
    await clickSubmit();
    await waitForRequests((requests) => requests.length === 1);

    // Second click while the cycle is in flight.
    await clickSubmit();
    await tick(20);

    controller.respond(controller.requests[0], 200, { 'Content-Type': 'text/plain' }, 'DUP-ID');
    await completeEvent;
    await tick(60);

    // First click -> gated event, second click -> swallowed gated event, then one resumed event.
    expect(submitEvents).toHaveLength(3);
    expect(submitEvents[0].defaultPrevented).toBe(true);
    expect(submitEvents[1].defaultPrevented).toBe(true);
    const resumed = submitEvents.at(-1);
    expect(resumed.defaultPrevented).toBe(false);
    expect(resumed.submitter).toBe(submitButton);
    expect(new Map(resumed.data).get('dup')).toBe('DUP-ID');
}, 15000);

test('disconnecting a participating control cancels the wait and does not resume', async () => {
    const pond = createPond('gone');
    addFile(pond, 'gone.txt');
    await tick(60);

    recordSubmits();
    const cancelledEvent = waitForEvent(pond, 'wait-submit-cancelled');
    await clickSubmit();
    await waitForRequests((requests) => requests.length === 1);

    pond.remove();
    ponds = ponds.filter((item) => item !== pond);

    const cancelled = await cancelledEvent;
    expect(cancelled.detail.reason).toBe('disconnected');
    await tick(40);

    expect(submitEvents).toHaveLength(1);
    expect(submitEvents[0].defaultPrevented).toBe(true);
}, 15000);
