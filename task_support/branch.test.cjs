'use strict';
// Real-behavior assertions for the branching Wizard mode.
// Loaded by task_support/run.cjs target together with the Node TS loader.

const CANONICAL_CONFIG = {
    start: 'kind',
    steps: [
        {
            id: 'kind',
            dependsOn: ['kind'],
            next: [
                { to: 'person', when: { field: 'kind', equals: 'person' } },
                { to: 'company', when: { field: 'kind', equals: 'company' } },
                { to: null }
            ]
        },
        { id: 'person', dependsOn: ['personName', 'personId'], next: [{ to: 'review' }] },
        { id: 'company', dependsOn: ['companyName', 'creditCode', 'region'], next: [{ to: 'review' }] },
        { id: 'review', dependsOn: ['reviewConfirm', 'region'], next: [{ to: null }] }
    ]
};

const ALL_FIELD_IDS = [
    'kind',
    'personName',
    'personId',
    'companyName',
    'creditCode',
    'region',
    'reviewConfirm'
];

const json = (value) => JSON.stringify(value);
const tick = () => new Promise((resolve) => setImmediate(resolve));

function populateCanonical(doc, root, extra = {}) {
    const content = doc.createElement('div');
    content.classList.add('wizard-content');
    root.appendChild(content);

    const fields = {};
    const stepEls = {};

    const addStep = (id, title) => {
        const section = doc.createElement('section');
        section.classList.add('wizard-step');
        section.setAttribute('data-id', id);
        section.setAttribute('data-wz-title', title);
        content.appendChild(section);
        stepEls[id] = section;
        return section;
    };

    const addField = (stepId, spec) => {
        const el = doc.createElement(spec.tag || 'input');
        el.setAttribute('data-field-id', spec.id);
        if (spec.name !== undefined) el.setAttribute('name', spec.name);
        if (spec.type) el.setAttribute('type', spec.type);
        if (spec.required) el.setAttribute('required', '');
        if (spec.requireIf) el.setAttribute('data-require-if', spec.requireIf);
        if (spec.value !== undefined) el.value = spec.value;
        if (spec.tag === 'select' && Array.isArray(spec.options)) {
            spec.options.forEach((option) => {
                const opt = doc.createElement('option');
                opt.setAttribute('value', option.value);
                opt.textContent = option.label !== undefined ? option.label : option.value;
                el.appendChild(opt);
            });
        }
        stepEls[stepId].appendChild(el);
        fields[spec.id] = el;
        return el;
    };

    addStep('kind', '选择申请类型');
    addField('kind', {
        id: 'kind', tag: 'select', name: 'kind', required: true,
        options: [{ value: '' }, { value: 'person', label: '个人' }, { value: 'company', label: '机构' }]
    });

    addStep('person', '个人信息');
    addField('person', { id: 'personName', name: 'applicant', required: true });
    addField('person', { id: 'personId', name: 'personId', required: true });

    addStep('company', '机构信息');
    addField('company', { id: 'companyName', name: 'applicant', required: true });
    addField('company', { id: 'creditCode', name: 'creditCode', required: true });
    addField('company', {
        id: 'region', tag: 'select', name: 'region', required: true,
        options: [{ value: '' }, { value: 'east', label: '华东' }, { value: 'north', label: '华北' }, { value: 'south', label: '华南' }, { value: 'west', label: '西部' }]
    });

    addStep('review', '确认提交');
    addField('review', {
        id: 'reviewConfirm', tag: 'select', name: 'reviewConfirm', required: true,
        options: [{ value: '' }, { value: 'yes', label: '信息无误' }]
    });
    if (extra.reviewCode) {
        addField('review', { id: 'reviewCode', name: 'reviewCode', requireIf: 'personName:Ada' });
    }

    return { content, fields, stepEls };
}

function makeApi(root, fields, stepEls) {
    const events = {};
    const track = (name) => {
        const list = [];
        events[name] = list;
        root.addEventListener(name, (event) => list.push(event));
        return list;
    };
    ['wz.btn.next', 'wz.btn.prev', 'wz.nav.forward', 'wz.nav.backward', 'wz.form.submit', 'wz.error', 'wz.reset']
        .forEach(track);

    return {
        root, fields, stepEls, events,
        async click(el) {
            el.dispatchEvent(new Event('click', { bubbles: true, cancelable: true }));
            await tick();
        },
        async wait(ms = 2) {
            for (let i = 0; i < ms; i += 1) await tick();
        },
        set(id, value, type = 'change') {
            const field = fields[id];
            field.value = value;
            field.dispatchEvent(new Event(type, { bubbles: true, cancelable: true }));
        },
        dispatch(id, type) {
            fields[id].dispatchEvent(new Event(type, { bubbles: true, cancelable: true }));
        },
        button(kind) {
            return root.querySelector(`.wizard-buttons .${kind}`);
        },
        navItem(id) {
            return root.querySelector(`.wizard-nav .wizard-step[data-step-id="${id}"]`);
        },
        navIds() {
            return Array.from(root.querySelectorAll('.wizard-nav .wizard-step')).map((node) => node.getAttribute('data-step-id'));
        },
        submitValues() {
            return events['wz.form.submit'].map((event) => event.detail.values);
        },
        errorDetails() {
            return events['wz.error'].map((event) => event.detail);
        }
    };
}

