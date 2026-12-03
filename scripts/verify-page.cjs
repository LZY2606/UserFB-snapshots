/*
 * Loads examples/date-group.html in JSDOM with real <script> tags
 * (../pikaday.js, ../pikaday-group.js, ../tests/date-group-scenarios.js and
 * the inline page script), waits for the auto-run self-test report and checks
 * the rendered report panel plus the exposed automation hook.
 *
 * Usage: node scripts/verify-page.cjs
 */
'use strict';

var path = require('path');
var fs = require('fs');

var repoRoot = path.join(__dirname, '..');
var htmlPath = path.join(repoRoot, 'examples', 'date-group.html');

var jsdom = require('./_jsdom.cjs');
var JSDOM = jsdom.JSDOM;

var errors = [];
var virtualConsole = new jsdom.VirtualConsole();
virtualConsole.on('jsdomError', function (err) {
    errors.push('jsdomError: ' + (err && err.message ? err.message : err));
});
virtualConsole.on('error', function () {
    errors.push('console.error: ' + Array.prototype.slice.call(arguments).join(' '));
});

JSDOM.fromFile(htmlPath, {
    runScripts: 'dangerously',
    resources: 'usable',
    pretendToBeVisual: true,
    virtualConsole: virtualConsole
}).then(function (dom) {
    var window = dom.window;
    var deadline = Date.now() + 30000;

    function poll() {
        var report = window.__DG_SCENARIO_REPORT__;
        if (report || Date.now() > deadline) {
            finish(dom, report);
        } else {
            setTimeout(poll, 100);
        }
    }
    poll();

    function finish(dom, report) {
        var document = window.document;
        var summary = document.getElementById('dg-test-summary');
        var summaryText = summary ? summary.textContent : '(missing summary)';
        var scenarioBlocks = document.querySelectorAll('#dg-report .dg-scenario').length;
        var passChecks = document.querySelectorAll('#dg-report li[data-pass="true"]').length;
        var failChecks = document.querySelectorAll('#dg-report li[data-pass="false"]').length;
        var liveInputs = ['dg-input-0', 'dg-input-1', 'dg-input-2', 'dg-input-3'].map(function (id) {
            var el = document.getElementById(id);
            return el ? el.value : null;
        });
        var liveSelected = window.__DG_PAGE__ && window.__DG_PAGE__.pickers.map(function (p) {
            return p.getDate() ? p.toString() : null;
        });
        var logRows = document.querySelectorAll('#dg-log .log-row').length;
        var undoDisabled = document.getElementById('dg-undo').disabled;

        // --- Exercise the visible live demo controls end-to-end ----------
        var interaction = {};
        try {
            var page = window.__DG_PAGE__;
            page.pickers[1].setDate(new window.Date(2024, 1, 20)); // B1 -> 2024-02-20
            interaction.afterEdit = ['dg-input-0', 'dg-input-1', 'dg-input-2', 'dg-input-3']
                .map(function (id) { return document.getElementById(id).value; }).join('|');
            interaction.logRowsAfterEdit = document.querySelectorAll('#dg-log .log-row').length;

            document.getElementById('dg-undo').click();
            interaction.afterUndo = document.getElementById('dg-input-1').value;
            interaction.undoDisabledAfter = document.getElementById('dg-undo').disabled;

            document.getElementById('dg-fixed-value').value = '2024-03-01';
            document.getElementById('dg-apply-fixed').click();
            interaction.afterFixedApply = document.getElementById('dg-input-3').value;
            interaction.fixedState = page.group.getDays().map(function (d) {
                return window.PikadayDateGroup.formatISO(window.PikadayDateGroup.civilFromDays(d));
            }).join('|');

            document.getElementById('dg-reset').click();
            interaction.afterReset = ['dg-input-0', 'dg-input-1', 'dg-input-2', 'dg-input-3']
                .map(function (id) { return document.getElementById(id).value; }).join('|');
        } catch (e) {
            errors.push('interaction: ' + (e && e.stack ? e.stack : String(e)));
        }
        console.log('interaction:', JSON.stringify(interaction, null, 2));

        console.log('summary panel:', summaryText);
        console.log('scenario blocks rendered:', scenarioBlocks);
        console.log('report check items pass/fail:', passChecks, '/', failChecks);
        console.log('live input values:', JSON.stringify(liveInputs));
        console.log('live picker toString:', JSON.stringify(liveSelected));
        console.log('event log rows:', logRows, '| undo disabled initially:', undoDisabled);
        console.log('page script errors:', errors.length ? '\n  ' + errors.join('\n  ') : 'none');

        var interactionOk = interaction.afterEdit === '2024-02-10|2024-02-20|2024-03-05|2024-06-30' &&
            interaction.logRowsAfterEdit > logRows &&
            interaction.afterUndo === '2024-02-15' &&
            interaction.undoDisabledAfter === true &&
            interaction.afterFixedApply === '2024-03-01' &&
            interaction.fixedState === '2024-01-30|2024-02-09|2024-02-23|2024-03-01' &&
            interaction.afterReset === '2024-02-05|2024-02-15|2024-02-29|2024-06-30';

        var ok = report && report.allPassed && failChecks === 0 && scenarioBlocks === 7 &&
            passChecks >= 190 && errors.length === 0 && interactionOk &&
            liveInputs.join('|') === '2024-02-05|2024-02-15|2024-02-29|2024-06-30' &&
            logRows > 0;

        var evidenceDir = path.join(repoRoot, 'runtime-evidence');
        try {
            if (!fs.existsSync(evidenceDir)) { fs.mkdirSync(evidenceDir, { recursive: true }); }
            fs.writeFileSync(path.join(evidenceDir, 'date-group-page-report.json'), JSON.stringify({
                ok: ok,
                interactionOk: interactionOk,
                interaction: interaction,
                summary: summaryText,
                scenarioBlocks: scenarioBlocks,
                passChecks: passChecks,
                failChecks: failChecks,
                liveInputs: liveInputs,
                liveSelected: liveSelected,
                logRows: logRows,
                errors: errors,
                scenarioReport: report
            }, null, 2));
        } catch (e) { /* evidence best-effort */ }

        try { dom.window.close(); } catch (e) { /* noop */ }
        console.log('PAGE VERIFY:', ok ? 'PASS' : 'FAIL');
        process.exit(ok ? 0 : 1);
    }
}).catch(function (err) {
    console.error('Failed to load page:', err && err.stack ? err.stack : err);
    process.exit(2);
});
