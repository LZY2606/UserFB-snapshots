'use strict';
// Behavior checks for the conditional (branching) wizard mode.
// Loaded by task_support/run.cjs with {Wizard, fixture, group, check}.

function makeSteps() {
    return [
        { id: 'kind', fields: [
            { id: 'kind', tag: 'select', value: 'person', required: true },
            { id: 'region', required: true }
        ] },
        { id: 'person', fields: [
            { id: 'personName', name: 'applicant', required: true },
            { id: 'personId', required: true },
            { id: 'personVip', value: 'no' }
        ] },
        { id: 'company', fields: [
            { id: 'companyName', name: 'applicant', required: true },
            { id: 'companyReg', required: true }
        ] },
        { id: 'review', fields: [
            { id: 'email', required: true },
            { id: 'vipCode' }
        ] }
    ];
}

function makeBranching() {
    return {
        start: 'kind',
        steps: [
            { id: 'kind', dependsOn: ['kind', 'region'], next: [
                { to: 'person', when: { field: 'kind', equals: 'person' } },
                { to: 'company' }
            ] },
            { id: 'person', dependsOn: ['personName', 'personId', 'personVip'], next: [{ to: 'review' }] },
            { id: 'company', dependsOn: ['companyName', 'companyReg'], next: [{ to: 'review' }] },
            { id: 'review', dependsOn: ['email', 'vipCode', 'region'], next: [{ to: null }] }
        ]
    };
}

function setup(fixture, Wizard) {
    fixture.install();
    const f = fixture.create(makeSteps());
    f.fields.vipCode.setAttribute('data-require-if', 'personVip:yes');
    const w = new Wizard({ branching: makeBranching(), highlight: false });
    w.init();
    return { f, w };
}

const ids = (value) => JSON.stringify(value);
const navItems = (f) => f.root.querySelectorAll('.wizard-nav .wizard-step');
const fire = (f, id, type = 'input') => {
    f.fields[id].dispatchEvent(new Event(type, { bubbles: true }));
};
const throws = (fn) => {
    try {
        fn();
        return false;
    } catch {
        return true;
    }
};

