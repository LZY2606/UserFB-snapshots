describe("Dirty control preservation tests", function () {
  setup();

  const DIRTY_CONFIG = { preserveDirtyControls: true, morphStyle: "innerHTML" };

  /**
   * Simulates the user editing a control: updates the live state and fires the
   * same event a browser would, which is what marks the control dirty.
   */
  function edit(element, value) {
    if (element.tagName === "SELECT" && element.multiple) {
      for (const option of element.options) {
        option.selected = value.includes(option.value);
      }
      element.dispatchEvent(new Event("change", { bubbles: true }));
    } else if (element.type === "checkbox" || element.type === "radio") {
      element.checked = value;
      element.dispatchEvent(new Event("change", { bubbles: true }));
    } else {
      element.value = value;
      element.dispatchEvent(new Event("input", { bubbles: true }));
      element.dispatchEvent(new Event("change", { bubbles: true }));
    }
  }

  it("does not overwrite a blurred input's local edit while updating everything else", function () {
    getWorkArea().innerHTML = `
      <form id="form">
        <label id="name-label" for="name">Name</label>
        <input type="text" id="name" name="name" value="server-old">
        <input type="text" id="other" name="other" value="other-old">
        <p id="error"></p>
      </form>
    `;
    const name = document.getElementById("name");
    const other = document.getElementById("other");

    // user edits the first field, then moves focus to the second field
    edit(name, "user typed");
    other.focus();
    document.activeElement.should.equal(other);

    Idiomorph.morph(
      getWorkArea(),
      `
      <form id="form">
        <label id="name-label" for="name">Full name</label>
        <input type="text" id="name" name="name" value="server-stale">
        <input type="text" id="other" name="other" value="other-new">
        <p id="error">Name is required</p>
      </form>
    `,
      DIRTY_CONFIG,
    );

    // the local edit survives even though the field no longer has focus
    name.value.should.equal("user typed");
    // a control the user never touched still follows the server
    other.value.should.equal("other-new");
    // labels, error messages and non-value content update normally
    document.getElementById("name-label").textContent.should.equal("Full name");
    document
      .getElementById("error")
      .textContent.should.equal("Name is required");
    // the server value still lands on the attribute, i.e. the default value
    name.getAttribute("value").should.equal("server-stale");
  });

  it("is inert when preserveDirtyControls is not enabled", function () {
    getWorkArea().innerHTML = `<input type="text" id="name" value="server-old">`;
    const name = document.getElementById("name");
    edit(name, "user typed");

    Idiomorph.morph(
      getWorkArea(),
      `<input type="text" id="name" value="server-stale">`,
      { morphStyle: "innerHTML" },
    );

    name.value.should.equal("server-stale");
  });

  it("keeps a dirty textarea's value but syncs its reset default", function () {
    getWorkArea().innerHTML = `
      <form id="form">
        <textarea id="bio" name="bio">server default</textarea>
      </form>
    `;
    const bio = document.getElementById("bio");
    edit(bio, "local prose");

    Idiomorph.morph(
      getWorkArea(),
      `
      <form id="form">
        <textarea id="bio" name="bio">new server default</textarea>
      </form>
    `,
      DIRTY_CONFIG,
    );

    bio.value.should.equal("local prose");
    bio.textContent.should.equal("new server default");

    document.getElementById("form").reset();
    bio.value.should.equal("new server default");
  });

  it("keeps a dirty checkbox's checkedness while updating its default", function () {
    getWorkArea().innerHTML = `
      <form id="form">
        <input type="checkbox" id="agree" name="agree" checked>
      </form>
    `;
    const agree = document.getElementById("agree");
    edit(agree, false);
    agree.checked.should.equal(false);

    Idiomorph.morph(
      getWorkArea(),
      `
      <form id="form">
        <input type="checkbox" id="agree" name="agree" checked>
      </form>
    `,
      DIRTY_CONFIG,
    );

    // local uncheck survives...
    agree.checked.should.equal(false);
    // ...but the attribute/default tracks the server
    agree.hasAttribute("checked").should.equal(true);
    agree.defaultChecked.should.equal(true);

    document.getElementById("form").reset();
    agree.checked.should.equal(true);
  });

  it("protects an entire radio group once one button is chosen", function () {
    getWorkArea().innerHTML = `
      <form id="form">
        <input type="radio" id="color-a" name="color" value="a" checked>
        <input type="radio" id="color-b" name="color" value="b">
      </form>
    `;
    const a = document.getElementById("color-a");
    const b = document.getElementById("color-b");

    // user picks b; the browser unchecks a through mutual exclusion
    edit(b, true);
    b.checked.should.equal(true);
    a.checked.should.equal(false);

    // server still believes a is selected and re-renders that
    Idiomorph.morph(
      getWorkArea(),
      `
      <form id="form">
        <input type="radio" id="color-a" name="color" value="a" checked>
        <input type="radio" id="color-b" name="color" value="b">
      </form>
    `,
      DIRTY_CONFIG,
    );

    b.checked.should.equal(true);
    a.checked.should.equal(false);
    // server default still recorded for resets
    a.defaultChecked.should.equal(true);

    document.getElementById("form").reset();
    a.checked.should.equal(true);
    b.checked.should.equal(false);
  });

  it("preserves a dirty select-multiple selection while options are added and removed", function () {
    getWorkArea().innerHTML = `
      <form id="form">
        <select id="tags" name="tags" multiple>
          <option value="x" selected>X</option>
          <option value="y">Y</option>
          <option value="z">Z</option>
        </select>
      </form>
    `;
    const tags = document.getElementById("tags");
    edit(tags, ["y", "z"]);
    Array.from(tags.selectedOptions)
      .map((o) => o.value)
      .should.eql(["y", "z"]);

    Idiomorph.morph(
      getWorkArea(),
      `
      <form id="form">
        <select id="tags" name="tags" multiple>
          <option value="x">X</option>
          <option value="y">Y</option>
          <option value="w">W</option>
        </select>
      </form>
    `,
      DIRTY_CONFIG,
    );

    // surviving option keeps the user's selection; z was removed, w was added
    Array.from(tags.options)
      .map((o) => o.value)
      .should.eql(["x", "y", "w"]);
    const byValue = (value) =>
      Array.from(tags.options).find((option) => option.value === value);
    byValue("y").selected.should.equal(true);
    byValue("x").selected.should.equal(false);
  });

  it("preserves a dirty single select's choice across a morph", function () {
    getWorkArea().innerHTML = `
      <form id="form">
        <select id="size" name="size">
          <option value="s" selected>S</option>
          <option value="m">M</option>
          <option value="l">L</option>
        </select>
      </form>
    `;
    const size = document.getElementById("size");
    size.value = "l";
    size.dispatchEvent(new Event("change", { bubbles: true }));

    Idiomorph.morph(
      getWorkArea(),
      `
      <form id="form">
        <select id="size" name="size">
          <option value="s" selected>S</option>
          <option value="m">M</option>
          <option value="l">L</option>
        </select>
      </form>
    `,
      DIRTY_CONFIG,
    );

    size.value.should.equal("l");
    size.selectedIndex.should.equal(2);
  });

  it("lets an explicit im-reset win, and re-protects the next edit", function () {
    getWorkArea().innerHTML = `
      <form id="form">
        <input type="text" id="name" name="name" value="server-1">
      </form>
    `;
    const name = document.getElementById("name");
    edit(name, "user typed");

    // first round: explicit server reset
    Idiomorph.morph(
      getWorkArea(),
      `
      <form id="form">
        <input type="text" id="name" name="name" value="server-2" im-reset="true">
      </form>
    `,
      DIRTY_CONFIG,
    );

    name.value.should.equal("server-2");
    // the directive is consumed and must not linger in the live DOM
    name.hasAttribute("im-reset").should.equal(false);
    name.getAttribute("value").should.equal("server-2");

    // the control is clean again, so a normal morph keeps driving it
    Idiomorph.morph(
      getWorkArea(),
      `
      <form id="form">
        <input type="text" id="name" name="name" value="server-3">
      </form>
    `,
      DIRTY_CONFIG,
    );
    name.value.should.equal("server-3");

    // editing once more restores protection
    edit(name, "user typed again");
    Idiomorph.morph(
      getWorkArea(),
      `
      <form id="form">
        <input type="text" id="name" name="name" value="server-stale">
      </form>
    `,
      DIRTY_CONFIG,
    );
    name.value.should.equal("user typed again");
  });

  it("handles two consecutive reset rounds and then protects again", function () {
    getWorkArea().innerHTML = `
      <form id="form">
        <input type="text" id="name" name="name" value="server-1">
      </form>
    `;
    const name = document.getElementById("name");
    edit(name, "user typed");

    Idiomorph.morph(
      getWorkArea(),
      `
      <form id="form">
        <input type="text" id="name" name="name" value="server-2" im-reset="true">
      </form>
    `,
      DIRTY_CONFIG,
    );
    name.value.should.equal("server-2");

    edit(name, "user typed again");
    Idiomorph.morph(
      getWorkArea(),
      `
      <form id="form">
        <input type="text" id="name" name="name" value="server-3" im-reset="true">
      </form>
    `,
      DIRTY_CONFIG,
    );
    name.value.should.equal("server-3");
    name.hasAttribute("im-reset").should.equal(false);

    edit(name, "user typed third");
    Idiomorph.morph(
      getWorkArea(),
      `
      <form id="form">
        <input type="text" id="name" name="name" value="server-stale">
      </form>
    `,
      DIRTY_CONFIG,
    );
    name.value.should.equal("user typed third");
  });

  it("an explicit reset on one radio clears the whole group's local state", function () {
    getWorkArea().innerHTML = `
      <form id="form">
        <input type="radio" id="color-a" name="color" value="a" checked>
        <input type="radio" id="color-b" name="color" value="b">
      </form>
    `;
    const a = document.getElementById("color-a");
    const b = document.getElementById("color-b");
    edit(b, true);

    Idiomorph.morph(
      getWorkArea(),
      `
      <form id="form">
        <input type="radio" id="color-a" name="color" value="a" checked im-reset="true">
        <input type="radio" id="color-b" name="color" value="b">
      </form>
    `,
      DIRTY_CONFIG,
    );

    a.checked.should.equal(true);
    b.checked.should.equal(false);
    a.hasAttribute("im-reset").should.equal(false);
  });

  it("retains dirty state when the control moves in the tree via its stable id", function () {
    getWorkArea().innerHTML = `
      <div>
        <section id="left">
          <input type="text" id="name" name="name" value="server-1">
        </section>
        <section id="right"></section>
      </div>
    `;
    const name = document.getElementById("name");
    edit(name, "user typed");

    Idiomorph.morph(
      getWorkArea(),
      `
      <div>
        <section id="left"></section>
        <section id="right">
          <input type="text" id="name" name="name" value="server-2">
        </section>
      </div>
    `,
      DIRTY_CONFIG,
    );

    // same node, moved, still holding its local edit
    document.getElementById("name").should.equal(name);
    document.getElementById("name").value.should.equal("user typed");
  });

  it("does not let a removed control's record protect a later same-named control", function () {
    getWorkArea().innerHTML = `
      <form id="form">
        <input type="text" name="nick" value="server-1">
      </form>
    `;
    const first = getWorkArea().querySelector("input");
    edit(first, "user typed");

    // the control is genuinely removed from the document
    Idiomorph.morph(
      getWorkArea(),
      `<form id="form"><p id="placeholder">nothing here</p></form>`,
      DIRTY_CONFIG,
    );
    should.equal(getWorkArea().querySelector("input"), null);

    // a brand new control reusing the same name starts clean and follows server
    Idiomorph.morph(
      getWorkArea(),
      `
      <form id="form">
        <input type="text" name="nick" value="server-2">
      </form>
    `,
      DIRTY_CONFIG,
    );
    const second = getWorkArea().querySelector("input");
    second.should.not.equal(first);
    second.value.should.equal("server-2");
  });

  it("form.reset() returns the latest server defaults for every control kind", function () {
    getWorkArea().innerHTML = `
      <form id="form">
        <input type="text" id="text" name="text" value="old-text">
        <textarea id="area" name="area">old-area</textarea>
        <input type="checkbox" id="check" name="check">
        <select id="pick" name="pick">
          <option value="1" selected>one</option>
          <option value="2">two</option>
        </select>
      </form>
    `;
    const text = document.getElementById("text");
    const area = document.getElementById("area");
    const check = document.getElementById("check");
    const pick = document.getElementById("pick");
    edit(text, "local-text");
    edit(area, "local-area");
    edit(check, true);
    pick.value = "2";
    pick.dispatchEvent(new Event("change", { bubbles: true }));

    Idiomorph.morph(
      getWorkArea(),
      `
      <form id="form">
        <input type="text" id="text" name="text" value="new-text">
        <textarea id="area" name="area">new-area</textarea>
        <input type="checkbox" id="check" name="check" checked>
        <select id="pick" name="pick">
          <option value="1">one</option>
          <option value="2" selected>two</option>
        </select>
      </form>
    `,
      DIRTY_CONFIG,
    );

    // live local state preserved...
    text.value.should.equal("local-text");
    area.value.should.equal("local-area");
    check.checked.should.equal(true);
    pick.value.should.equal("2");

    // ...and reset lands on the newest server defaults
    document.getElementById("form").reset();
    text.value.should.equal("new-text");
    area.value.should.equal("new-area");
    check.checked.should.equal(true);
    pick.value.should.equal("2");
  });

  it("still honors beforeAttributeUpdated callbacks when preserving local state", function () {
    getWorkArea().innerHTML = `<input type="text" id="name" value="server-1">`;
    const name = document.getElementById("name");
    edit(name, "user typed");

    const ignored = [];
    Idiomorph.morph(
      getWorkArea(),
      `<input type="text" id="name" class="styled" value="server-2">`,
      {
        preserveDirtyControls: true,
        morphStyle: "innerHTML",
        callbacks: {
          beforeAttributeUpdated(attr, element, mutationType) {
            ignored.push([attr, mutationType]);
            if (attr === "class") return false;
          },
        },
      },
    );

    // value property protected by dirty tracking
    name.value.should.equal("user typed");
    // callback still sees the value attribute update and the class attempt
    ignored.map(([attr]) => attr).should.include("value");
    ignored.map(([attr]) => attr).should.include("class");
    // the callback's false still blocks the class attribute
    name.hasAttribute("class").should.equal(false);
  });

  it("does not treat hidden inputs and buttons as user-editable controls", function () {
    getWorkArea().innerHTML = `
      <form id="form">
        <input type="hidden" id="token" name="token" value="old-token">
        <button type="submit" id="send" name="send" value="old">Send</button>
      </form>
    `;
    const token = document.getElementById("token");
    token.value = "local-token";
    token.dispatchEvent(new Event("input", { bubbles: true }));

    Idiomorph.morph(
      getWorkArea(),
      `
      <form id="form">
        <input type="hidden" id="token" name="token" value="new-token">
        <button type="submit" id="send" name="send" value="new">Send</button>
      </form>
    `,
      DIRTY_CONFIG,
    );

    token.value.should.equal("new-token");
    document.getElementById("send").value.should.equal("new");
  });

  it("groups form-less radios by name without touching other radio groups", function () {
    getWorkArea().innerHTML = `
      <div>
        <input type="radio" id="plan-a" name="plan" value="a" checked>
        <input type="radio" id="plan-b" name="plan" value="b">
        <input type="radio" id="other-x" name="other" value="x" checked>
      </div>
    `;
    const planA = document.getElementById("plan-a");
    const planB = document.getElementById("plan-b");
    const other = document.getElementById("other-x");
    should.equal(planA.form, null);

    edit(planB, true);
    planB.checked.should.equal(true);
    planA.checked.should.equal(false);

    Idiomorph.morph(
      getWorkArea(),
      `
      <div>
        <input type="radio" id="plan-a" name="plan" value="a" checked>
        <input type="radio" id="plan-b" name="plan" value="b">
        <input type="radio" id="other-x" name="other" value="x" checked>
      </div>
    `,
      DIRTY_CONFIG,
    );

    planB.checked.should.equal(true);
    planA.checked.should.equal(false);
    // the unrelated group is not part of the "plan" group
    other.checked.should.equal(true);
  });

  it("detects local edits made without an input/change event via native dirty state", function () {
    getWorkArea().innerHTML = `
      <form id="form">
        <input type="text" id="text" value="server">
        <input type="checkbox" id="check" checked>
        <input type="radio" id="radio" name="r" value="x" checked>
        <textarea id="area">server</textarea>
        <select id="multi" multiple>
          <option value="a" selected>A</option>
          <option value="b">B</option>
        </select>
        <select id="clean">
          <option value="a" selected>A</option>
          <option value="b">B</option>
        </select>
      </form>
    `;
    // mutate live state directly, with no events at all
    document.getElementById("text").value = "local";
    document.getElementById("check").checked = false;
    document.getElementById("radio").checked = false;
    document.getElementById("area").value = "local";
    const multi = document.getElementById("multi");
    multi.options[0].selected = false;
    multi.options[1].selected = true;

    Idiomorph.morph(
      getWorkArea(),
      `
      <form id="form">
        <input type="text" id="text" value="server-stale">
        <input type="checkbox" id="check" checked>
        <input type="radio" id="radio" name="r" value="x" checked>
        <textarea id="area">server-stale</textarea>
        <select id="multi" multiple>
          <option value="a" selected>A</option>
          <option value="b">B</option>
        </select>
        <select id="clean">
          <option value="a" selected>A</option>
          <option value="b">B</option>
        </select>
      </form>
    `,
      DIRTY_CONFIG,
    );

    document.getElementById("text").value.should.equal("local");
    document.getElementById("check").checked.should.equal(false);
    document.getElementById("radio").checked.should.equal(false);
    document.getElementById("area").value.should.equal("local");
    Array.from(multi.selectedOptions)
      .map((o) => o.value)
      .should.eql(["b"]);
  });

  it("consumes an im-reset directive on a freshly inserted control", function () {
    getWorkArea().innerHTML = `<div id="slot"></div>`;

    Idiomorph.morph(
      getWorkArea(),
      `
      <div id="slot">
        <input type="text" id="fresh" value="server" im-reset="true">
      </div>
    `,
      DIRTY_CONFIG,
    );

    const fresh = document.getElementById("fresh");
    fresh.value.should.equal("server");
    // the directive must not persist on the inserted node or its descendants
    fresh.hasAttribute("im-reset").should.equal(false);
    getWorkArea().querySelectorAll("[im-reset]").length.should.equal(0);
  });

  it("keeps a dirty input's live value when the server drops the value attribute", function () {
    getWorkArea().innerHTML = `<input type="text" id="name" value="server-1">`;
    const name = document.getElementById("name");
    edit(name, "user typed");

    Idiomorph.morph(
      getWorkArea(),
      `<input type="text" id="name">`,
      DIRTY_CONFIG,
    );

    name.value.should.equal("user typed");
    name.hasAttribute("value").should.equal(false);
    name.defaultValue.should.equal("");
  });

  it("treats each nameless radio as its own independent control", function () {
    getWorkArea().innerHTML = `
      <div>
        <input type="radio" id="solo" checked>
      </div>
    `;
    const solo = document.getElementById("solo");
    edit(solo, false);
    solo.checked.should.equal(false);

    Idiomorph.morph(
      getWorkArea(),
      `<div><input type="radio" id="solo" checked></div>`,
      DIRTY_CONFIG,
    );

    solo.checked.should.equal(false);
    solo.defaultChecked.should.equal(true);
  });

  it("applies an explicit reset to a control that was never locally edited", function () {
    getWorkArea().innerHTML = `<input type="text" id="name" value="server-1">`;
    const name = document.getElementById("name");

    Idiomorph.morph(
      getWorkArea(),
      `<input type="text" id="name" value="server-2" im-reset="true">`,
      DIRTY_CONFIG,
    );

    name.value.should.equal("server-2");
    name.hasAttribute("im-reset").should.equal(false);
  });

  it("strips an im-reset directive nested inside an inserted subtree", function () {
    getWorkArea().innerHTML = `<div id="box"></div>`;

    Idiomorph.morph(
      getWorkArea(),
      `
      <div id="box">
        <fieldset>
          <input type="text" id="nested" value="server" im-reset="true">
        </fieldset>
      </div>
    `,
      DIRTY_CONFIG,
    );

    should.equal(getWorkArea().querySelector("[im-reset]"), null);
    document.getElementById("nested").value.should.equal("server");
  });
});