function buildEnv(fixture, options = {}) {
    const doc = fixture.install();
    const root = doc.createElement('form');
    root.classList.add('wizard');
    root.classList.add(options.rootClass || 'branch-app');
    doc.appendChild(root);
    const tree = options.raw ? { content: null, fields: {}, stepEls: {} } : populateCanonical(doc, root, options);
    if (options.rawContent) {
        tree.content = doc.createElement('div');
        tree.content.classList.add('wizard-content');
        root.appendChild(tree.content);
    }
    const api = makeApi(root, tree.fields, tree.stepEls);
    api.doc = doc;
    api.content = tree.content;
    return api;
}

function buildMinimalEnv(fixture) {
    const env = buildEnv(fixture, { raw: true, rawContent: true, rootClass: 'minimal-root' });
    const doc = env.doc;
    const section = doc.createElement('section');
    section.classList.add('wizard-step');
    section.setAttribute('data-id', 'kind');
    const input = doc.createElement('input');
    input.setAttribute('data-field-id', 'kind');
    input.setAttribute('name', 'kind');
    input.setAttribute('required', '');
    section.appendChild(input);
    env.content.appendChild(section);
    env.fields.kind = input;
    env.stepEls.kind = section;
    return env;
}

function startWizard(Wizard, env, options = {}) {
    const wizard = new Wizard({
        highlight: false,
        wz_class: options.wzClass || '.branch-app',
        branching: options.config || CANONICAL_CONFIG,
        ...(options.wizardOptions || {})
    });
    wizard.init();
    return wizard;
}

function expectThrow(check, fn, fragment) {
    let error = null;
    try {
        fn();
    } catch (caught) {
        error = caught;
    }
    check(Boolean(error), `expected init/configuration to throw${fragment ? ` matching ${fragment}` : ''}`);
    if (error && fragment) {
        check(String(error.message).includes(fragment), `error message "${error.message}" should contain "${fragment}"`);
    }
    return error;
}

