/**
 * Filesystem-backed workspace for message pairs.
 *
 * Layout under <root>:
 *   messages/<id>/message.json           {id, name}
 *   messages/<id>/<lang>.txt             last committed (always valid) text
 *   messages/<id>/proposed-<lang>.txt    current draft, may be invalid
 *   messages/<id>/last-valid-<lang>.txt  most recent draft that parsed
 *   messages/<id>/meta.json              {revision, savedAt}
 *   messages/<id>/history.json           committed snapshots for undo
 *
 * A draft always survives a syntax error, while preview reads
 * last-valid-<lang>.txt so an invalid draft never replaces what is shown.
 * Committed files change only through submit, rename or undo, and those
 * operations validate every language before touching any file.
 */
import fs from 'node:fs';
import path from 'node:path';
import crypto from 'node:crypto';
import {parseMessage, planRename, describeParsed, isValidIdentifier} from './message-syntax.mjs';

export const LANGUAGES = Object.freeze({
  en: {label: 'English / 英文', locale: 'en', recommendedCategories: ['one', 'other']},
  zh: {label: '中文', locale: 'zh', recommendedCategories: ['other']},
});

const VALID_ID = /^[A-Za-z0-9][A-Za-z0-9_-]*$/;
const HISTORY_LIMIT = 30;

function httpError(status, code, message, extra = {}) {
  const error = new Error(message);
  error.status = status;
  error.code = code;
  Object.assign(error, extra);
  return error;
}

function badRequest(code, message, extra = {}) {
  return httpError(400, code, message, extra);
}

function notFound(message) {
  return httpError(404, 'not-found', message);
}

function atomicWrite(filePath, contents) {
  const dir = path.dirname(filePath);
  fs.mkdirSync(dir, {recursive: true});
  const tmp = path.join(dir, `.${path.basename(filePath)}.${crypto.randomUUID()}.tmp`);
  fs.writeFileSync(tmp, contents, 'utf8');
  try {
    fs.renameSync(tmp, filePath);
  } catch (error) {
    try {
      fs.unlinkSync(tmp);
    } catch {}
    throw error;
  }
}

function readIfExists(filePath) {
  try {
    return fs.readFileSync(filePath, 'utf8');
  } catch (error) {
    if (error.code === 'ENOENT') return null;
    throw error;
  }
}

function removeIfExists(filePath) {
  try {
    fs.unlinkSync(filePath);
    return true;
  } catch (error) {
    if (error.code === 'ENOENT') return false;
    throw error;
  }
}

function readJson(filePath, fallback) {
  const raw = readIfExists(filePath);
  if (raw === null) return fallback;
  try {
    return JSON.parse(raw);
  } catch {
    return fallback;
  }
}

function assertLanguage(language) {
  if (typeof language !== 'string' || !Object.hasOwn(LANGUAGES, language)) {
    throw badRequest('unknown-language', `未知语言 ${JSON.stringify(language)}`);
  }
  return language;
}

function assertMessageId(id) {
  if (typeof id !== 'string' || !VALID_ID.test(id)) {
    throw badRequest('invalid-id', '消息 id 不合法');
  }
  return id;
}

export class Workspace {
  constructor(root) {
    this.root = root;
  }

  messageDir(id) {
    return path.join(this.root, 'messages', assertMessageId(id));
  }

  exists(id) {
    return fs.existsSync(path.join(this.messageDir(id), 'message.json'));
  }

  ensureSeeded(seedMessages) {
    fs.mkdirSync(path.join(this.root, 'messages'), {recursive: true});
    const marker = path.join(this.root, 'seeded.json');
    if (fs.existsSync(marker)) return;
    for (const message of seedMessages) {
      const dir = this.messageDir(message.id);
      if (!fs.existsSync(path.join(dir, 'message.json'))) {
        fs.mkdirSync(dir, {recursive: true});
        atomicWrite(
          path.join(dir, 'message.json'),
          `${JSON.stringify({id: message.id, name: message.name}, null, 2)}\n`,
        );
        for (const language of Object.keys(LANGUAGES)) {
          atomicWrite(path.join(dir, `${language}.txt`), message[language] ?? '');
        }
      }
    }
    atomicWrite(marker, '{"seeded":true}\n');
  }