async function routing({ Wizard, fixture, check }) {
    // --- invalid configurations are rejected before any DOM change ---
    const base2 = () => ([{ id: 'a', fields: [{ id: 'fa' }] }, { id: 'b', fields: [{ id: 'fb' }] }]);
    const twoStep = (aNext, bNext) => ({
        branching: {
            start: 'a',
            steps: [
                { id: 'a', dependsOn: ['fa'], next: aNext },
                { id: 'b', dependsOn: ['fb'], next: bNext }
            ]
        }
    });
    const expectBad = (mutate, message) => {
        fixture.install();
        const f = fixture.create(base2());
        const options = mutate(f) || {};
        const w = new Wizard({ highlight: false, ...options });
        check(throws(() => w.init()), message);
        check(f.root.getAttribute('data-wz-load') === null && !f.root.querySelector('.wizard-nav'),
            'dom untouched: ' + message);
    };

    expectBad(() => twoStep([{ to: 'b' }], [{ to: 'a' }]), 'cycle rejected');
    expectBad(() => twoStep([{ to: null }], [{ to: null }]), 'unreachable step rejected');
    expectBad(() => twoStep([{ to: 'b', when: { field: 'fa', equals: 'x' } }], [{ to: null }]),
        'missing default edge rejected');
    expectBad(() => twoStep([{ to: 'nope' }], [{ to: null }]), 'unknown target rejected');
    expectBad(() => twoStep([{ to: 'b', when: { field: 'nope', equals: 'x' } }, { to: 'b' }], [{ to: null }]),
        'unknown when field rejected');
    expectBad(() => ({ branching: { start: 'a', steps: [
        { id: 'a', dependsOn: ['nope'], next: [{ to: 'b' }] },
        { id: 'b', dependsOn: ['fb'], next: [{ to: null }] }
    ] } }), 'unknown dependsOn field rejected');
    expectBad(() => ({ branching: { start: 'a', steps: [
        { id: 'a', dependsOn: [], next: [{ to: 'b' }] },
        { id: 'b', dependsOn: ['fb'], next: [{ to: null }] }
    ] } }), 'own field missing from dependsOn rejected');
    expectBad(() => ({ branching: { start: 'nope', steps: [
        { id: 'a', dependsOn: ['fa'], next: [{ to: 'b' }] },
        { id: 'b', dependsOn: ['fb'], next: [{ to: null }] }
    ] } }), 'unknown start rejected');
    expectBad(() => ({ branching: { start: 'a', steps: [
        { id: 'a', dependsOn: ['fa'], next: [{ to: 'b' }] },
        { id: 'b', dependsOn: ['fb'], next: [{ to: null }] },
        { id: 'c', dependsOn: [], next: [{ to: null }] }
    ] } }), 'step without content rejected');
    expectBad((f) => {
        const extra = f.document.createElement('section');
        extra.classList.add('wizard-step');
        extra.setAttribute('data-id', 'c');
        f.content.appendChild(extra);
        return twoStep([{ to: 'b' }], [{ to: null }]);
    }, 'content step missing from config rejected');
    expectBad((f) => {
        const cb = f.document.createElement('input');
        cb.setAttribute('type', 'checkbox');
        cb.setAttribute('data-field-id', 'cb');
        f.content.querySelector('[data-id="a"]').appendChild(cb);
        return twoStep([{ to: 'b' }], [{ to: null }]);
    }, 'unsupported control rejected');
    expectBad((f) => {
        const bare = f.document.createElement('input');
        f.content.querySelector('[data-id="a"]').appendChild(bare);
        return twoStep([{ to: 'b' }], [{ to: null }]);
    }, 'missing data-field-id rejected');
    expectBad((f) => {
        const dup = f.document.createElement('input');
        dup.setAttribute('data-field-id', 'fa');
        f.content.querySelector('[data-id="b"]').appendChild(dup);
        return twoStep([{ to: 'b' }], [{ to: null }]);
    }, 'duplicate data-field-id rejected');
    expectBad((f) => {
        const multi = f.document.createElement('select');
        multi.setAttribute('multiple', '');
        multi.setAttribute('data-field-id', 'multi');
        f.content.querySelector('[data-id="a"]').appendChild(multi);
        return twoStep([{ to: 'b' }], [{ to: null }]);
    }, 'multi select rejected');
    expectBad(() => ({ ...twoStep([{ to: 'b' }], [{ to: null }]), before_step_change: () => true }),
        'before_step_change combined with branching rejected');

    // --- the original async mode still works without branching ---
    fixture.install();
    const linear = fixture.create(base2());
    const asyncWizard = new Wizard({ highlight: false, before_step_change: () => true });
    asyncWizard.init();
    check(linear.root.getAttribute('data-wz-load') === 'true', 'async mode without branching still works');
    check(typeof asyncWizard.getBranchState === 'undefined'
        && typeof asyncWizard.exportBranchDraft === 'undefined', 'linear wizard has no branch API');

    // --- routing through the person/company graph ---
    const { f, w } = setup(fixture, Wizard);
    const state = () => w.getBranchState();
    check(ids(state().path) === ids(['kind', 'person', 'review']), 'default edge routes to person');
    check(state().current === 'kind' && state().completed.length === 0, 'starts on start step');
    check(navItems(f).length === 3, 'nav renders only current path');
    const snapshotCopy = state();
    snapshotCopy.path.push('ghost');
    snapshotCopy.completed.push('ghost');
    check(state().path.length === 3 && state().completed.length === 0, 'branch state is an independent copy');

    const events = [];
    ['wz.btn.next', 'wz.btn.prev', 'wz.nav.forward', 'wz.nav.backward', 'wz.error']
        .forEach((type) => f.root.addEventListener(type, () => events.push(type)));

    await f.click(f.button('next'));
    check(state().current === 'kind' && events.includes('wz.error'), 'empty required region blocks next');

    f.fields.region.value = 'north';
    await f.click(f.button('next'));
    check(state().current === 'person' && ids(state().completed) === ids(['kind']), 'next records completion');
    check(events.includes('wz.btn.next'), 'next button event fired');

    await f.click(f.button('prev'));
    check(state().current === 'kind' && events.includes('wz.btn.prev'), 'prev ignores empty required on person');
    await f.click(f.button('next'));

    f.fields.personName.value = 'Ada';
    f.fields.personId.value = 'P-1';
    await f.click(f.button('next'));
    check(state().current === 'review' && ids(state().completed) === ids(['kind', 'person']), 'person step completed');

    await f.click(navItems(f)[0]);
    check(state().current === 'kind' && events.includes('wz.nav.backward'), 'nav backward event');
    await f.click(navItems(f)[2]);
    check(state().current === 'review' && events.includes('wz.nav.forward'), 'nav forward to first incomplete');

    // --- switch branch: person -> company ---
    await f.click(navItems(f)[0]);
    f.fields.kind.value = 'company';
    fire(f, 'kind', 'change');
    check(ids(state().path) === ids(['kind', 'company', 'review']), 'path recomputed through company');
    check(state().completed.length === 0, 'branch switch revokes completions including shared review');
    check(navItems(f).length === 3, 'nav follows the new path');

    await f.click(navItems(f)[2]);
    check(state().current === 'kind', 'nav cannot skip incomplete steps');

    await f.click(f.button('next'));
    check(state().current === 'company', 'next follows new branch');
    await f.click(f.button('next'));
    check(state().current === 'company', 'empty company required blocks next');

    check(f.fields.personName.value === 'Ada', 'old branch values retained');
    const projection = w.getBranchValues();
    check(!('personName' in projection) && !('personId' in projection), 'old branch excluded from values');
    check(projection.kind === 'company' && projection.region === 'north', 'current path values projected');

    f.fields.companyName.value = 'Acme';
    f.fields.companyReg.value = 'C-9';
    await f.click(f.button('next'));
    check(state().current === 'review', 'company step completed');
    f.fields.email.value = 'a@b.c';

    let submits = 0;
    let submitEvent = null;
    f.root.addEventListener('wz.form.submit', (event) => {
        submits += 1;
        submitEvent = event;
    });
    await f.click(f.button('finish'));
    check(submits === 1, 'finish submits once');
    check(submitEvent instanceof CustomEvent, 'submit is a CustomEvent');
    check(submitEvent.detail.values.companyName === 'Acme', 'submitted values include company');
    check(!('personName' in submitEvent.detail.values), 'same-name person field excluded from submit');
    check(f.fields.personName.name === 'applicant' && f.fields.companyName.name === 'applicant',
        'branches share field name');

    // --- two independent wizards in one document ---
    const f2 = fixture.create(makeSteps(), f.document);
    f2.root.classList.add('wizard-b');
    f2.fields.vipCode.setAttribute('data-require-if', 'personVip:yes');
    const w2 = new Wizard({ wz_class: '.wizard-b', branching: makeBranching(), highlight: false });
    w2.init();
    const before = ids(state().path) + state().current + ids(state().completed);
    f2.fields.region.value = 'south';
    await f2.click(f2.button('next'));
    check(ids(w2.getBranchState().completed) === ids(['kind']), 'second wizard tracks own completion');
    check(w2.getBranchState().current === 'person', 'second wizard keeps own position');
    check(ids(state().path) + state().current + ids(state().completed) === before,
        'first wizard unaffected by second');
    check(w2.getBranchValues().region === 'south' && w.getBranchValues().region === 'north',
        'independent field values');
}