async function runRouting({ Wizard, fixture, group, check }) {
    await group('routing', async () => {
        // --- initial path is start only while the edge field is empty ---
        const env = buildEnv(fixture);
        const w = startWizard(Wizard, env);
        check(typeof w.getBranchState === 'function' && typeof w.exportBranchDraft === 'function'
            && typeof w.importBranchDraft === 'function' && typeof w.getBranchValues === 'function',
            'branch API methods are exposed on the branching instance');
        let state = w.getBranchState();
        check(json(state) === json({ path: ['kind'], current: 'kind', completed: [] }), 'initial branch state is start-only path');
        check(json(w.getBranchValues()) === json({ kind: '' }), 'initial path projection only contains start field');
        check(json(env.navIds()) === json(['kind']), 'nav renders only the current path');
        check(env.button('next').hasAttribute('disabled'), 'next disabled on sole/last page');
        check(env.button('finish').style.display === 'block', 'finish visible on last page');
        check(env.button('prev').hasAttribute('disabled'), 'prev disabled at path start');

        // --- selecting person expands the path; nav/buttons follow it ---
        env.set('kind', 'person');
        state = w.getBranchState();
        check(json(state.path) === json(['kind', 'person', 'review']), 'person edge selected by strict string compare');
        check(state.current === 'kind', 'current stays on the edge page after value change');
        check(json(env.navIds()) === json(['kind', 'person', 'review']), 'nav rebuilt for person path');
        check(!env.button('next').hasAttribute('disabled'), 'next enabled after path grows');
        check(env.button('finish').style.display === 'none', 'finish hidden before last page');

        // Before any completion, nav cannot jump past the first unfinished step.
        check(env.navItem('person').getAttribute('data-locked') === 'true', 'future nav step is locked behind the start page');
        await env.click(env.navItem('person'));
        check(w.getBranchState().current === 'kind', 'locked nav click clamps to first unfinished kind');
        check(env.events['wz.nav.forward'].length === 0, 'clamped no-op does not dispatch nav.forward');

        // --- button next validates and records the start page ---
        const nextEvents = env.events['wz.btn.next'].length;
        await env.click(env.button('next'));
        check(w.getBranchState().current === 'person', 'kind next advances to person');
        check(env.events['wz.btn.next'].length === nextEvents + 1, 'wz.btn.next event dispatched');
        check(json(w.getBranchState().completed) === json(['kind']), 'kind recorded completed');

        // --- nav events walk the completed prefix and the first unfinished step ---
        const forwardBefore = env.events['wz.nav.forward'].length;
        const backwardBefore = env.events['wz.nav.backward'].length;
        await env.click(env.navItem('kind'));
        check(w.getBranchState().current === 'kind', 'nav back to completed prefix step');
        check(env.events['wz.nav.backward'].length === backwardBefore + 1, 'nav.backward event dispatched');
        await env.click(env.navItem('person'));
        check(w.getBranchState().current === 'person', 'nav forward reaches first unfinished step');
        check(env.events['wz.nav.forward'].length === forwardBefore + 1, 'nav.forward event dispatched');
        check(env.navItem('review').getAttribute('data-locked') === 'true', 'review still locked while person unfinished');
        await env.click(env.navItem('review'));
        check(w.getBranchState().current === 'person', 'nav cannot skip the unfinished person hole');

        // --- empty required blocks the current page next ---
        const errorCount = env.events['wz.error'].length;
        await env.click(env.button('next'));
        check(w.getBranchState().current === 'person', 'empty required person page blocks next');
        check(env.events['wz.error'].length === errorCount + 1, 'wz.error dispatched on invalid next');
        check(env.errorDetails().at(-1).target.length === 2, 'both empty person fields targeted');
        check(json(w.getBranchState().completed) === json(['kind']), 'invalid page is not marked completed');

        env.set('personName', 'Ada');
        env.set('personId', 'P-1');
        await env.click(env.button('next'));
        check(w.getBranchState().current === 'review', 'valid person page advances to review');
        check(json(w.getBranchState().completed) === json(['kind', 'person']), 'person completion recorded with receipt');

        // --- Prev ignores the current page's required errors ---
        await env.click(env.button('finish'));
        check(env.events['wz.form.submit'].length === 0, 'finish blocked while review confirm empty');
        check(w.getBranchState().current === 'review', 'still on review after blocked finish');
        const prevEvents = env.events['wz.btn.prev'].length;
        await env.click(env.button('prev'));
        check(w.getBranchState().current === 'person', 'prev leaves review despite its empty required select');
        check(env.events['wz.btn.prev'].length === prevEvents + 1, 'wz.btn.prev event dispatched');
        await env.click(env.button('prev'));
        check(w.getBranchState().current === 'kind', 'prev walks path prefix');
        const prevAtStart = env.events['wz.btn.prev'].length;
        await env.click(env.button('prev'));
        check(w.getBranchState().current === 'kind', 'prev at start does not move');
        check(env.events['wz.btn.prev'].length === prevAtStart, 'disabled prev at start dispatches nothing');

        // --- config validation and atomic rejection before DOM mutation ---
        const atomic = buildEnv(fixture, { rootClass: 'atomic-root' });
        atomic.root.classList.remove('wizard');
        const badCycle = {
            start: 'a',
            steps: [
                { id: 'a', dependsOn: [], next: [{ to: 'b' }] },
                { id: 'b', dependsOn: [], next: [{ to: 'a' }] }
            ]
        };
        expectThrow(check, () => startWizard(Wizard, atomic, { wzClass: '.atomic-root', config: badCycle }), 'cycle');
        check(atomic.root.getAttribute('data-wz-load') === null, 'failed init does not mark root loaded');
        check(!atomic.root.classList.contains('wizard'), 'failed init adds no structural classes');
        check(atomic.root.querySelector('.wizard-nav') === null, 'failed init builds no nav');
        check(atomic.root.querySelector('.wizard-buttons') === null, 'failed init builds no buttons');

        const unreachable = {
            start: 'kind',
            steps: [
                { id: 'kind', dependsOn: ['kind'], next: [{ to: 'person' }] },
                { id: 'person', dependsOn: ['personName'], next: [{ to: null }] },
                { id: 'orphan', dependsOn: [], next: [{ to: null }] }
            ]
        };
        expectThrow(check, () => startWizard(Wizard, buildEnv(fixture), { config: unreachable }), 'reachable');

        const noDefault = {
            start: 'kind',
            steps: [
                { id: 'kind', dependsOn: ['kind'], next: [{ to: 'person', when: { field: 'kind', equals: 'x' } }] },
                { id: 'person', dependsOn: ['personName'], next: [{ to: null }] }
            ]
        };
        expectThrow(check, () => startWizard(Wizard, buildEnv(fixture), { config: noDefault }), 'default edge');

        const missingStepRef = {
            start: 'kind',
            steps: [{ id: 'kind', dependsOn: ['kind'], next: [{ to: 'ghost' }] }]
        };
        expectThrow(check, () => startWizard(Wizard, buildMinimalEnv(fixture), { wzClass: '.minimal-root', config: missingStepRef }), 'unknown step');

        const missingFieldRef = {
            start: 'kind',
            steps: [{ id: 'kind', dependsOn: ['kind'], next: [{ to: null, when: { field: 'nope', equals: 'x' } }] }]
        };
        expectThrow(check, () => startWizard(Wizard, buildMinimalEnv(fixture), { wzClass: '.minimal-root', config: missingFieldRef }), 'unknown field');

        const conflictEnv = buildEnv(fixture);
        const conflictWizard = new Wizard({
            highlight: false,
            wz_class: '.branch-app',
            branching: CANONICAL_CONFIG,
            before_step_change: () => true
        });
        expectThrow(check, () => conflictWizard.init(), 'before_step_change');
        check(conflictEnv.root.getAttribute('data-wz-load') === null, 'conflict rejection leaves DOM uninitialized');

        // --- other form controls inside a step are explicitly rejected ---
        const controlEnv = buildEnv(fixture, { raw: true, rawContent: true, rootClass: 'control-root' });
        const controlSection = controlEnv.doc.createElement('section');
        controlSection.classList.add('wizard-step');
        controlSection.setAttribute('data-id', 'kind');
        const checkbox = controlEnv.doc.createElement('input');
        checkbox.setAttribute('data-field-id', 'cb');
        checkbox.setAttribute('type', 'checkbox');
        controlSection.appendChild(checkbox);
        controlEnv.content.appendChild(controlSection);
        const controlConfig = { start: 'kind', steps: [{ id: 'kind', dependsOn: ['cb'], next: [{ to: null }] }] };
        expectThrow(check, () => startWizard(Wizard, controlEnv, { wzClass: '.control-root', config: controlConfig }), 'unsupported form control');
        check(controlEnv.root.getAttribute('data-wz-load') === null && controlEnv.root.querySelector('.wizard-nav') === null,
            'unsupported control rejection is atomic');

        // --- duplicate data-field-id across controls is rejected ---
        const dupEnv = buildEnv(fixture, { raw: true, rawContent: true, rootClass: 'dup-root' });
        const dupSection = dupEnv.doc.createElement('section');
        dupSection.classList.add('wizard-step');
        dupSection.setAttribute('data-id', 'kind');
        ['dup', 'dup'].forEach((fid) => {
            const input = dupEnv.doc.createElement('input');
            input.setAttribute('data-field-id', fid);
            dupSection.appendChild(input);
        });
        dupEnv.content.appendChild(dupSection);
        const dupConfig = { start: 'kind', steps: [{ id: 'kind', dependsOn: ['dup'], next: [{ to: null }] }] };
        expectThrow(check, () => startWizard(Wizard, dupEnv, { wzClass: '.dup-root', config: dupConfig }), 'duplicate data-field-id');

        // --- original async before_step_change mode still works without branching ---
        fixture.install();
        const linear = fixture.create();
        let hookCalls = 0;
        const linearWizard = new Wizard({
            highlight: false,
            before_step_change: async (context) => {
                hookCalls += 1;
                if (context.trigger === 'next' && hookCalls === 1) return false;
                return true;
            }
        });
        linearWizard.init();
        linear.fields.first.value = 'Ada';
        await linear.click(linear.button('next'));
        await tick();
        check(linearWizard.getCurrentStep() === 0, 'async before_step_change can block linear navigation');
        await linear.click(linear.button('next'));
        await tick();
        check(linearWizard.getCurrentStep() === 1, 'async before_step_change allows navigation afterwards');
        check(typeof linearWizard.getBranchState === 'undefined' && typeof linearWizard.exportBranchDraft === 'undefined',
            'non-branching instances keep the original API surface');

        // --- data-require-if honors path membership ---
        const reqEnv = buildEnv(fixture, { reviewCode: true });
        const reqConfig = {
            ...CANONICAL_CONFIG,
            steps: CANONICAL_CONFIG.steps.map((step) => step.id === 'review'
                ? { ...step, dependsOn: ['reviewConfirm', 'region', 'reviewCode'] }
                : step)
        };
        const reqW = startWizard(Wizard, reqEnv, { config: reqConfig });
        reqEnv.set('kind', 'person');
        await reqEnv.click(reqEnv.button('next'));
        reqEnv.set('personName', 'Bob');
        reqEnv.set('personId', 'P-9');
        await reqEnv.click(reqEnv.button('next'));
        reqEnv.set('reviewConfirm', 'yes');
        await reqEnv.click(reqEnv.button('finish'));
        check(reqEnv.events['wz.form.submit'].length === 1, 'require-if unmet (value mismatch) does not require reviewCode');

        const reqEnv2 = buildEnv(fixture, { reviewCode: true });
        const reqW2 = startWizard(Wizard, reqEnv2, { config: reqConfig });
        reqEnv2.set('kind', 'person');
        await reqEnv2.click(reqEnv2.button('next'));
        reqEnv2.set('personName', 'Ada');
        reqEnv2.set('personId', 'P-9');
        await reqEnv2.click(reqEnv2.button('next'));
        reqEnv2.set('reviewConfirm', 'yes');
        await reqEnv2.click(reqEnv2.button('finish'));
        check(reqEnv2.events['wz.form.submit'].length === 0, 'require-if met on current path blocks empty conditional field');
        check(reqEnv2.errorDetails().at(-1).target.includes(reqEnv2.fields.reviewCode), 'conditional field is the invalid target');
        reqEnv2.set('reviewCode', 'CODE');
        await reqEnv2.click(reqEnv2.button('finish'));
        check(reqEnv2.events['wz.form.submit'].length === 1, 'conditional field filled allows submit');

        const offPathEnv = buildEnv(fixture, { reviewCode: true });
        const offPathW = startWizard(Wizard, offPathEnv, { config: reqConfig });
        offPathEnv.fields.personName.value = 'Ada'; // dormant person branch value retained in DOM
        offPathEnv.set('kind', 'company');
        await offPathEnv.click(offPathEnv.button('next'));
        offPathEnv.set('companyName', 'Co');
        offPathEnv.set('creditCode', 'C');
        offPathEnv.set('region', 'east');
        await offPathEnv.click(offPathEnv.button('next'));
        offPathEnv.set('reviewConfirm', 'yes');
        await offPathEnv.click(offPathEnv.button('finish'));
        check(offPathEnv.events['wz.form.submit'].length === 1, 'require-if dependency on off-path branch is treated as unmet');
        check(!('personName' in offPathEnv.submitValues().at(-1)), 'off-path dependency field absent from submit projection');

        // --- two independent branching wizards in one document ---
        fixture.install();
        const doc = global.document;
        const rootA = doc.createElement('form');
        rootA.classList.add('wizard', 'branch-a');
        doc.appendChild(rootA);
        const treeA = populateCanonical(doc, rootA);
        const apiA = makeApi(rootA, treeA.fields, treeA.stepEls);
        const rootB = doc.createElement('form');
        rootB.classList.add('wizard', 'branch-b');
        doc.appendChild(rootB);
        const treeB = populateCanonical(doc, rootB);
        const apiB = makeApi(rootB, treeB.fields, treeB.stepEls);
        const wA = new Wizard({ highlight: false, wz_class: '.branch-a', branching: CANONICAL_CONFIG });
        wA.init();
        const wB = new Wizard({ highlight: false, wz_class: '.branch-b', branching: CANONICAL_CONFIG });
        wB.init();
        apiA.set('kind', 'person');
        check(json(wA.getBranchState().path) === json(['kind', 'person', 'review']), 'wizard A follows person branch');
        check(json(wB.getBranchState().path) === json(['kind']), 'wizard B stays at start independently');
        apiB.set('kind', 'company');
        check(json(wB.getBranchState().path) === json(['kind', 'company', 'review']), 'wizard B follows company branch');
        check(json(wA.getBranchState().path) === json(['kind', 'person', 'review']), 'wizard A unaffected by B');
        const draftA = wA.exportBranchDraft();
        const draftB = wB.exportBranchDraft();
        check(draftA.values.kind === 'person' && draftB.values.kind === 'company', 'two wizards keep independent draft values');
        check(wA.getBranchState().current === 'kind' && wB.getBranchState().current === 'kind', 'two wizards keep independent positions');
    });
}