  listMessages() {
    const dir = path.join(this.root, 'messages');
    if (!fs.existsSync(dir)) return [];
    return fs
      .readdirSync(dir)
      .filter((entry) => fs.existsSync(path.join(dir, entry, 'message.json')))
      .map((id) => this.summary(id))
      .filter(Boolean)
      .sort((a, b) => a.id.localeCompare(b.id));
  }

  summary(id) {
    if (!this.exists(id)) return null;
    const dir = this.messageDir(id);
    const meta = readJson(path.join(dir, 'message.json'), {id, name: id});
    const draft = Object.keys(LANGUAGES).some(
      (language) => readIfExists(path.join(dir, `proposed-${language}.txt`)) !== null,
    );
    return {id, name: meta.name || id, draft};
  }

  revisionOf(id) {
    const meta = readJson(path.join(this.messageDir(id), 'meta.json'), {});
    return Number.isInteger(meta.revision) ? meta.revision : 0;
  }

  parseFor(language, text) {
    return parseMessage(text, {locale: LANGUAGES[language].locale});
  }

  /** Full editor payload for one message. */
  get(id) {
    if (!this.exists(id)) throw notFound(`消息 ${id} 不存在`);
    const dir = this.messageDir(id);
    const meta = readJson(path.join(dir, 'message.json'), {id, name: id});
    const revision = this.revisionOf(id);
    const languages = {};
    for (const language of Object.keys(LANGUAGES)) {
      const committedText = readIfExists(path.join(dir, `${language}.txt`));
      if (committedText === null) throw notFound(`消息 ${id} 缺少 ${language}.txt`);
      const committedParsed = this.parseFor(language, committedText);
      const draftText = readIfExists(path.join(dir, `proposed-${language}.txt`));
      const lastValidText = readIfExists(path.join(dir, `last-valid-${language}.txt`));
      const previewText =
        lastValidText !== null ? lastValidText : committedText;
      languages[language] = {
        code: language,
        label: LANGUAGES[language].label,
        locale: LANGUAGES[language].locale,
        recommendedCategories: LANGUAGES[language].recommendedCategories,
        committed: {text: committedText, parsed: describeParsed(committedParsed)},
        draft:
          draftText === null
            ? null
            : {text: draftText, parsed: describeParsed(this.parseFor(language, draftText))},
        previewText,
      };
    }
    const history = this.readHistory(id).map(({action, at}, index) => ({index, action, at}));
    return {
      id,
      name: meta.name || id,
      revision,
      languages,
      history,
      canUndo: this.readHistory(id).length > 0,
    };
  }

  saveDraft(id, language, text, baseRevision = null) {
    assertLanguage(language);
    if (typeof text !== 'string') throw badRequest('invalid-text', '草稿内容必须是字符串');
    if (!this.exists(id)) throw notFound(`消息 ${id} 不存在`);
    const dir = this.messageDir(id);
    const revision = this.revisionOf(id);
    if (baseRevision !== null && baseRevision !== undefined && baseRevision !== revision) {
      throw badRequest('stale-revision', '内容已在另一处变化，请重新打开后再编辑', {
        currentRevision: revision,
      });
    }
    const parsed = this.parseFor(language, text);
    atomicWrite(path.join(dir, `proposed-${language}.txt`), text);
    if (parsed.valid) {
      atomicWrite(path.join(dir, `last-valid-${language}.txt`), text);
    }
    const nextRevision = revision + 1;
    atomicWrite(
      path.join(dir, 'meta.json'),
      `${JSON.stringify({revision: nextRevision, savedAt: new Date().toISOString()}, null, 2)}\n`,
    );
    return {
      id,
      language,
      revision: nextRevision,
      draft: {text, parsed: describeParsed(parsed)},
      previewText: readIfExists(path.join(dir, `last-valid-${language}.txt`)) ??
        readIfExists(path.join(dir, `${language}.txt`)),
    };
  }

  discardDraft(id, language) {
    assertLanguage(language);
    if (!this.exists(id)) throw notFound(`消息 ${id} 不存在`);
    const dir = this.messageDir(id);
    removeIfExists(path.join(dir, `proposed-${language}.txt`));
    removeIfExists(path.join(dir, `last-valid-${language}.txt`));
    const revision = this.revisionOf(id) + 1;
    atomicWrite(
      path.join(dir, 'meta.json'),
      `${JSON.stringify({revision, savedAt: new Date().toISOString()}, null, 2)}\n`,
    );
    return {
      id,
      language,
      revision,
      discarded: true,
      text: readIfExists(path.join(dir, `${language}.txt`)),
    };
  }

