/*
 * Zone-table runtime verification against the BUILT UMD bundle (dist/flatpickr.js)
 * and the local demo page (zone-demo.html) under the process TZ.
 *
 * Usage:
 *   TZ=UTC node task_support/zone_verify.cjs
 *   TZ=America/New_York node task_support/zone_verify.cjs
 *   TZ=Asia/Shanghai node task_support/zone_verify.cjs
 *
 * Exit code 0 = all assertions passed.
 */
const path = require("path");
const fs = require("fs");
const { JSDOM } = require(path.join(__dirname, "..", "node_modules", "jsdom"));

const REPO = path.join(__dirname, "..");
const T = Date.UTC(2026, 2, 29, 1, 0, 0);
const FORWARD = {
  name: "Verify/Forward",
  initialOffsetMinutes: 60,
  transitions: [{ atUtc: T, offsetMinutes: 120 }],
};
const BACKWARD = {
  name: "Verify/Backward",
  initialOffsetMinutes: 120,
  transitions: [{ atUtc: T, offsetMinutes: 60 }],
};
const FIXED = { name: "Verify/Fixed", initialOffsetMinutes: 480, transitions: [] };

let failures = 0;
function check(name, cond, detail) {
  if (cond) {
    console.log("  PASS", name);
  } else {
    failures++;
    console.error("  FAIL", name, detail !== undefined ? "=> " + detail : "");
  }
}

function installDom(html) {
  const dom = new JSDOM(html || "<!doctype html><html><body></body></html>", {
    url: "https://example.test/",
    pretendToBeVisual: true,
  });
  const { window } = dom;
  for (const k of [
    "window", "document", "navigator", "Element", "HTMLElement",
    "HTMLInputElement", "HTMLSelectElement", "HTMLTextAreaElement", "Node",
    "Event", "CustomEvent", "MouseEvent", "KeyboardEvent", "MutationObserver",
    "getComputedStyle", "requestAnimationFrame", "cancelAnimationFrame",
    "ShadowRoot", "NodeList", "HTMLCollection", "SVGElement", "DOMParser",
    "addEventListener", "removeEventListener",
  ]) {
    if (dom.window[k]) {
      globalThis[k] =
        typeof dom.window[k] === "function" &&
        ["getComputedStyle", "requestAnimationFrame", "cancelAnimationFrame",
          "addEventListener", "removeEventListener"].includes(k)
          ? dom.window[k].bind(dom.window)
          : dom.window[k];
    }
  }
  global.ResizeObserver = class { observe() {} unobserve() {} disconnect() {} };
  window.matchMedia = () => ({
    matches: false, addListener() {}, removeListener() {}, addEventListener() {}, removeEventListener() {},
  });
  window.scrollTo = () => {};
  return dom;
}

function loadFlatpickr() {
  // Clear require cache so each TZ run loads the bundle fresh within a process.
  const bundlePath = path.join(REPO, "dist", "flatpickr.js");
  delete require.cache[bundlePath];
  return require(bundlePath);
}