async function runInvalidation({ Wizard, fixture, group, check }) {
    await group('invalidation', async () => {
        const env = buildEnv(fixture);
        const w = startWizard(Wizard, env);

        // ---- Person path: fill, complete, submit ----
        env.set('kind', 'person');
        check(json(w.getBranchState().path) === json(['kind', 'person', 'review']), 'person path computed');
        await env.click(env.button('next'));
        check(w.getBranchState().current === 'person' && w.getBranchState().completed.includes('kind'), 'kind completed into person');

        await env.click(env.button('next'));
        check(w.getBranchState().current === 'person', 'empty person required blocks forward');
        check(env.errorDetails().length === 1 && env.errorDetails().at(-1).target.length === 2, 'person validation error targets both fields');

        env.set('personName', 'Ada');
        env.set('personId', 'P-1');
        await env.click(env.button('next'));
        check(w.getBranchState().current === 'review', 'person page advances to review');

        await env.click(env.button('finish'));
        check(env.events['wz.form.submit'].length === 0, 'review empty confirm blocks first submit');
        env.set('reviewConfirm', 'yes');
        await env.click(env.button('finish'));
        check(env.events['wz.form.submit'].length === 1, 'person submit succeeds');
        const personValues = env.submitValues().at(-1);
        check(json(personValues) === json({ kind: 'person', personName: 'Ada', personId: 'P-1', reviewConfirm: 'yes' }),
            'person submit detail.values is the path projection');
        check(env.events['wz.form.submit'].at(-1) instanceof CustomEvent, 'submit event is a CustomEvent');
        check(json(w.getBranchState().completed) === json(['kind', 'person', 'review']), 'person path fully completed');

        // ---- Back to kind, switch to company ----
        await env.click(env.button('prev'));
        check(w.getBranchState().current === 'person', 'prev from review to person');
        await env.click(env.button('prev'));
        check(w.getBranchState().current === 'kind', 'prev from person to kind');

        env.set('kind', 'company');
        const switched = w.getBranchState();
        check(json(switched.path) === json(['kind', 'company', 'review']), 'company path computed after reselect');
        check(json(switched.completed) === json([]), 'divergence invalidates both successor sides including shared review');
        check(env.fields.personName.value === 'Ada' && env.fields.personId.value === 'P-1', 'old person inputs retained in DOM');
        check(env.fields.companyName.value === '' && env.fields.region.value === '', 'company inputs start empty');
        check(switched.current === 'kind', 'reachable current page stays put after path change');
        check(json(env.navIds()) === json(['kind', 'company', 'review']), 'nav now presents company path only');

        await env.click(env.button('next'));
        check(w.getBranchState().current === 'company', 'kind re-validated and enters company');
        check(w.getBranchState().completed.includes('kind'), 'kind completion re-recorded');

        // ---- Company empty required blocks; same name as person fields ----
        await env.click(env.button('next'));
        check(w.getBranchState().current === 'company', 'empty company required blocks forward');
        check(env.errorDetails().at(-1).target.map((f) => f.getAttribute('data-field-id')).sort()
            .join(',') === 'companyName,creditCode,region', 'all three empty company fields targeted');
        check(env.fields.companyName.getAttribute('name') === 'applicant'
            && env.fields.personName.getAttribute('name') === 'applicant', 'different branches may share name');

        env.set('companyName', 'Company Ltd');
        env.set('creditCode', '91310000MA1');
        env.set('region', 'east');
        check(env.fields.companyName.value !== env.fields.personName.value, 'same-name controls keep independent values by data-field-id');

        await env.click(env.button('next'));
        check(w.getBranchState().current === 'review', 'completed company page enters review');
        await env.click(env.button('finish'));
        check(env.events['wz.form.submit'].length === 2, 'company submit succeeds');
        const companyValues = env.submitValues().at(-1);
        check(companyValues.kind === 'company' && companyValues.companyName === 'Company Ltd'
            && companyValues.creditCode === '91310000MA1' && companyValues.region === 'east'
            && companyValues.reviewConfirm === 'yes', 'company projection values correct');
        check(!('personName' in companyValues) && !('personId' in companyValues), 'old person fields excluded from current submission');
        check(companyValues.companyName === 'Company Ltd' && env.fields.personName.value === 'Ada',
            'shared name never merges branch values');
        check(json(w.getBranchState().completed) === json(['kind', 'company', 'review']), 'company path fully completed');

        // ---- Edit region: edge-neutral field referenced by review.dependsOn ----
        await env.click(env.button('prev'));
        check(w.getBranchState().current === 'company', 'prev returns to company for region edit');
        env.set('region', 'west');
        const afterRegion = w.getBranchState();
        check(json(afterRegion.path) === json(['kind', 'company', 'review']), 'region edit does not change selected edge');
        check(json(afterRegion.completed) === json(['kind']),
            'region change revokes company and review receipts via dependsOn, keeps kind prefix');

        const stateSnapshot = json(w.getBranchState());
        env.dispatch('region', 'change');
        env.dispatch('region', 'input');
        check(json(w.getBranchState()) === stateSnapshot, 'repeated unchanged events do not clear completion state');

        check(env.navItem('review').getAttribute('data-locked') === 'true', 'review nav locked behind unfinished company');
        await env.click(env.navItem('review'));
        check(w.getBranchState().current === 'company', 'clicking locked review clamps to first unfinished company');

        await env.click(env.button('next'));
        check(w.getBranchState().current === 'review', 'company re-validates and re-completes');
        check(json(w.getBranchState().completed) === json(['kind', 'company']), 'company receipt restored, review still pending');
        check(env.navItem('review').getAttribute('data-locked') === null, 'review nav reachable again');
        await env.click(env.button('finish'));
        check(env.events['wz.form.submit'].length === 3, 'review re-completed and submitted again');
        check(env.submitValues().at(-1).region === 'west', 'resubmit carries edited region');
        check(json(w.getBranchState().completed) === json(['kind', 'company', 'review']), 'company path complete again');

        // ---- Switch back to person: old values visible, no skipping ----
        await env.click(env.button('prev'));
        await env.click(env.button('prev'));
        check(w.getBranchState().current === 'kind', 'back to kind before switching again');
        env.set('kind', 'person');
        const backToPerson = w.getBranchState();
        check(json(backToPerson.path) === json(['kind', 'person', 'review']), 'person path restored');
        check(json(backToPerson.completed) === json([]), 'switching back does not resurrect old receipts');
        check(env.fields.personName.value === 'Ada' && env.fields.personId.value === 'P-1', 'old person values still visible');

        await env.click(env.navItem('review'));
        check(w.getBranchState().current === 'kind', 'locked far nav clamps to first unfinished kind');
        await env.click(env.button('next'));
        check(w.getBranchState().current === 'person' && json(w.getBranchState().completed) === json(['kind']),
            'kind re-walked; person page shows retained values');
        check(env.fields.personName.value === 'Ada', 'retained value present on person page');
        check(env.navItem('review').getAttribute('data-locked') === 'true', 'review still locked while person incomplete');
        await env.click(env.navItem('review'));
        check(w.getBranchState().current === 'person', 'nav cannot skip the unfinished person step');

        await env.click(env.button('next'));
        check(w.getBranchState().current === 'review', 'retained valid person values pass re-validation');
        check(json(w.getBranchState().completed) === json(['kind', 'person']), 'person receipt re-earned through Next');
        check(!w.getBranchState().completed.includes('review'), 'old review completion stays revoked');
        await env.click(env.button('finish'));
        check(env.events['wz.form.submit'].length === 4, 'person path resubmitted after re-walk');
        check(env.submitValues().at(-1).personName === 'Ada', 'retained person value is submitted');
        check(json(w.getBranchState().completed) === json(['kind', 'person', 'review']), 'person path complete after re-walk');

        // ---- A field change on the review page itself revokes only its dependents ----
        env.set('reviewConfirm', '');
        check(json(w.getBranchState().completed) === json(['kind', 'person']),
            'changing review own field revokes review receipt only');
        env.set('reviewConfirm', 'yes');
        check(json(w.getBranchState().completed) === json(['kind', 'person']),
            're-entering the old answer does not auto-restore the revoked review receipt');
        await env.click(env.button('finish'));
        check(env.events['wz.form.submit'].length === 5, 'finish re-completes review and submits');
    });
}