  readHistory(id) {
    return readJson(path.join(this.messageDir(id), 'history.json'), []);
  }

  pushHistory(id, action) {
    const dir = this.messageDir(id);
    const history = this.readHistory(id);
    const files = {};
    for (const language of Object.keys(LANGUAGES)) {
      files[language] = readIfExists(path.join(dir, `${language}.txt`)) ?? '';
    }
    history.push({action, at: new Date().toISOString(), files});
    while (history.length > HISTORY_LIMIT) history.shift();
    atomicWrite(path.join(dir, 'history.json'), `${JSON.stringify(history, null, 2)}\n`);
  }

  clearDrafts(id) {
    const dir = this.messageDir(id);
    for (const language of Object.keys(LANGUAGES)) {
      removeIfExists(path.join(dir, `proposed-${language}.txt`));
      removeIfExists(path.join(dir, `last-valid-${language}.txt`));
    }
  }

  /**
   * Replace both committed language files. Every new text must already be
   * validated by the caller. Files are staged as temporary siblings and then
   * renamed, so a failure cannot leave only one language updated.
   */
  writePair(id, texts, {action, recordHistory = true} = {}) {
    const dir = this.messageDir(id);
    if (recordHistory) this.pushHistory(id, action);
    const staged = [];
    const hadDraft = Object.keys(LANGUAGES).some(
      (language) => readIfExists(path.join(dir, `proposed-${language}.txt`)) !== null,
    );
    try {
      for (const language of Object.keys(LANGUAGES)) {
        if (!Object.hasOwn(texts, language)) {
          throw badRequest('missing-language', `缺少 ${language} 文本`);
        }
        const target = path.join(dir, `${language}.txt`);
        const tmp = path.join(dir, `.${language}.txt.${crypto.randomUUID()}.tmp`);
        fs.writeFileSync(tmp, texts[language], 'utf8');
        staged.push({tmp, target});
      }
      for (const entry of staged) fs.renameSync(entry.tmp, entry.target);
    } catch (error) {
      for (const entry of staged) removeIfExists(entry.tmp);
      throw error;
    }
    const draftBefore = hadDraft;
    this.clearDrafts(id);
    const previous = readJson(path.join(dir, 'meta.json'), {});
    const revision = (Number.isInteger(previous.revision) ? previous.revision : 0) + 1;
    atomicWrite(
      path.join(dir, 'meta.json'),
      `${JSON.stringify({revision, savedAt: new Date().toISOString(), hadDraft: draftBefore}, null, 2)}\n`,
    );
    return revision;
  }
  /** Check both buffers are present and not based on an outdated revision. */
  validateBuffers(id, languages) {
    if (!languages || typeof languages !== 'object') {
      throw badRequest('missing-languages', '需要两个语言的工作文本');
    }
    const revision = this.revisionOf(id);
    const buffers = {};
    for (const language of Object.keys(LANGUAGES)) {
      const entry = languages[language];
      if (!entry || typeof entry.text !== 'string') {
        throw badRequest('missing-language', `缺少 ${language} 的工作文本`);
      }
      if (
        entry.fromRevision !== undefined &&
        entry.fromRevision !== null &&
        entry.fromRevision !== revision
      ) {
        throw badRequest('stale-revision', '内容已变化，请重新打开后再操作', {
          currentRevision: revision,
          language,
        });
      }
      buffers[language] = entry.text;
    }
    return {revision, buffers};
  }

  /** All-or-nothing submit: an invalid buffer rejects both languages. */
  submit(id, languages) {
    if (!this.exists(id)) throw notFound(`消息 ${id} 不存在`);
    const {revision, buffers} = this.validateBuffers(id, languages);
    const failures = [];
    const parsed = {};
    for (const language of Object.keys(LANGUAGES)) {
      parsed[language] = this.parseFor(language, buffers[language]);
      if (!parsed[language].valid) {
        failures.push({
          language,
          reason: 'invalid-syntax',
          message: `${language} 语法无效，提交被拒绝`,
          errors: parsed[language].errors,
        });
      }
    }
    if (failures.length > 0) {
      throw badRequest('submit-rejected', '提交被拒绝，两个文件都未写入', {
        failures,
        currentRevision: revision,
      });
    }
    const next = this.writePair(id, buffers, {action: 'submit'});
    return {
      id,
      revision: next,
      files: Object.fromEntries(
        Object.keys(LANGUAGES).map((language) => [
          language,
          {text: buffers[language], parsed: describeParsed(parsed[language])},
        ]),
      ),
    };
  }