async function invalidation({ Wizard, fixture, check }) {
    const { f, w } = setup(fixture, Wizard);
    const state = () => w.getBranchState();
    let submits = 0;
    f.root.addEventListener('wz.form.submit', () => {
        submits += 1;
    });

    // complete the person path fully
    f.fields.region.value = 'north';
    await f.click(f.button('next'));
    f.fields.personName.value = 'Ada';
    f.fields.personId.value = 'P-1';
    await f.click(f.button('next'));
    f.fields.email.value = 'a@b.c';
    await f.click(f.button('finish'));
    check(submits === 1 && ids(state().completed) === ids(['kind', 'person', 'review']), 'person path completed');

    // region steers no edge but review dependsOn references it
    await f.click(navItems(f)[0]);
    check(state().current === 'kind', 'nav back to kind');
    f.fields.region.value = 'south';
    fire(f, 'region');
    check(ids(state().path) === ids(['kind', 'person', 'review']), 'region change keeps path');
    check(ids(state().completed) === ids(['person']), 'region change revokes kind and review only');

    await f.click(navItems(f)[2]);
    check(state().current === 'kind', 'nav cannot skip revoked steps');
    await f.click(navItems(f)[1]);
    check(state().current === 'kind', 'nav cannot reach a completed step past the hole');

    // re-dispatching an unchanged value keeps completions
    await f.click(f.button('next'));
    check(ids(state().completed) === ids(['kind', 'person']), 'kind re-completed');
    fire(f, 'region');
    fire(f, 'region', 'change');
    check(ids(state().completed) === ids(['kind', 'person']), 'unchanged value events keep completions');

    // review has to be completed again before it submits
    await f.click(navItems(f)[2]);
    check(state().current === 'review', 'nav to first incomplete step');
    await f.click(f.button('finish'));
    check(submits === 2, 'review re-completed and submitted');

    // switching answers away and back never revives completions
    f.fields.kind.value = 'company';
    fire(f, 'kind', 'change');
    check(ids(state().path) === ids(['kind', 'company', 'review']), 'switched to company');
    check(state().completed.length === 0, 'switch clears completions');
    f.fields.kind.value = 'person';
    fire(f, 'kind', 'change');
    check(ids(state().path) === ids(['kind', 'person', 'review']), 'switched back to person');
    check(state().completed.length === 0, 'old completions are not revived');
    check(f.fields.personName.value === 'Ada', 'old branch values still retained');

    // current step loses reachability -> stop at first incomplete step
    await f.click(navItems(f)[0]);
    await f.click(f.button('next'));
    check(state().current === 'person', 'walking the path again');
    f.fields.kind.value = 'company';
    fire(f, 'kind', 'change');
    check(ids(state().path) === ids(['kind', 'company', 'review']), 'path switched under current step');
    check(state().current === 'kind', 'unreachable current stops at first incomplete step');

    // conditional required: dependency on the current path
    const onPath = setup(fixture, Wizard);
    onPath.f.fields.region.value = 'north';
    onPath.f.fields.personVip.value = 'yes';
    fire(onPath.f, 'personVip');
    await onPath.f.click(onPath.f.button('next'));
    onPath.f.fields.personName.value = 'Ada';
    onPath.f.fields.personId.value = 'P-1';
    await onPath.f.click(onPath.f.button('next'));
    onPath.f.fields.email.value = 'a@b.c';
    let onPathSubmits = 0;
    onPath.f.root.addEventListener('wz.form.submit', () => {
        onPathSubmits += 1;
    });
    await onPath.f.click(onPath.f.button('finish'));
    check(onPathSubmits === 0 && onPath.w.getBranchState().current === 'review',
        'require-if with on-path dependency blocks finish');
    onPath.f.fields.vipCode.value = 'V-1';
    await onPath.f.click(onPath.f.button('finish'));
    check(onPathSubmits === 1, 'require-if satisfied submits');

    // conditional required: dependency off the current path is treated as unmet
    const offPath = setup(fixture, Wizard);
    offPath.f.fields.kind.value = 'company';
    fire(offPath.f, 'kind', 'change');
    offPath.f.fields.region.value = 'north';
    await offPath.f.click(offPath.f.button('next'));
    offPath.f.fields.companyName.value = 'Acme';
    offPath.f.fields.companyReg.value = 'C-9';
    await offPath.f.click(offPath.f.button('next'));
    offPath.f.fields.email.value = 'a@b.c';
    offPath.f.fields.personVip.value = 'yes';
    let offPathSubmits = 0;
    offPath.f.root.addEventListener('wz.form.submit', () => {
        offPathSubmits += 1;
    });
    await offPath.f.click(offPath.f.button('finish'));
    check(offPathSubmits === 1, 'off-path require-if dependency treated as unmet');

    // finish re-checks required values across the whole current path
    const recheck = setup(fixture, Wizard);
    recheck.f.fields.region.value = 'north';
    await recheck.f.click(recheck.f.button('next'));
    recheck.f.fields.personName.value = 'Ada';
    recheck.f.fields.personId.value = 'P-1';
    await recheck.f.click(recheck.f.button('next'));
    recheck.f.fields.email.value = 'a@b.c';
    let recheckSubmits = 0;
    recheck.f.root.addEventListener('wz.form.submit', () => {
        recheckSubmits += 1;
    });
    recheck.f.fields.region.value = '';
    await recheck.f.click(recheck.f.button('finish'));
    check(recheckSubmits === 0 && recheck.w.getBranchState().current === 'kind',
        'finish re-checks required values across the path');
    recheck.f.fields.region.value = 'north';
    await recheck.f.click(recheck.f.button('next'));
    await recheck.f.click(recheck.f.button('next'));
    await recheck.f.click(recheck.f.button('finish'));
    check(recheckSubmits === 1, 'finish submits once the whole path is valid');
}

