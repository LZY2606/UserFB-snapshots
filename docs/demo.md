# Offline message editor — startup and browser walkthrough

## Start the local service

```bash
cd <repo root>
npm start            # node server/server.mjs
# or
PORT=4173 HOST=127.0.0.1 node server/server.mjs
```

Open <http://127.0.0.1:4173/> in a normal browser. If that environment forbids
binding a local port (some managed sandboxes return `EPERM`), run the command in
a regular terminal — the service itself has no external dependency.

Optional: `MESSAGE_DATA_DIR=$PWD/data npm start` to choose where the message
pairs and drafts live. The server creates `data/` on first run and seeds four
example messages.

## Run the automated checks

```bash
node task_support/check-inputs.mjs   # materials integrity
node task_support/run-checks.mjs     # normal / counterexample / recovery
node --test test/parser.test.mjs     # extended parser/rename edge cases
```

`run-checks.mjs` drives the real modules (`core/message-syntax.mjs`,
`core/workspace.mjs`) and the real HTTP handler. The HTTP tests never bind a
socket: they emit requests into `server.createApp().server`, which in sandboxes
that block `listen()` is the only way to exercise the same router/JSON/status
code path the browser uses.

## Page layout

- Left sidebar lists messages; `● 草稿` marks a message with a pending draft.
- The two panes edit the English and Chinese versions of the same message side
  by side.
- Under each editor, the problems list shows syntax errors with their line,
  column, and exact `start–end` range in the original string. The overlay
  behind the textarea highlights those ranges (red underline) and rename
  impacts (blue = affected references, red = conflicting target references).
- Each pane previews the most recent **valid** text, using built-in
  `Intl.PluralRules` and the sample values in the inputs under the preview.

## Walkthrough with nested branches and quotes

### 1. Normal rename (published case)

1. Choose the message **Release notice / 版本提示**. English text:
   `{n, plural, one{You have {n} new '{release}' note} other{You have {n} new '{release}' notes}}`
2. In **重命名变量**, enter `n` → `count`, then click **检查影响**.
3. Expect both language blocks to be green:
   - English: 3 affected references (the plural argument plus the two real
     `{n}` uses), each with its line/column and `start–end` range.
   - Chinese: 2 affected references.
   - The literal `'{release}'` remains untouched and the quoted `{n}` in the
     sample message below also stays literal.
4. Click **执行重命名**. The banner reports both files written at the same
   revision; the editors reload with `{count, plural, …}`.

### 2. Merge rejection (counterexample)

1. Select **Cart totals / 购物车合计** (`{n} {count}` in both languages).
2. Enter `n` → `count` and click **检查影响**. Both blocks turn red with
   `拒绝：参数合并`; the target `{count}` references are outlined red.
3. Clicking **执行重命名** is disabled; if you POST the same rename via the API,
   it answers `400 rename-rejected`.
4. Inspect `data/messages/cart-totals/en.txt` and `zh.txt`: both are byte-
   identical to before. Reopen the message — the editors show the original text.

### 3. Invalid draft recovery (published case)

1. Open **Party invitation / 聚会邀请** (nested plural with interleaved quotes).
2. Delete the `other{…}` branch of the outer plural so it reads
   `{n, plural, one{…}}`, e.g. type a draft ending in a missing `other`.
3. Under the editor: `plural 必须包含 other 分支 …`, with range `0–<length>`;
   the pane border turns amber; the preview still shows the **已提交版本** text.
4. Click **重新打开**. The invalid draft is still in the editor (it was
   persisted as `proposed-en.txt`), the error range is unchanged, and the
   preview is still the last valid version (`en.txt`).
5. Click **提交** with the invalid draft: rejected with `submit-rejected`;
   `en.txt` and `zh.txt` are unchanged.
6. Fix the draft (add `other{…}`). The preview switches to **当前有效草稿**
   and **提交** succeeds; both files are written and the draft is cleared.
7. Click **撤销上次提交** to restore the exact previous pair; the preview and
   editor both show the restored committed text.

### 4. Quotes interleaved with branches

1. Open **Quoted labels / 字面量示例**:
   `It''s '{n}' on the label, but {n} items are listed`.
2. Rename `n` → `total`. Only the final `{n}` changes; `It''s` stays `It's`
   and `'{n}'` stays literal. The impact list shows exactly one position.
3. Try typing `It''s` → preview shows `It's`; type `a''''b` → preview shows
   `a''b` (each adjacent pair collapses to one quote).
4. Try an unclosed quote (`abc 'def`): an `unterminated-literal` range is
   marked from the opening quote to the end of the string.

### 5. Undo across languages

After any submit or rename, **撤销上次提交** restores both language files from
the recorded snapshot in `history.json`, discards pending drafts, and reloads
the page state. The history list in the editor payload shows the actions
(`submit`, `rename`) that can still be undone.

## API quick reference (all local)

| Method | Path | Purpose |
| --- | --- | --- |
| GET | `/api/messages` | list messages and draft flags |
| GET | `/api/messages/:id` | editor payload: committed, draft, preview, error offsets |
| PUT | `/api/messages/:id/draft/:lang` | persist draft (valid or invalid) |
| DELETE | `/api/messages/:id/draft/:lang` | discard draft |
| POST | `/api/rename-preview` | stateless impact report for both buffers |
| POST | `/api/messages/:id/rename` | transactional rename; rejects merges, writes neither file |
| POST | `/api/messages/:id/submit` | validate both languages, then write both |
| POST | `/api/messages/:id/undo` | restore the last committed snapshot |