  /**
   * Rename `from` to `to` across both language buffers and commit together.
   * The operation is rejected when any language would merge `from` into an
   * already-used parameter, or when either buffer is invalid. Reject is
   * checked for every language before anything is written.
   */
  rename(id, from, to, languages) {
    if (!this.exists(id)) throw notFound(`消息 ${id} 不存在`);
    if (typeof from !== 'string' || typeof to !== 'string') {
      throw badRequest('invalid-rename', '需要 from 与 to 两个字符串');
    }
    if (!isValidIdentifier(from)) {
      throw badRequest('invalid-source-name', `变量名 ${JSON.stringify(from)} 不符合语法`);
    }
    if (!isValidIdentifier(to)) {
      throw badRequest('invalid-target-name', `新变量名 ${JSON.stringify(to)} 不符合语法`);
    }
    if (from === to) throw badRequest('no-op-rename', '新变量名与原变量名相同');

    const {revision, buffers} = this.validateBuffers(id, languages);
    const failures = [];
    const plans = {};

    for (const language of Object.keys(LANGUAGES)) {
      const parsed = this.parseFor(language, buffers[language]);
      if (!parsed.valid) {
        failures.push({
          language,
          reason: 'invalid-syntax',
          message: `${language} 当前语法无效，先修正语法再重命名`,
          errors: parsed.errors,
        });
        continue;
      }
      const plan = planRename(parsed, from, to);
      if (!plan.ok) {
        failures.push({
          language,
          reason: plan.reason,
          message: `${language}: ${plan.message}`,
          affected: plan.affected,
          targetReferences: plan.targetReferences,
        });
        continue;
      }
      plans[language] = plan;
    }

    if (failures.length > 0) {
      throw badRequest('rename-rejected', '重命名被拒绝，两个文件都未写入', {
        failures,
        currentRevision: revision,
      });
    }

    const texts = Object.fromEntries(
      Object.keys(LANGUAGES).map((language) => [language, plans[language].text]),
    );
    const next = this.writePair(id, texts, {action: 'rename'});
    return {
      id,
      revision: next,
      from,
      to,
      files: Object.fromEntries(
        Object.keys(LANGUAGES).map((language) => [
          language,
          {
            text: texts[language],
            parsed: describeParsed(plans[language].parsed),
            affected: plans[language].affected.map((ref) => ({
              kind: ref.kind,
              path: ref.path,
              start: ref.start,
              end: ref.end,
              line: ref.line,
              column: ref.column,
              endLine: ref.endLine,
              endColumn: ref.endColumn,
              context: ref.context,
            })),
          },
        ]),
      ),
    };
  }

  /** Restore both languages to the snapshot before the last commit. */
  undo(id) {
    if (!this.exists(id)) throw notFound(`消息 ${id} 不存在`);
    const history = this.readHistory(id);
    if (history.length === 0) throw badRequest('nothing-to-undo', '没有可撤销的提交或重命名');
    const previous = history[history.length - 1];
    const texts = {};
    for (const language of Object.keys(LANGUAGES)) {
      if (typeof previous.files?.[language] !== 'string') {
        throw badRequest('undo-corrupt', '历史记录缺少语言内容');
      }
      texts[language] = previous.files[language];
    }
    // Pop before writing so a failed write leaves the history unchanged.
    history.pop();
    atomicWrite(
      path.join(this.messageDir(id), 'history.json'),
      `${JSON.stringify(history, null, 2)}\n`,
    );
    const next = this.writePair(id, texts, {action: 'undo', recordHistory: false});
    return {
      id,
      revision: next,
      reverted: previous.action,
      files: Object.fromEntries(
        Object.keys(LANGUAGES).map((language) => [
          language,
          {text: texts[language], parsed: describeParsed(this.parseFor(language, texts[language]))},
        ]),
      ),
    };
  }
}
