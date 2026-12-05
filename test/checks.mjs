/**
 * Real-application checks for the offline message editor.
 *
 * Each group exercises the implementation that the page and server actually
 * load: core/message-syntax.mjs for parsing/renaming/preview and
 * core/workspace.mjs for the on-disk transaction semantics. `c.equal` and
 * `c.ok` are provided by task_support/run-checks.mjs.
 *
 * Browser-only interactions are demonstrated manually in docs/demo.md; every
 * behavior those steps rely on is asserted here at the module level too.
 */

import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import {Readable} from 'node:stream';
import {parseMessage, planRename, formatMessage} from '../core/message-syntax.mjs';
import {Workspace} from '../core/workspace.mjs';
import {createApp} from '../server/server.mjs';

function tempWorkspace(seedMessages) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'msg-editor-check-'));
  const workspace = new Workspace(dir);
  workspace.ensureSeeded(seedMessages);
  return {dir, workspace};
}

class FakeRequest extends Readable {
  constructor(body) {
    super();
    this.method = 'GET';
    this.url = '/';
    this.headers = {};
    if (body !== undefined) {
      this.push(Buffer.from(JSON.stringify(body)));
    }
    this.push(null);
  }
}

/**
 * Route a request through the real HTTP handler from server/server.mjs using
 * an in-memory request/response pair. This avoids binding a socket (which some
 * sandboxed environments forbid) while still exercising the same router, JSON
 * parsing, status codes and error shape the browser sees.
 */
function request(app, method, urlPath, body) {
  return new Promise((resolve) => {
    const req = new FakeRequest(body);
    req.method = method;
    req.url = urlPath;
    req.headers = {host: 'localhost'};
    const chunks = [];
    const res = {
      statusCode: 200,
      headers: {},
      writeHead(status, headers) {
        this.statusCode = status;
        Object.assign(this.headers, headers || {});
      },
      write(chunk) {
        if (chunk) chunks.push(Buffer.from(String(chunk)));
      },
      end(chunk) {
        if (chunk && typeof chunk !== 'function') chunks.push(Buffer.from(String(chunk)));
        const raw = Buffer.concat(chunks).toString('utf8');
        let json = null;
        try {
          json = JSON.parse(raw);
        } catch {}
        resolve({status: this.statusCode, headers: this.headers, text: raw, json});
      },
    };
    app.server.emit('request', req, res);
  });
}

function readPair(dir, id) {
  return {
    en: fs.readFileSync(path.join(dir, 'messages', id, 'en.txt'), 'utf8'),
    zh: fs.readFileSync(path.join(dir, 'messages', id, 'zh.txt'), 'utf8'),
  };
}

const NORMAL_TEXT = "{n, plural, one{'{n}' {n}} other{{n}}}";
const COUNTER_TEXT = '{n} {count}';
const RECOVERY_TEXT = '{n, plural, one{a}}';

