/**
 * Grouped (drill-down) combobox tests.
 *
 * These exercise real DOM rows and event dispatch against the production
 * modules, not isolated state helpers.
 */
export async function run({ AutoComplete, assert, document }) {
  const tick = () => new Promise((resolve) => setTimeout(resolve, 20));

  const GROUPS = [
    { kind: "group", id: "hardware", label: "硬件" },
    { kind: "group", id: "software", label: "软件" },
  ];
  const HW_ITEMS = [
    { kind: "item", id: "keyboard", label: "键盘" },
    { kind: "item", id: "headset", label: "耳机" },
  ];
  const SW_ITEMS = [
    { kind: "item", id: "editor", label: "编辑器" },
    { kind: "item", id: "browser", label: "浏览器" },
  ];

  // A source whose calls are resolved manually by the tests
  const controller = () => {
    const calls = [];
    const src = (query, scope) =>
      new Promise((resolve, reject) => {
        calls.push({ query, groupId: scope.groupId, resolve, reject });
      });
    src.calls = calls;
    src.last = () => calls[calls.length - 1];
    return src;
  };

  const mount = (src, extra = {}) => {
    const input = document.createElement("input");
    document.querySelector("main").append(input);
    return new AutoComplete({
      selector: () => input,
      grouping: true,
      threshold: 0,
      data: { cache: false, keys: ["label"], src },
      resultItem: { selected: "active" },
      ...extra,
    });
  };

  const type = (ctx, value) => {
    ctx.input.value = value;
    ctx.input.dispatchEvent(new InputEvent("input", { bubbles: true }));
  };
  const press = (ctx, key, keyCode) =>
    ctx.input.dispatchEvent(
      new KeyboardEvent("keydown", { key, keyCode, bubbles: true, cancelable: true })
    );
  const clickRow = (ctx, index) =>
    ctx.list.children[index].dispatchEvent(new MouseEvent("click", { bubbles: true }));

  const recorded = (ctx, name) => {
    const events = [];
    ctx.input.addEventListener(name, (event) => events.push(event.detail));
    return events;
  };

  /* ------------------------------------------------------------------ *
   * 1. Root browsing with an empty query, duplicate labels, mouse entry
   * ------------------------------------------------------------------ */
  const duplicateCalls = [];
  const duplicateSrc = (query, scope) => {
    duplicateCalls.push({ query, groupId: scope.groupId });
    if (scope.groupId === "second")
      return [{ kind: "item", id: "leaf", label: "重复组里的条目" }];
    return [
      { kind: "group", id: "first", label: "重复" },
      { kind: "group", id: "second", label: "重复" },
    ];
  };

  const ctx1 = mount(duplicateSrc);
  ctx1.input.focus();
  ctx1.start("");
  await tick();
  assert(ctx1.list.children.length === 2, "empty query renders root groups");
  assert(ctx1.isOpen, "root list opens for browsable groups");
  assert(
    ctx1.list.children[0].getAttribute("data-kind") === "group",
    "group rows are marked"
  );

  const selections1 = recorded(ctx1, "selection");
  const groupChanges1 = recorded(ctx1, "groupchange");
  ctx1.select(1);
  await tick();
  assert(ctx1.currentGroup === "second", "select(index) enters the group by id");
  assert(selections1.length === 0, "entering a group emits no selection");
  assert(ctx1.input.value === "", "entering a group clears the query");
  assert(
    !ctx1.input.value.includes("重复"),
    "the group label is never written as a submitted value"
  );
  assert(groupChanges1.length === 1, "one groupchange on entry");
  assert(
    groupChanges1[0].groupId === "second" && groupChanges1[0].query === "",
    "groupchange detail carries groupId and query"
  );
  assert(
    ctx1.feedback.results[0].value.id === "leaf",
    "the group scope only exposes leaf items"
  );
  assert(
    ctx1.list.textContent.includes("重复组里的条目"),
    "leaf candidate is rendered after entering"
  );

  // Duplicate labels are distinguished by id
  ctx1.leaveGroup();
  await tick();
  assert(ctx1.currentGroup === null, "leaveGroup resets currentGroup");
  assert(groupChanges1.length === 2, "leaving emits exactly one groupchange");
  assert(
    groupChanges1[1].groupId === null,
    "leave groupchange reports the root scope"
  );

  // Mouse entry into the second duplicate label
  clickRow(ctx1, 1);
  await tick();
  assert(ctx1.currentGroup === "second", "mouse click enters the duplicate-labeled group");
  assert(
    duplicateCalls.at(-1).groupId === "second" && duplicateCalls.at(-1).query === "",
    "mouse entry uses the same production path as select()"
  );
  ctx1.leaveGroup();
  await tick();

  /* ------------------------------------------------------------------ *
   * 2. Keyboard entry and leaf confirmation (selection semantics)
   * ------------------------------------------------------------------ */
  const ctx2 = mount(duplicateSrc);
  ctx2.start("");
  await tick();
  const selections2 = recorded(ctx2, "selection");
  press(ctx2, "ArrowDown", 40);
  assert(ctx2.cursor === 0, "ArrowDown focuses the first group row");
  assert(
    ctx2.list.children[0].id === ctx2.input.getAttribute("aria-activedescendant"),
    "aria-activedescendant points at the real group row"
  );
  press(ctx2, "Enter", 13);
  await tick();
  assert(ctx2.currentGroup === "first", "ArrowDown + Enter enters the group");
  assert(selections2.length === 0, "keyboard group entry emits no selection");

  const leafItems = [{ kind: "item", id: "keyboard", label: "键盘" }];
  ctx2.data.src = () => leafItems;
  type(ctx2, "键");
  await tick();
  assert(
    ctx2.feedback.query === "键" && ctx2.currentGroup === "first",
    "typing continues inside the active group"
  );
  press(ctx2, "ArrowDown", 40);
  press(ctx2, "Enter", 13);
  assert(selections2.length === 1, "Enter confirms a published leaf item");
  assert(
    selections2[0].selection.value.id === "keyboard",
    "selection.detail.selection.value is the confirmed record"
  );
  assert(!ctx2.isOpen, "confirming a leaf closes the list");

  // Mouse and select(index) confirm leaves the same way
  const ctx3 = mount(() => leafItems);
  const selections3 = recorded(ctx3, "selection");
  ctx3.start("");
  await tick();
  clickRow(ctx3, 0);
  await tick();
  assert(selections3.length === 1, "mouse click confirms a leaf item");
  assert(
    selections3[0].selection.value.id === "keyboard",
    "mouse confirmation uses the selection detail"
  );
  ctx3.start("");
  await tick();
  ctx3.select(0);
  await tick();
  assert(selections3.length === 2, "select(index) also confirms published leaves");
  assert(!ctx3.isOpen, "select(index) closes the list after confirmation");

  /* ------------------------------------------------------------------ *
   * 3. Leaving restores the root query and the active group row by id
   * ------------------------------------------------------------------ */
  const src4 = (query, scope) => {
    if (scope.groupId === "hardware") return HW_ITEMS;
    if (query === "硬") return [GROUPS[0]];
    return GROUPS;
  };
  const ctx4 = mount(src4);
  const changes4 = recorded(ctx4, "groupchange");
  type(ctx4, "硬");
  await tick();
  assert(ctx4.isOpen && ctx4.list.children.length === 1, "filtered root list is shown");
  ctx4.select(0);
  await tick();
  assert(ctx4.currentGroup === "hardware", "entered filtered group");
  ctx4.input.value = "";
  ctx4.leaveGroup();
  await tick();
  assert(ctx4.input.value === "硬", "leaveGroup restores the pre-entry root query");
  assert(ctx4.currentGroup === null, "root scope restored");
  assert(
    ctx4.feedback.query === "硬" && ctx4.list.textContent.includes("硬件"),
    "root candidates are refetched with the restored query"
  );
  assert(ctx4.cursor === 0, "the original group option is restored by id");
  assert(
    ctx4.input.getAttribute("aria-activedescendant") === ctx4.list.children[0].id,
    "restored active descendant points at the group row"
  );
  assert(changes4.at(-1).groupId === null && changes4.at(-1).query === "硬",
    "leaving announces the root query");

  // When the group option disappeared, no row becomes active
  let rootRounds = 0;
  const ctx5 = mount((query, scope) => {
    if (scope.groupId === null) {
      rootRounds += 1;
      return rootRounds === 1 ? GROUPS : [GROUPS[1]];
    }
    return HW_ITEMS;
  });
  ctx5.start("");
  await tick();
  ctx5.select(0);
  await tick();
  ctx5.input.value = "";
  ctx5.leaveGroup();
  await tick();
  assert(
    ctx5.currentGroup === null && ctx5.cursor === -1,
    "missing original group leaves no active row"
  );
  assert(
    ctx5.input.getAttribute("aria-activedescendant") === null,
    "active descendant is cleared when the group is gone"
  );

  /* ------------------------------------------------------------------ *
   * 4. Escape behavior in both scopes
   * ------------------------------------------------------------------ */
  const clears = recorded(ctx1, "clear");
  ctx1.start("");
  await tick();
  ctx1.input.value = "root";
  press(ctx1, "Escape", 27);
  assert(ctx1.input.value === "", "root Escape clears the input");
  assert(!ctx1.isOpen, "root Escape closes the root list");
  assert(clears.length === 1, "root Escape emits clear");

  ctx1.start("");
  await tick();
  ctx1.select(0);
  await tick();
  press(ctx1, "Escape", 27);
  await tick();
  assert(ctx1.currentGroup === null, "Escape inside a group leaves the group");
  assert(
    ctx1.isOpen && ctx1.list.textContent.includes("重复"),
    "Escape restores the root candidates"
  );

  /* ------------------------------------------------------------------ *
   * 5. Out-of-order responses across scopes and within one scope
   * ------------------------------------------------------------------ */
  const src6 = controller();
  const ctx6 = mount(src6);
  ctx6.start("");
  await tick();
  src6.calls[0].resolve(GROUPS);
  await tick();
  assert(ctx6.list.children.length === 2, "controlled root rendered");

  const responses6 = [];
  ctx6.input.addEventListener("response", (event) => responses6.push(event.detail));
  const errors6 = [];
  ctx6.input.addEventListener("fetcherror", (event) => errors6.push(event.detail));

  type(ctx6, "根");
  await tick();
  assert(src6.last().groupId === null && src6.last().query === "根", "pending root request");
  // Enter a group while the root request is still pending
  clickRow(ctx6, 0);
  await tick();
  assert(ctx6.currentGroup === "hardware", "entered group while root request pending");
  assert(src6.last().groupId === "hardware", "group request issued");
  assert(!ctx6.isOpen, "the root list is taken down immediately");

  src6.last().resolve(HW_ITEMS);
  await tick();
  assert(ctx6.isOpen && ctx6.list.textContent.includes("键盘"), "group results published");
  assert(ctx6.feedback.query === "", "group feedback uses the empty group query");

  // Late root outcome must not touch any state
  const rootPending = src6.calls[1];
  rootPending.resolve([{ kind: "item", id: "late", label: "迟到根候选" }]);
  await tick();
  assert(ctx6.currentGroup === "hardware", "late root success keeps the group scope");
  assert(
    !ctx6.list.textContent.includes("迟到根候选"),
    "late root success does not repaint the group list"
  );
  assert(ctx6.groupHint.textContent === "硬件", "late root success keeps the scope hint");

  // Late rejection is equally inert and never emits fetcherror
  src6.calls[1].reject(new Error("late root failure"));
  await tick();
  assert(errors6.length === 0, "late root rejection emits no fetcherror");
  assert(responses6.length === 1, "only the current response is published");

  // Same scope, out-of-order: newest query wins
  type(ctx6, "键");
  await tick();
  const older6 = src6.last();
  type(ctx6, "键盘");
  await tick();
  const newer6 = src6.last();
  newer6.resolve([{ kind: "item", id: "k2", label: "键盘-新结果" }]);
  await tick();
  assert(ctx6.list.textContent.includes("新结果"), "newest query is published");
  older6.resolve([{ kind: "item", id: "k1", label: "键盘-旧结果" }]);
  await tick();
  assert(!ctx6.list.textContent.includes("旧结果"), "older same-scope success is ignored");
  assert(ctx6.feedback.query === "键盘", "older same-scope response cannot change feedback");

  // Leaving and re-entering the same scope with the same text still
  // invalidates the old request: identity is not the query text.
  ctx6.leaveGroup();
  await tick();
  const leaving6 = src6.last();
  leaving6.resolve(GROUPS);
  await tick();
  ctx6.start("");
  await tick();
  if (src6.last().groupId === null) {
    src6.last().resolve(GROUPS);
    await tick();
  }
  clickRow(ctx6, 0);
  await tick();
  assert(ctx6.currentGroup === "hardware", "re-entered the same group");
  const staleReenter = src6.last();
  type(ctx6, "键盘");
  await tick();
  const freshReenter = src6.last();
  freshReenter.resolve([{ kind: "item", id: "fresh", label: "键盘-新范围结果" }]);
  await tick();
  staleReenter.resolve([{ kind: "item", id: "stale", label: "键盘-旧范围结果" }]);
  await tick();
  assert(
    ctx6.list.textContent.includes("新范围结果") &&
      !ctx6.list.textContent.includes("旧范围结果"),
    "leave/re-enter with identical text cannot revive an old request"
  );

  /* ------------------------------------------------------------------ *
   * 6. close() and unInit() cancel in-flight publication
   * ------------------------------------------------------------------ */
  const src7 = controller();
  const ctx7 = mount(src7);
  const events7 = [];
  for (const name of ["response", "results", "selection", "fetcherror"])
    ctx7.input.addEventListener(name, (event) => events7.push([name, event.detail]));

  ctx7.start("");
  await tick();
  src7.calls[0].resolve(GROUPS);
  await tick();
  type(ctx7, "待");
  await tick();
  const pending7 = src7.last();
  ctx7.close();
  assert(!ctx7.isOpen, "close takes down the list");
  pending7.resolve([{ kind: "item", id: "closed-late", label: "关闭后的迟到结果" }]);
  await tick();
  assert(
    !ctx7.list.textContent.includes("关闭后的迟到结果"),
    "late success after close does not reopen the list"
  );
  assert(!ctx7.isOpen, "late success after close leaves the list closed");
  const before7 = events7.length;
  assert(
    events7.filter(([name]) => name === "response").length === 1,
    "late success after close emits no response"
  );

  // unInit revokes a second pending request as well
  type(ctx7, "另");
  await tick();
  const pending8 = src7.last();
  const beforeUninit = events7.length;
  ctx7.unInit();
  pending8.resolve([{ kind: "item", id: "destroyed-late", label: "销毁后结果" }]);
  await tick();
  assert(!ctx7.isOpen, "late success after unInit does not reopen the list");
  assert(
    !ctx7.list.textContent.includes("销毁后结果"),
    "late success after unInit does not repaint the list"
  );
  assert(
    events7.length === beforeUninit,
    "no events published after unInit"
  );

  /* ------------------------------------------------------------------ *
   * 7. IME composition: invalidation, inert keys, trailing events
   * ------------------------------------------------------------------ */
  const src9 = controller();
  const ctx9 = mount(src9);
  ctx9.start("");
  await tick();
  src9.calls[0].resolve(GROUPS);
  await tick();
  const selections9 = recorded(ctx9, "selection");
  const errors9 = recorded(ctx9, "fetcherror");

  // Publish a list before composition starts, then make a request pending
  type(ctx9, "a");
  await tick();
  const beforeComposition = src9.last();

  ctx9.input.dispatchEvent(new Event("compositionstart", { bubbles: true }));
  assert(ctx9.composing, "compositionstart marks composing");
  assert(ctx9.input.getAttribute("aria-busy") === null, "composition invalidates pending busy");
  beforeComposition.resolve([{ kind: "item", id: "pre", label: "组合前结果" }]);
  await tick();
  assert(
    !ctx9.list.textContent.includes("组合前结果"),
    "in-flight request invalidated by composition cannot publish"
  );

  // Composition text must not start data requests
  const callsBefore9 = src9.calls.length;
  type(ctx9, "abc");
  assert(src9.calls.length === callsBefore9, "composition input does not start the source");

  // Keys belong to the IME while composing; the list shown before
  // composition started is kept but cannot be used
  assert(
    ctx9.isOpen && ctx9.list.children.length === 2,
    "list shown before composition stays visible"
  );
  press(ctx9, "ArrowDown", 40);
  assert(ctx9.cursor === -1, "ArrowDown is ignored during composition");
  press(ctx9, "Enter", 13);
  assert(selections9.length === 0, "Enter is ignored during composition");
  press(ctx9, "Escape", 27);
  assert(ctx9.input.value === "abc", "Escape is ignored during composition");
  clickRow(ctx9, 0);
  assert(selections9.length === 0, "mouse selection is blocked during composition");
  ctx9.select(0);
  assert(selections9.length === 0, "select(index) is blocked during composition");

  // Order A: compositionend then a trailing input with the same value
  ctx9.input.value = "最终";
  ctx9.input.dispatchEvent(new Event("compositionend", { bubbles: true }));
  assert(!ctx9.composing, "compositionend clears composing");
  const callsAfterEnd = src9.calls.length;
  assert(
    callsAfterEnd === callsBefore9 + 1,
    "compositionend searches once with the final text"
  );
  assert(src9.last().query === "最终", "compositionend uses the final text");
  await tick();
  src9.last().resolve([{ kind: "item", id: "final", label: "最终结果" }]);
  await tick();
  type(ctx9, "最终");
  assert(
    src9.calls.length === callsAfterEnd,
    "trailing input with the searched value does not request again"
  );
  type(ctx9, "最终x");
  assert(src9.calls.length === callsAfterEnd + 1, "next text change searches again");

  // Order B: input during composition first, then compositionend
  ctx9.input.value = "第二";
  ctx9.input.dispatchEvent(new InputEvent("input", { bubbles: true, isComposing: true }));
  assert(src9.calls.length === callsAfterEnd + 1, "isComposing input is ignored");
  ctx9.input.dispatchEvent(new Event("compositionstart", { bubbles: true }));
  ctx9.input.value = "第二组";
  ctx9.input.dispatchEvent(new InputEvent("input", { bubbles: true }));
  assert(src9.calls.length === callsAfterEnd + 1, "text during composition is ignored");
  ctx9.input.dispatchEvent(new Event("compositionend", { bubbles: true }));
  assert(
    src9.calls.length === callsAfterEnd + 2,
    "compositionend searches once after the intervened input"
  );

  // A failure from a request invalidated by a new composition does not publish
  const staleComposition = src9.calls[callsAfterEnd + 1];
  ctx9.input.dispatchEvent(new Event("compositionstart", { bubbles: true }));
  staleComposition.reject(new Error("stale composition failure"));
  await tick();
  assert(errors9.length === 0, "stale composition rejection emits no fetcherror");
  ctx9.input.dispatchEvent(new Event("compositionend", { bubbles: true }));
  await tick();

  /* ------------------------------------------------------------------ *
   * 8. Current request failure and retry
   * ------------------------------------------------------------------ */
  const src10 = controller();
  const ctx10 = mount(src10);
  ctx10.start("");
  await tick();
  src10.calls[0].resolve(GROUPS);
  await tick();
  ctx10.select(0);
  await tick();
  src10.last().resolve(HW_ITEMS);
  await tick();
  assert(ctx10.list.textContent.includes("键盘"), "group scope is ready");

  const errors10 = recorded(ctx10, "fetcherror");
  type(ctx10, "耳");
  await tick();
  assert(ctx10.input.getAttribute("aria-busy") === "true", "aria-busy while waiting");
  const failure = new Error("boom");
  src10.last().reject(failure);
  await tick();
  assert(errors10.length === 1, "current failure emits fetcherror once");
  assert(errors10[0].error === failure, "fetcherror carries the original exception");
  assert(!ctx10.isOpen, "current failure closes the old list");
  assert(ctx10.cursor === -1, "current failure clears the active row");
  assert(
    ctx10.input.getAttribute("aria-activedescendant") === "" ||
      ctx10.input.getAttribute("aria-activedescendant") === null,
    "current failure clears aria-activedescendant"
  );
  assert(ctx10.currentGroup === "hardware", "failure keeps the active scope");
  assert(ctx10.input.value === "耳", "failure keeps the input value");
  assert(ctx10.groupHint.textContent.includes("硬件"), "failure keeps the scope hint");
  assert(ctx10.input.getAttribute("aria-busy") === null, "failure clears aria-busy");

  // Retry with another input succeeds
  type(ctx10, "耳机");
  await tick();
  assert(ctx10.input.getAttribute("aria-busy") === "true", "retry request is busy");
  src10.last().resolve([{ kind: "item", id: "headset", label: "耳机" }]);
  await tick();
  assert(ctx10.isOpen && ctx10.list.textContent.includes("耳机"), "retry renders again");
  assert(errors10.length === 1, "retry does not emit another fetcherror");
  assert(ctx10.input.getAttribute("aria-busy") === null, "success clears aria-busy");

  /* ------------------------------------------------------------------ *
   * 9. aria-activedescendant freshness across redraws
   * ------------------------------------------------------------------ */
  const ctx11 = mount(() => HW_ITEMS);
  ctx11.start("");
  await tick();
  press(ctx11, "ArrowDown", 40);
  const previousId = ctx11.input.getAttribute("aria-activedescendant");
  assert(
    previousId === ctx11.list.children[0].id &&
      ctx11.list.querySelector("#" + previousId) === ctx11.list.children[0],
    "active descendant initially points at a rendered row"
  );
  type(ctx11, "键");
  await tick();
  const nextId = ctx11.input.getAttribute("aria-activedescendant");
  assert(
    nextId === null,
    "redraw removes the stale active descendant id"
  );
  assert(
    previousId !== null && ctx11.list.querySelector("#" + previousId) !== null,
    "old row still exists as a DOM node but is no longer referenced"
  );
  assert(ctx11.cursor === -1, "redraw resets the cursor");

  /* ------------------------------------------------------------------ *
   * 10. Two controls keep independent state
   * ------------------------------------------------------------------ */
  const srcA = controller();
  const srcB = controller();
  const ctxA = mount(srcA);
  const ctxB = mount(srcB);
  ctxA.start("");
  ctxB.start("");
  await tick();
  srcA.calls[0].resolve(GROUPS);
  srcB.calls[0].resolve(GROUPS);
  await tick();
  ctxA.select(0);
  await tick();
  assert(ctxA.currentGroup === "hardware", "first control entered its group");
  assert(ctxB.currentGroup === null, "second control scope is independent");
  assert(
    ctxB.list.children.length === 2 &&
      ctxB.list.textContent.includes("软件"),
    "second control keeps its own root list"
  );
  srcA.last().resolve(HW_ITEMS);
  await tick();
  assert(
    ctxA.list.textContent.includes("键盘") &&
      !ctxB.list.textContent.includes("键盘"),
    "group rows of one control never leak into the other"
  );
}