async function runDraft({ Wizard, fixture, group, check }) {
    await group('draft', async () => {
        // ---- Export a realistic mid-review company draft ----
        const env = buildEnv(fixture);
        const w = startWizard(Wizard, env);
        env.set('kind', 'company');
        await env.click(env.button('next'));
        check(w.getBranchState().current === 'company', 'at company page');
        env.set('companyName', 'Draft Co');
        env.set('creditCode', 'C-1');
        env.set('region', 'north');
        await env.click(env.button('next'));
        check(w.getBranchState().current === 'review', 'at review with company completed');
        env.set('reviewConfirm', 'yes');

        const snapshot = w.exportBranchDraft();
        check(snapshot.version === 1, 'snapshot version is 1');
        check(json(Object.keys(snapshot.values).sort()) === json([...ALL_FIELD_IDS].sort()),
            'values map contains every field id across all branches');
        check(snapshot.values.companyName === 'Draft Co' && snapshot.values.kind === 'company'
            && snapshot.values.personName === '', 'all-table values include dormant branch fields');
        check(snapshot.current === 'review', 'snapshot stores current step id');
        check(Boolean(snapshot.completed.kind && snapshot.completed.company) && !snapshot.completed.review,
            'completed keyed by step id with receipts');
        check(json(snapshot.completed.company.prefix) === json(['kind', 'company']), 'receipt prefix is path id array');
        check(snapshot.completed.company.dependencies.region === 'north'
            && snapshot.completed.company.dependencies.companyName === 'Draft Co', 'receipt stores dependsOn values');
        check(json(snapshot.completed.kind.prefix) === json(['kind']), 'kind receipt prefix');

        // ---- Exported object is independent of later edits and of mutation ----
        const snapshotA = w.exportBranchDraft();
        snapshotA.values.kind = 'person';
        snapshotA.completed.kind.prefix.push('tampered');
        const snapshotB = w.exportBranchDraft();
        check(snapshotB.values.kind === 'company', 'export does not alias internal values');
        check(json(snapshotB.completed.kind.prefix) === json(['kind']), 'export does not alias receipt arrays');
        env.set('companyName', 'Later Edit');
        check(w.exportBranchDraft().values.companyName === 'Later Edit', 'new exports reflect subsequent edits');

        // ---- JSON round trip + DOM reorder, then import by id ----
        const roundTrip = JSON.parse(JSON.stringify(snapshot));
        const content = env.content;
        const orderBefore = Array.from(content.children).map((node) => node.getAttribute('data-id'));
        check(json(orderBefore) === json(['kind', 'person', 'company', 'review']), 'canonical DOM order before reorder');
        ['review', 'company', 'person', 'kind'].forEach((id) => content.appendChild(env.stepEls[id]));
        env.stepEls.company.appendChild(env.fields.region);
        env.stepEls.company.appendChild(env.fields.creditCode);
        env.stepEls.company.appendChild(env.fields.companyName);
        const orderAfter = Array.from(content.children).map((node) => node.getAttribute('data-id'));
        check(json(orderAfter) === json(['review', 'company', 'person', 'kind']), 'DOM steps reordered');
        check(env.stepEls.company.querySelectorAll('input,textarea,select').map((f) => f.getAttribute('data-field-id'))
            .join(',') === 'region,creditCode,companyName', 'controls reordered inside step');

        let syntheticInput = 0;
        let syntheticChange = 0;
        env.root.addEventListener('input', () => { syntheticInput += 1; });
        env.root.addEventListener('change', () => { syntheticChange += 1; });

        const imported = w.importBranchDraft(roundTrip);
        check(imported === true, 'valid snapshot imports after DOM reorder');
        check(syntheticInput === 0 && syntheticChange === 0, 'import never dispatches synthetic input/change events');
        check(env.fields.companyName.value === 'Draft Co', 'text value restored by data-field-id after reorder');
        check(env.fields.creditCode.value === 'C-1', 'credit code restored by id');
        check(env.fields.region.value === 'north', 'select value restored by id');
        check(env.fields.kind.value === 'company', 'kind select restored by id');
        check(env.fields.reviewConfirm.value === 'yes', 'review select restored by id');
        check(w.getBranchState().current === 'review', 'current step restored by id even though DOM order changed');
        check(json(w.getBranchState().path) === json(['kind', 'company', 'review']), 'path recomputed from restored values');
        check(json(w.getBranchState().completed) === json(['kind', 'company']), 'matching receipts retained');
        check(env.stepEls.review.classList.contains('active'), 'active highlight follows restored step id');
        check(!env.stepEls.kind.classList.contains('active'), 'other steps lose active class');
        check(json(env.navIds()) === json(['kind', 'company', 'review']), 'nav order follows path, not DOM order');
        check(env.navItem('review').getAttribute('data-locked') === null, 'restored current last page reachable');

        // Importing the same snapshot again is idempotent and event-free.
        const again = w.importBranchDraft(JSON.parse(JSON.stringify(roundTrip)));
        check(again === true && syntheticInput === 0 && syntheticChange === 0, 're-import idempotent without events');

        // ---- Atomic rejection of malformed snapshots ----
        const badEnv = buildEnv(fixture);
        const bw = startWizard(Wizard, badEnv);
        badEnv.set('kind', 'company');
        await badEnv.click(badEnv.button('next'));
        badEnv.set('companyName', 'Bad Co');
        badEnv.set('creditCode', 'C');
        badEnv.set('region', 'east');
        await badEnv.click(badEnv.button('next'));
        const good = bw.exportBranchDraft();
        const frozen = {
            state: json(bw.getBranchState()),
            kind: badEnv.fields.kind.value,
            companyName: badEnv.fields.companyName.value,
            completed: json(bw.getBranchState().completed)
        };
        const missingPerson = JSON.parse(JSON.stringify(good));
        delete missingPerson.values.personName;
        const extraField = JSON.parse(JSON.stringify(good));
        extraField.values['ghost-field'] = 'x';
        const nonString = JSON.parse(JSON.stringify(good));
        nonString.values.kind = 7;
        const badVersion = JSON.parse(JSON.stringify(good));
        badVersion.version = 2;
        const badCurrent = JSON.parse(JSON.stringify(good));
        badCurrent.current = 'ghost-step';
        const badReceiptStep = JSON.parse(JSON.stringify(good));
        badReceiptStep.completed['ghost'] = { prefix: ['ghost'], dependencies: {} };
        const badReceiptPrefix = JSON.parse(JSON.stringify(good));
        badReceiptPrefix.completed.kind = { prefix: ['person'], dependencies: {} };
        const badReceiptDeps = JSON.parse(JSON.stringify(good));
        badReceiptDeps.completed.kind.dependencies = { kind: 42 };
        const badCases = [null, undefined, 42, 'nope', [], {}, badVersion, missingPerson, extraField,
            nonString, badCurrent, badReceiptStep, badReceiptPrefix, badReceiptDeps];
        badCases.forEach((bad, index) => {
            const result = bw.importBranchDraft(bad);
            check(result === false, `malformed snapshot #${index} rejected`);
        });
        check(json(bw.getBranchState()) === frozen.state, 'rejected imports keep current/path/completed unchanged');
        check(badEnv.fields.kind.value === frozen.kind && badEnv.fields.companyName.value === frozen.companyName,
            'rejected imports keep page values unchanged');
        check(json(bw.getBranchState().completed) === frozen.completed, 'rejected imports keep completion records unchanged');

        // ---- Gate passes shape but semantic receipts no longer match ----
        const staleEnv = buildEnv(fixture);
        const sw = startWizard(Wizard, staleEnv);
        const stale = JSON.parse(JSON.stringify(good));
        stale.values = Object.fromEntries(ALL_FIELD_IDS.map((id) => [id, '']));
        stale.current = 'review';
        const staleResult = sw.importBranchDraft(stale);
        check(staleResult === true, 'well-formed but semantically stale snapshot is accepted at gate');
        check(json(sw.getBranchState().completed) === json([]), 'non-matching receipts are dropped');
        check(sw.getBranchState().current === 'kind', 'position falls back to first incomplete recomputed step');
        check(json(sw.getBranchState().path) === json(['kind']), 'path recomputed from emptied values');

        // ---- Drafts belong to their wizard: two independent draft stores ----
        fixture.install();
        const dualDoc = global.document;
        const dualRoot1 = dualDoc.createElement('form');
        dualRoot1.classList.add('wizard', 'branch-draft-a');
        dualDoc.appendChild(dualRoot1);
        const treeD1 = populateCanonical(dualDoc, dualRoot1);
        const env1 = makeApi(dualRoot1, treeD1.fields, treeD1.stepEls);
        const dualRoot2 = dualDoc.createElement('form');
        dualRoot2.classList.add('wizard', 'branch-draft-b');
        dualDoc.appendChild(dualRoot2);
        const treeD2 = populateCanonical(dualDoc, dualRoot2);
        const env2 = makeApi(dualRoot2, treeD2.fields, treeD2.stepEls);
        const w1 = new Wizard({ highlight: false, wz_class: '.branch-draft-a', branching: CANONICAL_CONFIG });
        w1.init();
        const w2 = new Wizard({ highlight: false, wz_class: '.branch-draft-b', branching: CANONICAL_CONFIG });
        w2.init();
        env1.set('kind', 'person');
        const d1 = w1.exportBranchDraft();
        const d2 = w2.exportBranchDraft();
        check(d1.values.kind === 'person' && d2.values.kind === '', 'separate wizards export separate drafts');
        check(w2.importBranchDraft(JSON.parse(JSON.stringify(d1))) === true, 'same identity shape restores into second wizard');
        check(env2.fields.kind.value === 'person' && json(w2.getBranchState().path) === json(['kind', 'person', 'review']),
            'imported draft drives second wizard path');
        check(json(w1.getBranchState().path) === json(['kind', 'person', 'review']), 'first wizard untouched by second import');
    });
}

async function run({ Wizard, fixture, group, check }) {
    await runRouting({ Wizard, fixture, group, check });
    await runInvalidation({ Wizard, fixture, group, check });
    await runDraft({ Wizard, fixture, group, check });
    console.log('branch groups: routing/invalidation/draft assertions completed');
}

module.exports = { run, runRouting, runInvalidation, runDraft, CANONICAL_CONFIG, ALL_FIELD_IDS, buildEnv, startWizard, json, tick };