async function draft({ Wizard, fixture, check }) {
    const { f, w } = setup(fixture, Wizard);
    const state = () => w.getBranchState();

    f.fields.region.value = 'north';
    await f.click(f.button('next'));
    f.fields.personName.value = 'Ada';
    f.fields.personId.value = 'P-1';
    await f.click(f.button('next'));
    f.fields.email.value = 'a@b.c';
    check(state().current === 'review' && ids(state().completed) === ids(['kind', 'person']), 'ready to export');

    const draftSnapshot = w.exportBranchDraft();
    check(draftSnapshot.version === 1 && draftSnapshot.current === 'review', 'draft shape');
    check(ids(Object.keys(draftSnapshot.values).sort()) === ids(
        ['companyName', 'companyReg', 'email', 'kind', 'personId', 'personName', 'personVip', 'region', 'vipCode']
    ), 'draft values cover every field id');
    check(ids(Object.keys(draftSnapshot.completed).sort()) === ids(['kind', 'person']), 'draft completed keys');
    check(ids(draftSnapshot.completed.kind.prefix) === ids(['kind'])
        && draftSnapshot.completed.kind.dependencies.region === 'north',
    'completion record carries prefix and dependencies');

    // the exported object and the wizard do not mutate each other
    f.fields.personName.value = 'Changed';
    check(draftSnapshot.values.personName === 'Ada', 'snapshot isolated from later edits');
    draftSnapshot.values.personName = 'Tampered';
    check(f.fields.personName.value === 'Changed', 'editing snapshot does not touch wizard');
    draftSnapshot.values.personName = 'Ada';

    const round = JSON.parse(JSON.stringify(draftSnapshot));

    // scramble the wizard, then restore from the JSON round-trip
    f.fields.kind.value = 'company';
    fire(f, 'kind', 'change');
    f.fields.personName.value = '';
    f.fields.region.value = '';
    check(ids(state().path) === ids(['kind', 'company', 'review']), 'wizard scrambled');

    let inputEvents = 0;
    let submitEvents = 0;
    f.root.addEventListener('input', () => {
        inputEvents += 1;
    });
    f.root.addEventListener('wz.form.submit', () => {
        submitEvents += 1;
    });
    check(w.importBranchDraft(round) === true, 'import succeeds');
    check(inputEvents === 0 && submitEvents === 0, 'import fires no user or submit events');
    check(ids(state().path) === ids(['kind', 'person', 'review']), 'path recomputed from restored values');
    check(state().current === 'review' && ids(state().completed) === ids(['kind', 'person']),
        'position and completions restored');
    check(f.fields.personName.value === 'Ada' && f.fields.region.value === 'north', 'field values restored by id');
    check(f.fields.companyName.value === '', 'off-branch values round-trip by id');

    let submitted = null;
    f.root.addEventListener('wz.form.submit', (event) => {
        submitted = event.detail.values;
    });
    await f.click(f.button('finish'));
    check(submitted && submitted.personName === 'Ada' && !('companyName' in submitted),
        'restored wizard submits the path projection');

    // atomic rejection: invalid snapshots change nothing
    const beforeState = JSON.stringify(state());
    const beforeValue = f.fields.personName.value;
    const reject = (snapshot, message) => {
        check(w.importBranchDraft(snapshot) === false, message);
        check(JSON.stringify(state()) === beforeState && f.fields.personName.value === beforeValue,
            'atomic: ' + message);
    };
    reject(null, 'null rejected');
    reject({ ...round, version: 2 }, 'wrong version rejected');
    reject({ ...round, values: { ...round.values, ghost: 'x' } }, 'extra field identity rejected');
    const missing = { ...round, values: { ...round.values } };
    delete missing.values.email;
    reject(missing, 'missing field identity rejected');
    reject({ ...round, values: { ...round.values, email: 42 } }, 'non-string value rejected');
    reject({ ...round, current: 'ghost' }, 'unknown current step rejected');
    reject({ ...round, completed: { ghost: { prefix: [], dependencies: {} } } }, 'unknown completed step rejected');
    reject({ ...round, completed: { kind: { prefix: 'kind', dependencies: {} } } }, 'malformed record rejected');

    // completion records survive only when prefix, dependencies and required checks match
    const tamperedPrefix = JSON.parse(JSON.stringify(round));
    tamperedPrefix.completed.person.prefix = ['kind', 'company', 'person'];
    check(w.importBranchDraft(tamperedPrefix) === true, 'tampered prefix still imports');
    check(ids(state().completed) === ids(['kind']), 'record with stale prefix dropped');
    check(state().current === 'person', 'saved position clamped to first incomplete step');

    const tamperedDeps = JSON.parse(JSON.stringify(round));
    tamperedDeps.completed.kind.dependencies.region = 'east';
    check(w.importBranchDraft(tamperedDeps) === true, 'tampered dependencies still import');
    check(ids(state().completed) === ids(['person']), 'record with stale dependency dropped');
    check(state().current === 'kind', 'navigation limited by consecutive valid prefix');

    const emptiedRequired = JSON.parse(JSON.stringify(round));
    emptiedRequired.values.personId = '';
    check(w.importBranchDraft(emptiedRequired) === true, 'emptied required still imports');
    check(ids(state().completed) === ids(['kind']), 'record failing required check dropped');

    // DOM reorder keeps identity, path and draft ownership
    const content = f.content;
    const section = (id) => content.querySelector(`[data-id="${id}"]`);
    ['company', 'review', 'kind', 'person'].forEach((id) => content.appendChild(section(id)));
    section('kind').appendChild(f.fields.kind);
    w.update();
    check(w.importBranchDraft(round) === true, 'import after DOM reorder');
    check(ids(state().path) === ids(['kind', 'person', 'review']) && state().current === 'review',
        'same path after reorder');
    check(f.fields.personName.value === 'Ada' && f.fields.region.value === 'north',
        'draft lands on same fields after reorder');
    check(w.getBranchValues().personName === 'Ada', 'projection follows identity not DOM order');
}

async function run({ Wizard, fixture, group, check }) {
    await group('routing', () => routing({ Wizard, fixture, check }));
    await group('invalidation', () => invalidation({ Wizard, fixture, check }));
    await group('draft', () => draft({ Wizard, fixture, check }));
}

module.exports = { run };
