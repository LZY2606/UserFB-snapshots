/*
 * Feature tests for groupMode:"record" in Inputmask.
 *
 * Run with:  node task_support/verify.mjs
 *
 * The harness (task_support/run-target.mjs) imports the `cases` array below and
 * invokes every `run(check)` with the frozen assertion surface
 * check.ok / check.equal / check.deepEqual / check.throws (node:assert/strict).
 * The three case names are fixed: records, groups, adapter.
 *
 * The DOM assertions run against real happy-dom elements and the production
 * event chain (keydown -> keyEvent -> processKeypress -> writeBuffer -> input
 * notification), exactly like task_support/baseline.mjs.
 */

import { Window } from "happy-dom";

// happy-dom globals must exist BEFORE the library modules are evaluated,
// because lib/core/window.js captures `window` at import time.
const win = new Window();
for (const key of [
  "window",
  "document",
  "navigator",
  "HTMLElement",
  "Element",
  "Event",
  "CustomEvent",
  "InputEvent",
  "KeyboardEvent"
]) {
  Object.defineProperty(globalThis, key, {
    value: key === "window" ? win : win[key],
    configurable: true
  });
}

const { default: Inputmask, createInputmaskAdapter } = await import(
  "../lib/index.js"
);

const RECORD_MASK = "(99-99;){1,3}";
const FULL_DISPLAY = "12-34;56-78;90-12;";
const HOLE_DISPLAY = "12-34;__-__;90-12;";
const AFTER_FIRST_DELETE = "23-4_;56-78;90-12;";

const tick = (ms = 10) => new Promise((resolve) => setTimeout(resolve, ms));

const envs = [];

function mountRecord(options = {}) {
  const el = document.createElement("input");
  el.setAttribute("type", "text");
  document.body.appendChild(el);
  const adapter = createInputmaskAdapter(el, {
    mask: RECORD_MASK,
    groupMode: "record",
    clearMaskOnLostFocus: false,
    ...options
  });
  adapter.mount();
  el.focus();
  const env = { el, adapter, im: el.inputmask };
  envs.push(env);
  return env;
}

function press(el, key, init = {}) {
  el.dispatchEvent(
    new KeyboardEvent("keydown", {
      key,
      bubbles: true,
      cancelable: true,
      ...init
    })
  );
}

function pasteText(el, text) {
  const event = new Event("paste", { bubbles: true, cancelable: true });
  Object.defineProperty(event, "clipboardData", {
    value: { getData: () => text }
  });
  el.dispatchEvent(event);
}

function pasteInputEvent(el) {
  el.dispatchEvent(
    new InputEvent("input", {
      inputType: "insertFromPaste",
      bubbles: true,
      cancelable: true
    })
  );
}

function holeGroups() {
  return [
    { index: 0, unmaskedValue: "1234", state: "valid" },
    { index: 1, unmaskedValue: "", state: "empty" },
    { index: 2, unmaskedValue: "9012", state: "valid" }
  ];
}

function afterDeleteGroups() {
  return [
    { index: 0, unmaskedValue: "234", state: "partial" },
    { index: 1, unmaskedValue: "5678", state: "valid" },
    { index: 2, unmaskedValue: "9012", state: "valid" }
  ];
}