function runApiChecks() {
  console.log("\n[1] Built UMD bundle API checks (process TZ=" + (process.env.TZ || "host") + ")");
  installDom(
    '<!doctype html><html><body>' +
      '<input id="fwd"><input id="back"><input id="fixed"><input id="range">' +
      "</body></html>"
  );
  const flatpickr = loadFlatpickr();
  check("bundle exports callable flatpickr", typeof flatpickr === "function");

  // ---- Fixed table ----
  const fixedErrors = [];
  const fixed = flatpickr(document.getElementById("fixed"), {
    zoneTable: FIXED, enableTime: true, time_24hr: true,
    dateFormat: "Y-m-d H:i", allowInput: true, animate: false,
    errorHandler: (e) => fixedErrors.push(e),
  });
  fixed.setDate("2026-03-29 12:30", true, "Y-m-d H:i");
  check("fixed display civil 12:30", fixed.input.value === "2026-03-29 12:30", fixed.input.value);
  check("fixed UTC is 04:30Z",
    fixed.selectedDates[0].toISOString() === "2026-03-29T04:30:00.000Z",
    fixed.selectedDates[0].toISOString());
  check("fixed no errors", fixedErrors.length === 0);
  fixed.destroy();

  // ---- Forward gap ----
  const fwdErrors = [];
  let fwdChanges = 0;
  const fwd = flatpickr(document.getElementById("fwd"), {
    zoneTable: FORWARD, enableTime: true, time_24hr: true,
    dateFormat: "Y-m-d H:i", allowInput: true, animate: false,
    defaultDate: "2026-03-28 10:00",
    errorHandler: (e) => fwdErrors.push(e),
    onChange: () => fwdChanges++,
  });
  const beforeUtc = fwd.selectedDates[0].getTime();
  fwd.setDate("2026-03-29 02:30", true, "Y-m-d H:i");
  check("gap error code", fwdErrors.some((e) => e.code === "FLATPICKR_ZONE_GAP"));
  check("gap message readable", /does not exist/.test(fwdErrors[0] && fwdErrors[0].message || ""));
  check("gap preserves selected UTC", fwd.selectedDates[0].getTime() === beforeUtc);
  check("gap restores input text", fwd.input.value === "2026-03-28 10:00", fwd.input.value);
  check("gap emits no change", fwdChanges === 0, "changes=" + fwdChanges);
  const gapEl = fwd.calendarContainer.querySelector(".flatpickr-zone-error");
  check("gap inline alert rendered", !!gapEl && gapEl.classList.contains("active") && gapEl.getAttribute("role") === "alert");

  fwd.setDate("2026-03-29 03:30", true, "Y-m-d H:i");
  check("post-gap valid commits 01:30Z",
    fwd.selectedDates[0].toISOString() === "2026-03-29T01:30:00.000Z",
    fwd.selectedDates[0].toISOString());
  check("post-gap display 03:30", fwd.input.value === "2026-03-29 03:30", fwd.input.value);
  check("post-gap change fired once", fwdChanges === 1, "changes=" + fwdChanges);
  fwd.destroy();

  // ---- Backward ambiguity ----
  let backChanges = 0;
  const back = flatpickr(document.getElementById("back"), {
    zoneTable: BACKWARD, enableTime: true, time_24hr: true,
    dateFormat: "Y-m-d H:i", allowInput: true, animate: false,
    defaultDate: "2026-03-28 10:00",
    onChange: () => backChanges++,
  });
  const backBefore = back.selectedDates[0].getTime();
  back.setDate("2026-03-29 02:30", true, "Y-m-d H:i");
  const choiceBtns = () => Array.from(back.calendarContainer.querySelectorAll(".flatpickr-zone-choice"));
  check("ambiguity opens chooser", !!back.zoneChoice);
  check("two choices rendered", choiceBtns().length === 2, "n=" + choiceBtns().length);
  check("choice offsets labels",
    choiceBtns()[0].textContent.includes("UTC+02:00") &&
    choiceBtns()[1].textContent.includes("UTC+01:00"));
  check("choice utc data attrs",
    choiceBtns()[0].getAttribute("data-utc-ms") === String(Date.UTC(2026, 2, 29, 0, 30)) &&
    choiceBtns()[1].getAttribute("data-utc-ms") === String(Date.UTC(2026, 2, 29, 1, 30)));
  check("no commit while unresolved",
    back.selectedDates[0].getTime() === backBefore && backChanges === 0);
  check("no default selection",
    !choiceBtns().some((b) => b.classList.contains("selected")));

  // Cancel path on a fresh ambiguity.
  back.calendarContainer.querySelector(".flatpickr-zone-choices-cancel").dispatchEvent(
    new (globalThis.MouseEvent || window.MouseEvent)("click", { bubbles: true, cancelable: true })
  );
  check("cancel closes chooser", back.zoneChoice === null);
  check("cancel restores value", back.input.value === "2026-03-28 10:00", back.input.value);
  check("cancel emits no change", backChanges === 0);

  // Re-open and pick the first occurrence via real DOM click.
  back.setDate("2026-03-29 02:30", true, "Y-m-d H:i");
  choiceBtns()[0].dispatchEvent(
    new (globalThis.MouseEvent || window.MouseEvent)("click", { bubbles: true, cancelable: true })
  );
  check("pick first -> 00:30Z",
    back.selectedDates[0].toISOString() === "2026-03-29T00:30:00.000Z",
    back.selectedDates[0].toISOString());
  check("pick display civil 02:30", back.input.value === "2026-03-29 02:30", back.input.value);
  check("pick emits change", backChanges === 1, "changes=" + backChanges);

  // Z ISO is deterministic.
  back.setDate("2026-03-29T01:30:00.000Z", true);
  check("Z ISO deterministic 01:30Z",
    back.selectedDates[0].toISOString() === "2026-03-29T01:30:00.000Z");
  check("Z ISO shows zone civil 02:30", back.input.value === "2026-03-29 02:30", back.input.value);
  check("Z ISO no chooser", choiceBtns().length === 0);
  back.destroy();

  // ---- Range duplicate display ordered by UTC ----
  let rangeChanges = 0;
  const range = flatpickr(document.getElementById("range"), {
    zoneTable: BACKWARD, mode: "range", enableTime: true, time_24hr: true,
    dateFormat: "Y-m-d H:i", animate: false,
    onChange: () => rangeChanges++,
  });
  range.setDate(["2026-03-29T01:30:00.000Z", "2026-03-29T00:30:00.000Z"], true);
  check("range sorted by UTC",
    range.selectedDates[0].getTime() === Date.UTC(2026, 2, 29, 0, 30) &&
    range.selectedDates[1].getTime() === Date.UTC(2026, 2, 29, 1, 30));
  check("range duplicate civil display",
    range.input.value === "2026-03-29 02:30 to 2026-03-29 02:30", range.input.value);
  check("range change fired", rangeChanges === 1);
  range.destroy();
}

