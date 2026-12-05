/**
 * Runnable publish-example verification for the offline DOM host.
 *
 *   node examples/publish-demo.cjs
 *
 * It loads the REAL production closure via task_support/host.cjs and drives the
 * shared examples/publish-wizard.js configuration through real dialog buttons
 * (same registration / dispatcher / close paths as the browser page). It scripts
 * both switchable branches (new name vs overwrite confirm) including a Back
 * modification, and fails non-zero if the expected route/result is not observed.
 */
const assert = require('node:assert/strict');
const path = require('node:path');
const { createWindow, load } = require(path.join(__dirname, '..', 'task_support', 'host.cjs'));
const { createPublishConfig } = require(path.join(__dirname, 'publish-wizard.js'));

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

async function waitOpen(dlg, label) {
    const start = Date.now();
    while (!dlg.isOpen()) {
        if (Date.now() - start > 3000) throw new Error('dialog did not open: ' + label);
        await sleep(5);
    }
}

async function click(dlg, index) {
    // Respect the source's shared 200ms triggerCallback throttle.
    await sleep(215);
    dlg.__internal.buttons[index].element.click();
    await sleep(20);
}

function setInput(dlg, value) {
    const input = dlg.elements.content.querySelector('input');
    input.value = value;
    return input;
}

async function runScenario(name, { existing, nameValue, doBack }) {
    const w = createWindow('<button id="launch">Launch publish</button>');
    const api = load(w);
    const dlg = api.dialog('flowStep');
    const transcript = [];
    const state = { target: 'prod', existing: { prod: existing }, history: [] };
    const handle = api.flow(createPublishConfig(state));

    try {
        await waitOpen(dlg, name + ':target');
        transcript.push('window 1 title=' + dlg.elements.header.textContent +
            ' input=' + dlg.elements.content.querySelector('input').value +
            ' buttons=' + dlg.__internal.buttons.map((b) => b.element.textContent).join('/'));
        assert.equal(dlg.elements.header.textContent, '发布向导 · 1/3 选择发布目标');
        await click(dlg, 0); // 确定 target

        await waitOpen(dlg, name + ':name');
        assert.equal(dlg.elements.header.textContent, '发布向导 · 2/3 发布名称');
        setInput(dlg, nameValue);
        await click(dlg, 0); // 确定 name

        if (doBack) {
            await waitOpen(dlg, name + ':overwrite');
            assert.equal(dlg.elements.header.textContent, '发布向导 · 2/3 覆盖确认');
            transcript.push('branch=overwrite after name=' + nameValue);
            await click(dlg, 1); // 上一步
            await waitOpen(dlg, name + ':name-back');
            assert.equal(dlg.elements.header.textContent, '发布向导 · 2/3 发布名称');
            assert.equal(dlg.elements.content.querySelector('input').value, nameValue); // draft kept
            transcript.push('back restored name draft=' + dlg.elements.content.querySelector('input').value);
            await click(dlg, 0); // resubmit same name -> overwrite again
            await waitOpen(dlg, name + ':overwrite-2');
            assert.equal(dlg.elements.header.textContent, '发布向导 · 2/3 覆盖确认');
            await click(dlg, 0); // 覆盖确认 确定
        } else if (existing.indexOf(nameValue) !== -1) {
            await waitOpen(dlg, name + ':overwrite');
            assert.equal(dlg.elements.header.textContent, '发布向导 · 2/3 覆盖确认');
            transcript.push('branch=overwrite after name=' + nameValue);
            await click(dlg, 0); // 覆盖确认 确定
        } else {
            await waitOpen(dlg, name + ':publish-new');
            assert.equal(dlg.elements.header.textContent, '发布向导 · 3/3 确认发布');
            transcript.push('branch=new after name=' + nameValue + ' message=' +
                dlg.elements.content.querySelector('p').textContent);
            await click(dlg, 0); // 最终确认
            const result = await handle.done;
            assert.equal(result.status, 'completed');
            // result is created in the jsdom window realm; compare its JSON shape.
            assert.deepEqual(JSON.parse(JSON.stringify(result.answers)), { target: 'prod', name: nameValue, publish: true });
            assert.deepEqual(state.history, [{ target: 'prod', name: nameValue, overwrite: false }]);
            transcript.push('DONE ' + JSON.stringify(result.answers));
            console.log('[' + name + '] ' + transcript.join(' -> '));
            return result;
        }

        await waitOpen(dlg, name + ':publish');
        assert.equal(dlg.elements.header.textContent, '发布向导 · 3/3 确认发布');
        transcript.push('final message=' + dlg.elements.content.querySelector('p').textContent);
        await click(dlg, 0); // 最终确认发布
        const result = await handle.done;
        assert.equal(result.status, 'completed');
        assert.equal(result.answers.target, 'prod');
        assert.equal(result.answers.name, nameValue);
        assert.equal(result.answers.overwrite, true);
        assert.equal(result.answers.publish, true);
        assert.deepEqual(state.history, [{ target: 'prod', name: nameValue, overwrite: true }]);
        transcript.push('DONE ' + JSON.stringify(result.answers));
        console.log('[' + name + '] ' + transcript.join(' -> '));
        return result;
    } finally {
        w.close();
    }
}

(async () => {
    await runScenario('new-name branch', { existing: [], nameValue: 'v2.0.0' });
    await runScenario('overwrite branch + back', { existing: ['release-1'], nameValue: 'release-1', doBack: true });
    console.log('PUBLISH DEMO PASS: both branches switch through real buttons; back preserves draft.');
})().catch((err) => {
    console.error('PUBLISH DEMO FAIL', err);
    process.exit(1);
});