export const cases = [
  {
    name: "records",
    async run(check) {
      const recordOptions = {
        mask: RECORD_MASK,
        groupMode: "record",
        clearMaskOnLostFocus: false
      };

      // Lexer/format entry points: raw characters fill group widths in order,
      // and a complete masked string with placeholders restores by position.
      check.equal(
        Inputmask.format("123456789012", recordOptions),
        FULL_DISPLAY
      );
      check.equal(
        Inputmask.format(HOLE_DISPLAY, recordOptions),
        HOLE_DISPLAY
      );
      check.equal(
        Inputmask.format("1234", {
          mask: "(99-99;){2,3}",
          groupMode: "record"
        }),
        "12-34;__-__;__-__;"
      );
      check.equal(
        Inputmask.format("123456789012", {
          mask: "(99-99;){3}",
          groupMode: "record"
        }),
        FULL_DISPLAY
      );

      // Ordinary masks are untouched by the new mode.
      check.equal(Inputmask.format("123456", { mask: "99-99-99" }), "12-34-56");
      check.equal(Inputmask.isValid("12-34", { mask: "99-99" }), true);
      check.equal(Inputmask.isValid("12-3_", { mask: "99-99" }), false);

      // Headless instance API + the headline deletion through the real session
      // chain (setSelection -> delete -> handleRemoveKey -> record plan).
      const headless = Inputmask(recordOptions);
      check.equal(typeof headless.getGroups, "function");
      headless.ensureInitialized();
      headless.setValue(HOLE_DISPLAY);
      check.equal(headless.getValue(), HOLE_DISPLAY);
      check.deepEqual(headless.getGroups(), holeGroups());
      check.equal(headless.isComplete(), true); // min=1, two valid records

      const edited = Inputmask(recordOptions);
      edited.ensureInitialized();
      edited.setValue("123456789012");
      edited.setSelection(0, 1);
      edited.delete("delete");
      check.equal(edited.getValue(), AFTER_FIRST_DELETE);
      check.deepEqual(edited.getGroups(), afterDeleteGroups());
      check.equal(edited.isComplete(), false); // partial non-empty record blocks

      // Unsupported combinations must fail explicitly before mounting.
      const unsupported = [
        "(99|aa){1,3}", // branch / alternation
        "(9[0-9]){1,3}", // nested optional/character block
        "((99-99;)){1,3}", // nested group
        "(99-99;){1,3}?", // trailing other quantifier
        "(99-99;)*", // unlimited quantifier
        "(99-99;){1,}", // open finite-looking range
        "(99-99;){0,3}", // lower bound 0
        "(99-99;){1,3}x", // trailing mask content
        "[99-99;]{1,3}", // optional markers around the group
        "99-99;{1,3}" // no parenthesized group
      ];
      for (const badMask of unsupported) {
        check.throws(
          () => Inputmask.format("12", { mask: badMask, groupMode: "record" }),
          /groupMode.*record|record.*groupMode/i,
          `expected explicit error for mask ${badMask}`
        );
      }

      // The same error is raised by the adapter mount path (before the element
      // is masked), not just by the headless formatter.
      const badEl = document.createElement("input");
      badEl.setAttribute("type", "text");
      document.body.appendChild(badEl);
      check.throws(
        () =>
          createInputmaskAdapter(badEl, {
            mask: "(99|aa){1,3}",
            groupMode: "record"
          }).mount(),
          /groupMode/i
      );

      // RTL / numericInput layouts are outside the supported LTR record scope.
      check.throws(
        () =>
          Inputmask.format("12", {
            mask: RECORD_MASK,
            groupMode: "record",
            numericInput: true
          }),
        /RTL|record/i
      );
    }
  },

  {
    name: "groups",
    async run(check) {
      // Empty fixed slots are reported as empty for every index.
      const emptyEnv = mountRecord();
      check.deepEqual(emptyEnv.adapter.getGroups(), [
        { index: 0, unmaskedValue: "", state: "empty" },
        { index: 1, unmaskedValue: "", state: "empty" },
        { index: 2, unmaskedValue: "", state: "empty" }
      ]);
      check.equal(emptyEnv.im.getGroups().length, 3);

      // A short raw assignment fills only the first group width -> partial.
      emptyEnv.adapter.setValue("12");
      check.deepEqual(emptyEnv.adapter.getGroups(), [
        { index: 0, unmaskedValue: "12", state: "partial" },
        { index: 1, unmaskedValue: "", state: "empty" },
        { index: 2, unmaskedValue: "", state: "empty" }
      ]);
      check.equal(emptyEnv.adapter.isComplete(), false);

      // Middle empty group round-trips through setValue and getGroups; the
      // instance and the adapter return the same fixed-index snapshots and
      // every call returns an independent snapshot.
      const holeEnv = mountRecord();
      holeEnv.adapter.setValue(HOLE_DISPLAY);
      check.equal(holeEnv.el.value, HOLE_DISPLAY);
      check.deepEqual(holeEnv.adapter.getGroups(), holeGroups());
      check.deepEqual(holeEnv.im.getGroups(), holeGroups());
      const snapshotA = holeEnv.adapter.getGroups();
      snapshotA[0].state = "mutated";
      snapshotA.push({ index: 99 });
      const snapshotB = holeEnv.adapter.getGroups();
      check.equal(snapshotB.length, 3);
      check.equal(snapshotB[0].state, "valid");
      check.deepEqual(snapshotB, holeGroups());
      // Existing unmaskedvalue still concatenates the actual characters only.
      check.equal(holeEnv.adapter.getUnmaskedValue(), "12349012");
      check.equal(holeEnv.adapter.isComplete(), true);

      // Synchronous groupValidator: a full but semantically invalid record is
      // kept in the input for correction, completion stays false.
      const validatorIndexes = new Set();
      const validatingEnv = mountRecord({
        groupValidator: (record) => {
          validatorIndexes.add(record.index);
          return record.unmaskedValue !== "0012";
        }
      });
      validatingEnv.adapter.setValue("00-12;56-78;90-12;");
      const invalidGroups = validatingEnv.adapter.getGroups();
      check.deepEqual(
        invalidGroups.map((group) => group.state),
        ["invalid", "valid", "valid"]
      );
      check.equal(
        validatingEnv.el.value,
        "00-12;56-78;90-12;",
        "semantically invalid full group stays editable"
      );
      check.equal(validatingEnv.adapter.isComplete(), false);
      check.deepEqual([...validatorIndexes].sort(), [0, 1, 2]);

      // The validator is not invoked for empty records (middle hole).
      const holeValidatorIndexes = new Set();
      const holeValidatingEnv = mountRecord({
        groupValidator: (record) => {
          holeValidatorIndexes.add(record.index);
          return true;
        }
      });
      holeValidatingEnv.adapter.setValue(HOLE_DISPLAY);
      check.deepEqual([...holeValidatorIndexes].sort(), [0, 2]);
      check.deepEqual(
        holeValidatingEnv.adapter.getGroups().map((group) => group.state),
        ["valid", "empty", "valid"]
      );

      // Correct the invalid record through the real DOM selection+typing chain.
      validatingEnv.el.setSelectionRange(0, 1);
      press(validatingEnv.el, "1");
      check.equal(validatingEnv.el.value, "10-12;56-78;90-12;");
      check.deepEqual(
        validatingEnv.adapter.getGroups().map((group) => group.state),
        ["valid", "valid", "valid"]
      );
      check.equal(validatingEnv.adapter.isComplete(), true);

      // Quantifier lower bound drives completeness; a hole in the middle does
      // not affect the records after it.
      const minEnv = mountRecord({ mask: "(99-99;){2,3}" });
      minEnv.adapter.setValue("12-34;__-__;__-__;");
      check.equal(minEnv.adapter.getGroups().length, 3);
      check.equal(minEnv.adapter.isComplete(), false); // only one non-empty

      minEnv.adapter.setValue("12-34;56-78;__-__;");
      check.equal(minEnv.adapter.isComplete(), true); // two required records

      minEnv.adapter.setValue("12-34;__-__;90-12;");
      check.equal(
        minEnv.el.value,
        "12-34;__-__;90-12;",
        "middle hole preserved with {2,3}"
      );
      check.equal(
        minEnv.adapter.isComplete(),
        true,
        "two valid non-empty records satisfy min despite the middle hole"
      );
      check.deepEqual(minEnv.adapter.getGroups(), [
        { index: 0, unmaskedValue: "1234", state: "valid" },
        { index: 1, unmaskedValue: "", state: "empty" },
        { index: 2, unmaskedValue: "9012", state: "valid" }
      ]);
    }
  },

  {
    name: "adapter",
    async run(check) {
      // Adapter + instance both expose getGroups in record mode.
      const env = mountRecord();
      check.equal(typeof env.adapter.getGroups, "function");
      check.equal(typeof env.adapter.getInstance().getGroups, "function");

      // Headline cross-record-free deletion through the adapter change payload.
      const changes = [];
      const unsubscribe = env.adapter.on((payload) => changes.push(payload));
      env.adapter.setValue("123456789012");
      check.equal(changes.length, 0, "programmatic setValue is not a user edit");
      check.equal(env.el.value, FULL_DISPLAY);

      env.el.setSelectionRange(0, 1);
      press(env.el, "Delete");
      check.equal(env.el.value, AFTER_FIRST_DELETE);
      check.equal(env.el.selectionStart, 0);
      check.equal(env.el.selectionEnd, 0);
      check.equal(changes.length, 1);
      const payload = changes.at(-1);
      check.equal(payload.maskedValue, AFTER_FIRST_DELETE);
      check.equal(payload.maskedValue, env.el.value);
      check.equal(payload.unmaskedValue, "23456789012");
      check.equal(payload.isComplete, false);
      check.deepEqual(payload.groups, afterDeleteGroups());
      check.ok(payload.event && payload.event.type === "input");
      unsubscribe();

      // Real DOM caret progression and complete/incomplete notifications.
      let completeSpyCount = 0;
      let incompleteSpyCount = 0;
      const notifyEnv = mountRecord({
        oncomplete: () => {
          completeSpyCount++;
        },
        onincomplete: () => {
          incompleteSpyCount++;
        }
      });
      const domComplete = [];
      const domIncomplete = [];
      notifyEnv.el.addEventListener("complete", () => domComplete.push(1));
      notifyEnv.el.addEventListener("incomplete", () => domIncomplete.push(1));
      const typingPayloads = [];
      notifyEnv.adapter.on((p) =>
        typingPayloads.push({ payload: p, elValueAtEmit: notifyEnv.el.value })
      );
      await tick(10); // let the deferred focus handler settle
      notifyEnv.el.setSelectionRange(0, 0);
      const caretSteps = [];
      for (const key of "123456789012") {
        press(notifyEnv.el, key);
        caretSteps.push(notifyEnv.el.selectionStart);
      }
      check.equal(notifyEnv.el.value, FULL_DISPLAY);
      check.deepEqual(caretSteps, [1, 3, 4, 6, 7, 9, 10, 12, 13, 15, 16, 18]);
      check.equal(notifyEnv.adapter.isComplete(), true);
      check.equal(typingPayloads.length, 12);
      for (const entry of typingPayloads) {
        const p = entry.payload;
        check.equal(p.groups.length, 3, "payload carries all fixed groups");
        check.equal(p.maskedValue, entry.elValueAtEmit,
          "display value and payload come from the same edit state");
      }
      check.equal(typingPayloads.at(-1).payload.maskedValue, FULL_DISPLAY);
      check.deepEqual(typingPayloads.at(-1).payload.groups, [
        { index: 0, unmaskedValue: "1234", state: "valid" },
        { index: 1, unmaskedValue: "5678", state: "valid" },
        { index: 2, unmaskedValue: "9012", state: "valid" }
      ]);
      check.equal(typingPayloads.at(-1).payload.isComplete, true);
      await tick(30);
      check.ok(completeSpyCount > 0, "oncomplete notified");
      check.ok(domComplete.length > 0, "DOM complete event fired");

      notifyEnv.el.setSelectionRange(0, 1);
      press(notifyEnv.el, "Delete");
      check.equal(notifyEnv.el.value, AFTER_FIRST_DELETE);
      notifyEnv.el.blur();
      await tick(30);
      check.ok(incompleteSpyCount > 0, "onincomplete notified on blur");
      check.ok(domIncomplete.length > 0, "DOM incomplete event fired");

      // Collapsed-selection caret rules: Backspace finds the nearest editable
      // position to the left (skipping literals) and collapses inside its record;
      // Delete finds the nearest editable position to the right.
      const caretBsEnv = mountRecord();
      caretBsEnv.adapter.setValue(FULL_DISPLAY);
      caretBsEnv.el.setSelectionRange(1, 1); // before the second digit of group 1
      press(caretBsEnv.el, "Backspace");
      check.equal(caretBsEnv.el.value, AFTER_FIRST_DELETE);
      check.equal(caretBsEnv.el.selectionStart, 0);
      check.deepEqual(caretBsEnv.adapter.getGroups()[0], {
        index: 0,
        unmaskedValue: "234",
        state: "partial"
      });

      const caretDelEnv = mountRecord();
      caretDelEnv.adapter.setValue(FULL_DISPLAY);
      caretDelEnv.el.setSelectionRange(2, 2); // caret sits on the '-' literal
      press(caretDelEnv.el, "Delete");
      check.equal(caretDelEnv.el.value, "12-4_;56-78;90-12;");
      check.equal(caretDelEnv.el.selectionStart, 3); // targeted editable slot
      check.deepEqual(caretDelEnv.adapter.getGroups()[0], {
        index: 0,
        unmaskedValue: "124",
        state: "partial"
      });

      // A within-record insertion shifts only that record's characters.
      const insertEnv = mountRecord();
      insertEnv.adapter.setValue("12-__;__-__;__-__;");
      insertEnv.el.setSelectionRange(1, 1);
      press(insertEnv.el, "9");
      check.equal(insertEnv.el.value, "19-2_;__-__;__-__;");
      check.equal(insertEnv.el.selectionStart, 3);

      // Wide cross-record selection delete clears each record locally and
      // leaves the untouched third record in its original position.
      const crossDeleteEnv = mountRecord();
      crossDeleteEnv.adapter.setValue(FULL_DISPLAY);
      crossDeleteEnv.el.setSelectionRange(0, 12);
      press(crossDeleteEnv.el, "Delete");
      check.equal(crossDeleteEnv.el.value, "__-__;__-__;90-12;");
      check.deepEqual(crossDeleteEnv.adapter.getGroups(), [
        { index: 0, unmaskedValue: "", state: "empty" },
        { index: 1, unmaskedValue: "", state: "empty" },
        { index: 2, unmaskedValue: "9012", state: "valid" }
      ]);

      // Cross-record selection typing: cleared records collapse, the new char
      // lands in the selection-start record; an illegal keystroke is rejected
      // atomically (value + selection + no notification) and typing continues.
      const crossTypeEnv = mountRecord();
      const crossChanges = [];
      crossTypeEnv.adapter.on((p) => crossChanges.push(p));
      crossTypeEnv.adapter.setValue(FULL_DISPLAY);
      crossTypeEnv.el.setSelectionRange(0, 12);
      press(crossTypeEnv.el, "8");
      check.equal(crossTypeEnv.el.value, "8_-__;__-__;90-12;");
      check.equal(crossChanges.length, 1);
      check.equal(crossChanges.at(-1).groups[0].unmaskedValue, "8");
      check.equal(crossChanges.at(-1).groups[0].state, "partial");

      crossTypeEnv.el.setSelectionRange(0, 0);
      press(crossTypeEnv.el, "x"); // illegal for a 9 definition
      check.equal(crossTypeEnv.el.value, "8_-__;__-__;90-12;");
      check.equal(crossTypeEnv.el.selectionStart, 0);
      check.equal(crossChanges.length, 1, "rejected edit emits no payload");

      press(crossTypeEnv.el, "7");
      check.equal(crossTypeEnv.el.value, "78-__;__-__;90-12;");
      check.equal(crossChanges.length, 2);
      check.equal(crossChanges.at(-1).groups[0].unmaskedValue, "78");
      check.equal(crossChanges.at(-1).maskedValue, crossTypeEnv.el.value);

      // Inserting into a full record overflows the fixed group: the whole
      // keystroke is rejected and the next record is never displaced.
      const fullInsertEnv = mountRecord();
      const fullChanges = [];
      fullInsertEnv.adapter.on((p) => fullChanges.push(p));
      fullInsertEnv.adapter.setValue(FULL_DISPLAY);
      fullInsertEnv.el.setSelectionRange(0, 0);
      press(fullInsertEnv.el, "9");
      check.equal(fullInsertEnv.el.value, FULL_DISPLAY);
      check.equal(fullInsertEnv.el.selectionStart, 0);
      check.equal(fullChanges.length, 0, "overflow insert emits nothing");
      check.deepEqual(fullInsertEnv.adapter.getGroups(), [
        { index: 0, unmaskedValue: "1234", state: "valid" },
        { index: 1, unmaskedValue: "5678", state: "valid" },
        { index: 2, unmaskedValue: "9012", state: "valid" }
      ]);

      // Paste with semicolons writes record by record from the caret record.
      const pasteEnv = mountRecord();
      const pasteChanges = [];
      pasteEnv.adapter.on((p) => pasteChanges.push(p));
      await tick(10);
      pasteEnv.el.setSelectionRange(0, 0);
      pasteText(pasteEnv.el, "12-34;56-78;90-12;");
      check.equal(pasteEnv.el.value, FULL_DISPLAY);
      check.equal(pasteChanges.length, 1);
      check.deepEqual(pasteChanges.at(-1).groups, [
        { index: 0, unmaskedValue: "1234", state: "valid" },
        { index: 1, unmaskedValue: "5678", state: "valid" },
        { index: 2, unmaskedValue: "9012", state: "valid" }
      ]);
      // The browser-style follow-up input event re-applies the value through
      // the normal checkVal chain and stays a stable round-trip. That native
      // input event also reaches the adapter listener by design, so reset the
      // payload log before the atomic-rejection checks.
      pasteInputEvent(pasteEnv.el);
      await tick(10);
      check.equal(pasteEnv.el.value, FULL_DISPLAY);
      pasteChanges.length = 0;

      // Exceeding the maximum record count rejects the whole paste.
      pasteEnv.el.setSelectionRange(12, 12);
      pasteText(pasteEnv.el, "1111;2222");
      check.equal(pasteEnv.el.value, FULL_DISPLAY);
      check.equal(pasteEnv.el.selectionStart, 12);
      check.equal(pasteChanges.length, 0, "rejected paste emits no payload");

      // Semicolon-less paste is confined to the current record; overflow and
      // illegal characters reject atomically.
      const pasteSingleEnv = mountRecord();
      pasteSingleEnv.adapter.setValue(FULL_DISPLAY);
      const singleChanges = [];
      pasteSingleEnv.adapter.on((p) => singleChanges.push(p));
      pasteSingleEnv.el.setSelectionRange(12, 12);
      pasteText(pasteSingleEnv.el, "4321");
      check.equal(pasteSingleEnv.el.value, "12-34;56-78;43-21;");
      check.deepEqual(pasteSingleEnv.adapter.getGroups()[2], {
        index: 2,
        unmaskedValue: "4321",
        state: "valid"
      });
      pasteSingleEnv.el.setSelectionRange(0, 0);
      pasteText(pasteSingleEnv.el, "12345"); // 5 editable chars -> overflow
      check.equal(pasteSingleEnv.el.value, "12-34;56-78;43-21;");
      check.equal(singleChanges.length, 1);
      pasteText(pasteSingleEnv.el, "12x4"); // illegal character
      check.equal(pasteSingleEnv.el.value, "12-34;56-78;43-21;");
      check.equal(singleChanges.length, 1);

      // Default mode control: the same quantified mask keeps the classic
      // cross-record pull-on-delete behaviour and no getGroups API.
      const defaultEl = document.createElement("input");
      defaultEl.setAttribute("type", "text");
      document.body.appendChild(defaultEl);
      const defaultAdapter = createInputmaskAdapter(defaultEl, {
        mask: RECORD_MASK,
        clearMaskOnLostFocus: false
      });
      defaultAdapter.mount();
      defaultEl.focus();
      const defaultChanges = [];
      defaultAdapter.on((p) => defaultChanges.push(p));
      defaultAdapter.setValue("123456789012");
      defaultEl.setSelectionRange(0, 1);
      press(defaultEl, "Delete");
      check.equal(defaultEl.value, "23-45;67-89;01-2_;");
      check.equal(typeof defaultAdapter.getGroups, "undefined");
      check.equal(typeof defaultEl.inputmask.getGroups, "undefined");
      check.equal(defaultChanges.at(-1).groups, undefined);
      defaultAdapter.destroy();

      // Tear down every record env and release the happy-dom window.
      for (const env of envs) {
        try {
          env.adapter.destroy();
        } catch (e) {
          // already torn down by an earlier assertion path
        }
      }
      await tick(20);
      await win.happyDOM.abort();
    }
  }
];