function assertNormalCase(c) {
  // ---- The published normal case ----------------------------------------
  const parsed = parseMessage(NORMAL_TEXT, {locale: 'en'});
  c.ok(parsed.valid, 'normal case parses as valid syntax');
  c.equal(parsed.variables, ['n'], 'normal case has exactly one parameter');
  c.equal(parsed.literals.length, 1, 'normal case has one quoted literal');
  c.equal(parsed.literals[0].value, '{n}', 'literal keeps its braces as text');

  const plan = planRename(parsed, 'n', 'count');
  c.ok(plan.ok, 'normal rename is accepted');
  c.equal(plan.affected.length, 3, 'normal rename touches plural argument and two real references');
  c.equal(
    plan.text,
    "{count, plural, one{'{n}' {count}} other{{count}}}",
    'normal rename changes only syntax references; literal {n} is untouched',
  );

  // Affected positions are returned as exact ranges on the original string.
  c.equal(
    plan.affected.map((ref) => [ref.start, ref.end]),
    [
      [1, 2],
      [23, 24],
      [34, 35],
    ],
    'affected ranges point at the three parameter tokens only',
  );
  c.ok(
    plan.affected.every((ref) => NORMAL_TEXT.slice(ref.start, ref.end) === 'n'),
    'every affected range contains exactly the old name',
  );

  // ---- Preview stays semantically identical -----------------------------
  c.equal(
    formatMessage(plan.text, {count: 1}, 'en'),
    '{n} 1',
    'renamed message still previews with the sample value',
  );
  c.equal(
    formatMessage(plan.text, {count: 5}, 'en'),
    '5',
    'other branch uses the renamed parameter',
  );

  // ---- Nested branches with quotes interleaved -------------------------
  const nested = parseMessage(
    "{n, plural, one{Hi {who, plural, one{'{n}'} other{{who} + {n}}}} other{Yo {n}}}",
    {locale: 'en'},
  );
  c.ok(nested.valid, 'nested plural with quoted literals parses');
  c.equal(nested.variables, ['n', 'who'], 'nested message has two parameters');
  const nestedPlan = planRename(nested, 'n', 'total');
  c.ok(nestedPlan.ok, 'rename through nested branches is accepted');
  c.equal(
    nestedPlan.affected.length,
    3,
    'rename reaches the outer plural, the nested reference and the other branch; the quoted {n} is skipped',
  );
  c.equal(
    nestedPlan.text,
    "{total, plural, one{Hi {who, plural, one{'{n}'} other{{who} + {total}}}} other{Yo {total}}}",
    'nested rename keeps the quoted {n} literal intact',
  );
  c.equal(
    formatMessage(nestedPlan.text, {total: 2, who: 'Ann'}, 'en'),
    'Yo 2',
    'nested preview uses the other branch',
  );
  c.equal(
    formatMessage(nestedPlan.text, {total: 1, who: 'Ann'}, 'en'),
    "Hi {n}",
    'nested preview keeps literal braces and expands the inner branch',
  );

  // ---- Doubled quotes are literal, not syntax --------------------------
  const quotes = parseMessage("It''s '{n}' {n}", {locale: 'en'});
  c.ok(quotes.valid, 'doubled quotes are valid');
  c.equal(quotes.variables, ['n'], 'quoted {n} does not count as a parameter');
  c.equal(formatMessage(quotes.source, {n: 7}, 'en'), "It's {n} 7", "'' decodes to one quote and literal {n} stays text");
  const quotePlan = planRename(quotes, 'n', 'count');
  c.equal(
    quotePlan.text,
    "It''s '{n}' {count}",
    'rename leaves both the doubled quote and the quoted {n} untouched',
  );

  // ---- Workspace: both language files updated together -----------------
  const seed = [
    {
      id: 'normal-case',
      name: 'normal',
      en: NORMAL_TEXT,
      zh: "{n, plural, other{第 {n} 条，'{n}' 是字面量}}",
    },
  ];
  const {dir, workspace} = tempWorkspace(seed);
  const before = readPair(dir, 'normal-case');
  c.equal(before.zh, "{n, plural, other{第 {n} 条，'{n}' 是字面量}}", 'seed zh text is on disk');

  const result = workspace.rename('normal-case', 'n', 'count', {
    en: {text: before.en, fromRevision: 0},
    zh: {text: before.zh, fromRevision: 0},
  });
  const after = readPair(dir, 'normal-case');
  c.equal(
    after.en,
    "{count, plural, one{'{n}' {count}} other{{count}}}",
    'server rename writes the parsed English result',
  );
  c.equal(
    after.zh,
    "{count, plural, other{第 {count} 条，'{n}' 是字面量}}",
    'server rename writes the parsed Chinese result',
  );
  c.equal(result.files.en.affected.length, 3, 'response lists all affected English positions');
  c.equal(result.files.zh.affected.length, 2, 'response lists all affected Chinese positions');
  c.ok(result.files.zh.affected.every((ref) => ref.kind === 'plural' || ref.kind === 'argument'), 'Chinese impacts are syntax references only');

  // Different plural category sets are both accepted.
  c.ok(parseMessage(before.zh, {locale: 'zh'}).valid, 'zh message with only other is valid');
  c.equal(
    parseMessage(before.zh, {locale: 'zh'}).variables,
    ['n'],
    'zh message still sees the parameter',
  );
}

