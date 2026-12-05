/**
 * Publish wizard definition for the alertify.flow example.
 *
 * The wizard implements the required publish interaction:
 *   1. choose the publish target        (prompt)
 *   2. fill the release name           (prompt)
 *      - name already exists on target -> overwrite confirmation branch (confirm)
 *      - otherwise                      -> final publish confirmation
 *   3. final confirm publish           (confirm)
 *
 * The same module runs in the browser (window.PublishWizard via <script>) and in
 * Node (require('./publish-wizard.js') from examples/publish-demo.cjs), so the
 * offline demo exercises the exact configuration used by examples/publish.html.
 *
 * The `state` object is mutable shared context: the page toggles
 * state.existing[target] to switch the 新建名称 / 覆盖确认 branch, and the flow
 * records the chosen route in state.history.
 */
(function (root, factory) {
    var api = factory();
    if (typeof module === 'object' && typeof module.exports === 'object') {
        module.exports = api;
    } else {
        root.PublishWizard = api;
    }
}(typeof window !== 'undefined' ? window : this, function () {
    'use strict';

    function createPublishConfig(state) {
        state = state || {};
        state.targets = state.targets || ['prod', 'staging'];
        state.existing = state.existing || { prod: ['release-1'], staging: [] };
        state.history = state.history || [];

        var steps = {
            target: {
                kind: 'prompt',
                title: '发布向导 · 1/3 选择发布目标',
                message: '输入目标环境标识（可选：' + state.targets.join(' / ') + '）',
                initial: state.target || 'prod',
                prepare: function (context) {
                    // The context is available to prepare; keep a reference for the
                    // surrounding application (a real publish client would open its
                    // target-specific resource here and return { cleanup }).
                    state.targetContext = context;
                },
                next: function (value) {
                    var target = String(value === undefined || value === null ? '' : value).trim() || 'prod';
                    state.target = target;
                    return 'name';
                }
            },

            name: {
                kind: 'prompt',
                title: '发布向导 · 2/3 发布名称',
                message: '输入新版本名称。若该目标下已存在同名版本，将进入“覆盖确认”分支；返回修改会保留已输入的名称。',
                initial: state.nameDraft || '',
                next: function (value, answers) {
                    var name = String(value === undefined || value === null ? '' : value);
                    state.name = name;
                    var target = (answers && answers.target) || state.target || 'prod';
                    var existing = state.existing[target] || [];
                    var willOverwrite = existing.indexOf(name) !== -1;
                    state.willOverwrite = willOverwrite;

                    // Dynamic copy for the two converging confirm steps.
                    steps.overwrite.message =
                        '目标「' + target + '」下已存在版本「' + name + '」，覆盖后旧版本将被替换。确认覆盖？';
                    steps.publish.message =
                        '即将把版本「' + name + '」发布到目标「' + target + '」（' +
                        (willOverwrite ? '覆盖已有版本' : '新建版本') + '）。确认发布？';

                    return willOverwrite ? 'overwrite' : 'publish';
                }
            },

            overwrite: {
                kind: 'confirm',
                title: '发布向导 · 2/3 覆盖确认',
                message: '该发布名称已存在，是否覆盖已有版本？',
                prepare: function (context) {
                    state.overwriteContext = context;
                },
                next: function () {
                    state.overwriteConfirmed = true;
                    return 'publish';
                }
            },

            publish: {
                kind: 'confirm',
                title: '发布向导 · 3/3 确认发布',
                message: '确认执行发布？',
                prepare: function (context) {
                    state.publishContext = context;
                },
                next: function () {
                    // In a real application this is where the publish API call would
                    // happen; the flow only owns the interaction and resource life.
                    state.history.push({
                        target: state.target,
                        name: state.name,
                        overwrite: !!state.willOverwrite
                    });
                    return null; // finish the flow
                }
            }
        };

        return { start: 'target', steps: steps, state: state };
    }

    return { createPublishConfig: createPublishConfig };
}));