async function runDemoPageChecks() {
  console.log("\n[2] Local demo page (zone-demo.html) self-check in jsdom");
  const htmlPath = path.join(REPO, "zone-demo.html");
  const dom = await JSDOM.fromFile(htmlPath, {
    runScripts: "dangerously",
    resources: "usable",
    pretendToBeVisual: true,
  });
  const window = dom.window;
  await new Promise((resolve) => {
    let done = false;
    const finish = () => { if (!done) { done = true; resolve(); } };
    window.addEventListener("load", () => setTimeout(finish, 300));
    setTimeout(finish, 8000);
  });

  const doc = window.document;
  check("demo exposed pickers", !!window.__zonePickers && Object.keys(window.__zonePickers).length === 4,
    window.__zonePickers ? Object.keys(window.__zonePickers).join(",") : "none");

  const runBtn = doc.getElementById("runChecks");
  check("self-check button present", !!runBtn);
  runBtn.click();

  const checks = Array.from(doc.querySelectorAll("#checks .check"));
  const passes = checks.filter((c) => c.classList.contains("pass")).length;
  const fails = checks.filter((c) => c.classList.contains("fail"));
  check("demo self-check all passed (" + passes + "/" + checks.length + ")",
    checks.length >= 12 && fails.length === 0,
    fails.map((f) => f.textContent).join(" | "));
  if (fails.length) console.error(fails.map((f) => "    " + f.textContent).join("\n"));
  dom.window.close();
}

(async () => {
  try {
    runApiChecks();
    await runDemoPageChecks();
  } catch (e) {
    failures++;
    console.error("HARNESS ERROR:", e && e.stack ? e.stack : e);
  }
  console.log("\n" + (failures === 0 ? "ALL ZONE VERIFICATION CHECKS PASSED" : failures + " CHECK(S) FAILED"));
  process.exit(failures === 0 ? 0 : 1);
})();