async function assertCounterexample(c) {
  // ---- Published counterexample ----------------------------------------
  const parsed = parseMessage(COUNTER_TEXT, {locale: 'en'});
  c.ok(parsed.valid, 'counterexample input itself is valid');
  c.equal(parsed.variables, ['count', 'n'], 'two independent parameters exist');

  const plan = planRename(parsed, 'n', 'count');
  c.ok(plan.ok === false, 'rename merging two bindings is rejected');
  c.equal(plan.reason, 'merge', 'rejection reason identifies a merge');
  c.equal(plan.edits, [], 'rejected plan produces no edits');
  c.equal(plan.text, undefined, 'rejected plan produces no output text');

  // ---- Workspace: rejection leaves both files byte-identical -----------
  const seed = [
    {id: 'merge-case', name: 'merge', en: COUNTER_TEXT, zh: COUNTER_TEXT},
    {id: 'merge-one-lang', name: 'merge one language', en: COUNTER_TEXT, zh: '{n} {其它}'},
  ];
  const {dir, workspace} = tempWorkspace(seed);
  const before = readPair(dir, 'merge-case');
  const beforeEn = fs.readFileSync(path.join(dir, 'messages', 'merge-case', 'en.txt'));
  const beforeZh = fs.readFileSync(path.join(dir, 'messages', 'merge-case', 'zh.txt'));
  let failure = null;
  try {
    workspace.rename('merge-case', 'n', 'count', {
      en: {text: before.en, fromRevision: 0},
      zh: {text: before.zh, fromRevision: 0},
    });
  } catch (error) {
    failure = error;
  }
  c.ok(failure, 'workspace rename throws on merge');
  c.equal(failure.code, 'rename-rejected', 'merge failure has a stable error code');
  c.ok(failure.failures.length >= 1, 'failure explains which language merged');
  c.equal(failure.failures.some((item) => item.reason === 'merge'), true, 'failure names merge');
  c.ok(
    fs.readFileSync(path.join(dir, 'messages', 'merge-case', 'en.txt')).equals(beforeEn),
    'English file is byte-identical after a rejected merge',
  );
  c.ok(
    fs.readFileSync(path.join(dir, 'messages', 'merge-case', 'zh.txt')).equals(beforeZh),
    'Chinese file is byte-identical after a rejected merge',
  );
  c.equal(readPair(dir, 'merge-case').en, COUNTER_TEXT, 'English file still holds the original text');

  // Rejection in one language rejects the whole pair.
  const crossBefore = readPair(dir, 'merge-one-lang');
  let crossFailure = null;
  try {
    workspace.rename('merge-one-lang', 'n', 'count', {
      en: {text: crossBefore.en, fromRevision: 0},
      zh: {text: crossBefore.zh, fromRevision: 0},
    });
  } catch (error) {
    crossFailure = error;
  }
  c.ok(crossFailure, 'a merge in only one language rejects both files');
  c.equal(
    readPair(dir, 'merge-one-lang').zh,
    '{n} {其它}',
    'the conflict-free language file is also left unchanged',
  );
  c.equal(
    readPair(dir, 'merge-one-lang').en,
    COUNTER_TEXT,
    'the conflicting language file is left unchanged',
  );

  // ---- Invalid targets are refused before touching files ---------------
  const targetFailures = [
    ['bad-target', 'n', '1bad', 'invalid-target-name'],
    ['bad-source', '1bad', 'count', 'invalid-source-name'],
    ['missing', 'absent', 'count', 'missing-source'],
    ['no-op', 'n', 'n', 'no-op'],
  ];
  for (const [label, from, to, reason] of targetFailures) {
    const p = parseMessage('{n} {count}', {locale: 'en'});
    const bad = planRename(p, from, to);
    c.equal(bad.ok, false, `${label}: invalid rename is rejected`);
    c.equal(bad.reason, reason, `${label}: rejection reason is ${reason}`);
    c.equal(bad.edits, [], `${label}: no edits are produced`);
  }

  // ---- The HTTP layer enforces the same rejection -----------------------
  const httpDataDir = fs.mkdtempSync(path.join(os.tmpdir(), 'msg-editor-http-'));
  const app = createApp({dataDir: httpDataDir, seed: false});
  app.workspace.ensureSeeded([
    {id: 'http-merge', name: 'http merge', en: COUNTER_TEXT, zh: COUNTER_TEXT},
    {id: 'http-ok', name: 'http ok', en: NORMAL_TEXT, zh: '{n} 件商品'},
  ]);

  const preview = await request(app, 'POST', '/api/rename-preview', {
    from: 'n',
    to: 'count',
    languages: {en: COUNTER_TEXT, zh: COUNTER_TEXT},
  });
  c.equal(preview.status, 200, 'rename preview endpoint answers 200');
  c.equal(preview.json.languages.en.ok, false, 'preview reports the merge in English');
  c.equal(preview.json.languages.en.reason, 'merge', 'preview names the merge reason');
  c.equal(preview.json.languages.zh.ok, false, 'preview reports the merge in Chinese');

  const httpBefore = readPair(httpDataDir, 'http-merge');
  const renameResponse = await request(app, 'POST', '/api/messages/http-merge/rename', {
    from: 'n',
    to: 'count',
    languages: {
      en: {text: httpBefore.en, fromRevision: 0},
      zh: {text: httpBefore.zh, fromRevision: 0},
    },
  });
  c.equal(renameResponse.status, 400, 'rename endpoint rejects the merge with HTTP 400');
  c.equal(renameResponse.json.code, 'rename-rejected', 'HTTP rejection carries the stable code');
  c.equal(
    readPair(httpDataDir, 'http-merge').en,
    COUNTER_TEXT,
    'HTTP rejection leaves the English file on disk unchanged',
  );
  c.equal(
    readPair(httpDataDir, 'http-merge').zh,
    COUNTER_TEXT,
    'HTTP rejection leaves the Chinese file on disk unchanged',
  );

  const okResponse = await request(app, 'POST', '/api/messages/http-ok/rename', {
    from: 'n',
    to: 'count',
    languages: {en: {text: NORMAL_TEXT, fromRevision: 0}, zh: {text: '{n} 件商品', fromRevision: 0}},
  });
  c.equal(okResponse.status, 200, 'successful HTTP rename answers 200');
  c.equal(
    readPair(httpDataDir, 'http-ok').en,
    "{count, plural, one{'{n}' {count}} other{{count}}}",
    'HTTP rename wrote the new English text',
  );
  c.equal(readPair(httpDataDir, 'http-ok').zh, '{count} 件商品', 'HTTP rename wrote the new Chinese text');

  const invalidPlan = parseMessage(RECOVERY_TEXT, {locale: 'en'});
  const invalidPlanResult = planRename(invalidPlan, 'n', 'count');
  c.ok(invalidPlanResult.ok === false, 'an invalid draft cannot be renamed');
  c.equal(
    invalidPlanResult.reason,
    'invalid-syntax',
    'invalid draft is rejected for syntax, not merge',
  );
}

function assertRecovery(c) {
  // ---- Published recovery case -----------------------------------------
  const parsed = parseMessage(RECOVERY_TEXT, {locale: 'en'});
  c.equal(parsed.valid, false, 'recovery input is invalid because other is missing');
  c.equal(parsed.errors.length, 1, 'exactly one syntax error is reported');
  c.equal(parsed.errors[0].code, 'missing-other', 'error code points at the missing other branch');
  c.equal(
    [parsed.errors[0].start, parsed.errors[0].end],
    [0, RECOVERY_TEXT.length],
    'error range covers the whole plural in the original string',
  );
  c.equal(parsed.errors[0].line, 1, 'error carries a 1-based line');
  c.equal(parsed.errors[0].column, 1, 'error carries a 1-based column');

  const seed = [
    {
      id: 'recovery-case',
      name: 'recovery',
      en: "{n, plural, one{{n} item} other{{n} items}}",
      zh: '{n, plural, other{{n} 件物品}}',
    },
  ];
  const {dir, workspace} = tempWorkspace(seed);
  const committedBefore = readPair(dir, 'recovery-case');

  // An invalid draft is preserved verbatim, range-tagged, and preview keeps
  // the most recent valid version.
  const draft = workspace.saveDraft('recovery-case', 'en', RECOVERY_TEXT, 0);
  c.equal(draft.draft.text, RECOVERY_TEXT, 'invalid draft text is stored verbatim');
  c.equal(draft.draft.parsed.valid, false, 'stored draft is reported invalid');
  c.equal(draft.draft.parsed.errors[0].code, 'missing-other', 'draft error keeps missing-other');
  c.equal(
    [draft.draft.parsed.errors[0].start, draft.draft.parsed.errors[0].end],
    [0, RECOVERY_TEXT.length],
    'draft error range is offsets into the original string',
  );
  c.equal(
    draft.previewText,
    committedBefore.en,
    'preview text falls back to the last valid version while the draft is invalid',
  );
  c.equal(
    fs.readFileSync(path.join(dir, 'messages', 'recovery-case', 'en.txt'), 'utf8'),
    committedBefore.en,
    'committed file is untouched by an invalid draft',
  );

  // Reopen returns the invalid draft as the editor buffer, with the same
  // range metadata the page uses for highlighting.
  const reopened = workspace.get('recovery-case');
  c.equal(reopened.languages.en.draft.text, RECOVERY_TEXT, 'reopen restores the invalid draft');
  c.equal(
    reopened.languages.en.previewText,
    committedBefore.en,
    'reopen still previews the last valid text',
  );
  c.equal(
    [reopened.languages.en.draft.parsed.errors[0].start, reopened.languages.en.draft.parsed.errors[0].end],
    [0, RECOVERY_TEXT.length],
    'reopen keeps the error offsets needed to mark the original string range',
  );

  // Submit with the invalid draft is rejected and writes neither file.
  const beforeSubmit = readPair(dir, 'recovery-case');
  let submitFailure = null;
  try {
    workspace.submit('recovery-case', {
      en: {text: RECOVERY_TEXT, fromRevision: reopened.revision},
      zh: {text: beforeSubmit.zh, fromRevision: reopened.revision},
    });
  } catch (error) {
    submitFailure = error;
  }
  c.ok(submitFailure, 'invalid submit is rejected');
  c.equal(submitFailure.code, 'submit-rejected', 'submit rejection has a stable code');
  c.equal(readPair(dir, 'recovery-case').en, beforeSubmit.en, 'invalid submit leaves English file unchanged');
  c.equal(readPair(dir, 'recovery-case').zh, beforeSubmit.zh, 'invalid submit leaves Chinese file unchanged');

  // Fix the draft, preview advances, then submit commits both languages.
  const fixed = "{n, plural, one{{n} item} other{{n} items}}";
  const fixedDraft = workspace.saveDraft('recovery-case', 'en', fixed, reopened.revision);
  c.equal(fixedDraft.draft.parsed.valid, true, 'corrected draft is valid');
  c.equal(fixedDraft.previewText, fixed, 'preview advances to the newest valid draft');
  const submitted = workspace.submit('recovery-case', {
    en: {text: fixed, fromRevision: fixedDraft.revision},
    zh: {text: beforeSubmit.zh, fromRevision: fixedDraft.revision},
  });
  c.equal(readPair(dir, 'recovery-case').en, fixed, 'submit writes the fixed English text');
  c.equal(readPair(dir, 'recovery-case').zh, beforeSubmit.zh, 'submit keeps the valid Chinese text');
  const afterSubmit = workspace.get('recovery-case');
  c.equal(afterSubmit.languages.en.draft, null, 'submit clears the persisted draft');
  c.equal(afterSubmit.languages.en.committed.text, fixed, 'reopen shows the submitted text as committed');
  c.equal(submitted.files.en.parsed.valid, true, 'submit response confirms valid English syntax');

  // Undo restores exactly the previous pair and drops transient drafts.
  workspace.saveDraft('recovery-case', 'zh', '{n, plural, other{草稿}}', afterSubmit.revision);
  const undoResult = workspace.undo('recovery-case');
  c.equal(undoResult.reverted, 'submit', 'undo reports which action was reverted');
  c.equal(readPair(dir, 'recovery-case').en, committedBefore.en, 'undo restores the prior English text');
  c.equal(readPair(dir, 'recovery-case').zh, committedBefore.zh, 'undo restores the prior Chinese text');
  const afterUndo = workspace.get('recovery-case');
  c.equal(afterUndo.languages.zh.draft, null, 'undo clears the pending draft so reopen matches files');
  c.equal(afterUndo.languages.en.committed.text, committedBefore.en, 'reopen after undo matches the restored file');
  c.equal(afterUndo.canUndo, false, 'undo stack is empty after reverting the only commit');

  // Discarding a draft restores the editor buffer to the committed text.
  const draft2 = workspace.saveDraft('recovery-case', 'en', RECOVERY_TEXT, afterUndo.revision);
  c.equal(draft2.draft.parsed.valid, false, 'second invalid draft is retained');
  const discarded = workspace.discardDraft('recovery-case', 'en');
  c.equal(discarded.text, committedBefore.en, 'discard returns the committed text');
  const afterDiscard = workspace.get('recovery-case');
  c.equal(afterDiscard.languages.en.draft, null, 'discard removes the draft on reopen');
  c.equal(
    afterDiscard.languages.en.previewText,
    committedBefore.en,
    'discard leaves preview at the committed version',
  );

  // ---- Multi-line ranges are reported line/column accurately ------------
  const multiline = '{n, plural,\n  one{有 {n} 个}\n}';
  const ml = parseMessage(multiline, {locale: 'zh'});
  c.equal(ml.valid, false, 'multiline plural without other is invalid');
  c.ok(
    ml.errors[0].line >= 1 && ml.errors[0].column >= 1,
    'multiline error still has a positive line/column',
  );
  const missingOther = ml.errors.find((error) => error.code === 'missing-other');
  c.ok(missingOther, 'multiline input reports missing other');
  c.equal(missingOther.line, 1, 'missing-other is anchored at the plural start, line 1');
}

export const checks = [
  {name: 'normal', run: assertNormalCase},
  {name: 'counterexample', run: assertCounterexample},
  {name: 'recovery', run: assertRecovery},
];
