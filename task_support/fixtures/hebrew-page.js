/*
 * hebrew-page.js — demo wiring + real DOM contract suite for the
 * displayCalendar adapter (Gregorian submit / Hebrew display).
 *
 * Loaded by task_support/fixtures/hebrew-calendar.html after flatpickr.bundle.js.
 * The same suite is executed:
 *   - in real Chrome via task_support/browser.mjs (marker HEBREW_PAGE_OK),
 *   - under jsdom by .task-tmp/domtest/page-check.cjs during development.
 * On completion it writes `HEBREW_PAGE_OK:<n>` (or HEBREW_PAGE_FAIL:<n>) into #result.
 */
(function () {
  "use strict";

  var MARKER = "HEBREW_PAGE_OK";
  var assertions = 0;
  var failures = [];
  var rangeChanges = 0;
  var singleChanges = 0;
  var singleErrors = [];

  function check(cond, msg) {
    assertions++;
    if (!cond) failures.push("check failed: " + msg);
  }
  function eq(actual, expected, msg) {
    assertions++;
    if (String(actual) !== String(expected)) {
      failures.push(msg + " | expected=" + JSON.stringify(expected) + " actual=" + JSON.stringify(actual));
    }
  }
  function approxDate(d, y, m0, day, msg) {
    assertions++;
    var ok = d instanceof Date && d.getFullYear() === y && d.getMonth() === m0 && d.getDate() === day;
    if (!ok) failures.push(msg + " | date=" + (d && d.toString()));
  }
  function sleep(ms) {
    return new Promise(function (resolve) { setTimeout(resolve, ms); });
  }
  function keyEvent(type, keyCode, extra) {
    var ev = new window.KeyboardEvent(type, Object.assign({ bubbles: true, cancelable: true }, extra || {}));
    Object.defineProperty(ev, "keyCode", { value: keyCode });
    return ev;
  }
  function click(el) {
    el.dispatchEvent(new window.MouseEvent("click", { bubbles: true, cancelable: true }));
  }
  function $(id) { return document.getElementById(id); }
  function panelCells(fp, i) {
    return Array.prototype.slice.call(
      fp.daysContainer.querySelectorAll(".dayContainer")[i].querySelectorAll(".flatpickr-day")
    );
  }
  function findCell(fp, y, m0, day) {
    var all = Array.prototype.slice.call(fp.daysContainer.querySelectorAll(".flatpickr-day"));
    return all.filter(function (c) {
      var o = c.dateObj;
      return o.getFullYear() === y && o.getMonth() === m0 && o.getDate() === day;
    })[0];
  }

  function setBadge(id, calendarId) {
    var badge = $(id);
    badge.textContent = calendarId === "hebrew" ? "Hebrew · עברי" : "Gregorian · 公历";
    badge.className = "badge " + calendarId;
  }

  function syncRangeReadouts(rangeFp) {
    $("submit-value").textContent = rangeFp.input.value || "（空）";
    $("alt-value").textContent = rangeFp.altInput ? rangeFp.altInput.value : "（无 altInput）";
    var dates = rangeFp.selectedDates.map(function (d) {
      return d.getFullYear() + "-" + String(d.getMonth() + 1).padStart(2, "0") + "-" + String(d.getDate()).padStart(2, "0");
    });
    $("selected-value").textContent = dates.join(" , ") || "（空）";
    setBadge("calendar-label", rangeFp.displayCalendar.id);
    document.querySelectorAll(".switch button[data-cal]").forEach(function (btn) {
      btn.setAttribute("aria-pressed", btn.getAttribute("data-cal") === rangeFp.displayCalendar.id ? "true" : "false");
    });
  }

  async function runSuite() {
    if (typeof flatpickr !== "function") throw new Error("flatpickr bundle did not load");

    /* ---------------- Widgets (the visible page controls) ---------------- */
    var rangeFp = flatpickr("#range-picker", {
      mode: "range",
      displayCalendar: "hebrew",
      showMonths: 2,
      altInput: true,
      altFormat: "Y-m-d",
      dateFormat: "Y-m-d",
      allowInput: true,
      defaultDate: ["2026-12-01", "2026-12-15"],
      onChange: function () { rangeChanges++; syncRangeReadouts(rangeFp); },
      onValueUpdate: function () { syncRangeReadouts(rangeFp); },
      onMonthChange: function () { syncRangeReadouts(rangeFp); }
    });

    var singleFp = flatpickr("#single-picker", {
      displayCalendar: "hebrew",
      altInput: true,
      altFormat: "Y-m-d",
      dateFormat: "Y-m-d",
      allowInput: true,
      defaultDate: "2026-12-06",
      errorHandler: function (e) { singleErrors.push(String(e && e.message || e)); },
      onChange: function () { singleChanges++; syncSingleReadout(); },
      onValueUpdate: function () { syncSingleReadout(); }
    });

    var disableFp = flatpickr("#disable-picker", {
      displayCalendar: "hebrew",
      altInput: true,
      altFormat: "Y-m-d",
      disable: ["2027-03-15", { from: "2026-12-01", to: "2026-12-05" }],
      minDate: "2026-12-06",
      maxDate: "2027-04-08",
      defaultDate: "2026-12-06"
    });

    function syncSingleReadout() {
      $("single-submit").textContent = singleFp.input.value || "（空）";
      $("single-changes").textContent = String(singleChanges);
    }
    syncSingleReadout();
    syncRangeReadouts(rangeFp);

    // Calendar switch buttons -> fp.set only changes presentation/input interpretation.
    document.querySelectorAll(".switch button[data-cal]").forEach(function (btn) {
      btn.addEventListener("click", function () {
        rangeFp.set("displayCalendar", btn.getAttribute("data-cal"));
        syncRangeReadouts(rangeFp);
      });
    });

    window.__hebrewPage = {
      assertions: function () { return assertions; },
      failures: failures,
      rangeFp: rangeFp,
      singleFp: singleFp,
      disableFp: disableFp,
      syncRangeReadouts: syncRangeReadouts
    };

    await sleep(60); // let rAF width/layout callbacks settle

    /* ========== A. Initial Hebrew range rendering + readouts ========== */
    eq(rangeFp.displayCalendar.id, "hebrew", "A1 range adapter is Hebrew");
    eq(rangeFp.input.value, "2026-12-01 to 2026-12-15", "A2 submit input keeps Gregorian range");
    eq(rangeFp.altInput.value, "5787-03-21 to 5787-04-05", "A3 alt input shows Hebrew Kislev21/Tevet5");
    eq($("submit-value").textContent, "2026-12-01 to 2026-12-15", "A4 page submit readout mirrors Gregorian value");
    eq($("alt-value").textContent, "5787-03-21 to 5787-04-05", "A5 page alt readout mirrors Hebrew value");
    eq($("calendar-label").textContent, "Hebrew · עברי", "A6 page calendar label is Hebrew");
    eq($("calendar-label").className, "badge hebrew", "A7 label badge class");
    eq(rangeFp.daysContainer.querySelectorAll(".dayContainer").length, 2, "A8 two panels");
    eq(rangeFp.monthElements[0].textContent.trim(), "Kislev", "A9 left panel header Kislev");
    eq(rangeFp.monthElements[1].textContent.trim(), "Tevet", "A10 right panel header Tevet (continuous)");
    eq(rangeFp.yearElements[0].value, "5787", "A11 left year 5787");
    eq(rangeFp.yearElements[1].value, "5787", "A12 right year 5787");
    var startCell = findCell(rangeFp, 2026, 11, 1);
    var endCell = findCell(rangeFp, 2026, 11, 15);
    check(!!startCell && startCell.classList.contains("startRange"), "A13 Dec1 startRange cell in Hebrew strip");
    check(!!endCell && endCell.classList.contains("endRange"), "A14 Dec15 endRange cell in Hebrew strip");
    eq(startCell && startCell.textContent, "21", "A15 Dec1 Hebrew numeral 21");
    eq(endCell && endCell.textContent, "5", "A16 Dec15 Hebrew numeral 5 (Tevet)");
    eq(rangeChanges, 0, "A17 no onChange during init");

    /* ========== B. Switch range to Gregorian: dates immovable, no onChange ========== */
    var startTs = rangeFp.selectedDates[0].getTime();
    var endTs = rangeFp.selectedDates[1].getTime();
    var changesBefore = rangeChanges;
    click($("cal-gregorian"));
    await sleep(40);
    eq(rangeFp.displayCalendar.id, "gregorian", "B1 adapter switched to Gregorian");
    eq(rangeChanges, changesBefore, "B2 switching calendar fires no onChange");
    eq(rangeFp.selectedDates.length, 2, "B3 range still has two dates");
    eq(rangeFp.selectedDates[0].getTime(), startTs, "B4 range start absolute timestamp unchanged");
    eq(rangeFp.selectedDates[1].getTime(), endTs, "B5 range end absolute timestamp unchanged");
    eq(rangeFp.input.value, "2026-12-01 to 2026-12-15", "B6 Gregorian submit value unchanged");
    eq(rangeFp.altInput.value, "2026-12-01 to 2026-12-15", "B7 alt input reinterpreted as Gregorian");
    eq($("submit-value").textContent, "2026-12-01 to 2026-12-15", "B8 submit readout unchanged on page");
    eq($("calendar-label").textContent, "Gregorian · 公历", "B9 label switches to Gregorian");
    eq($("cal-gregorian").getAttribute("aria-pressed"), "true", "B10 Gregorian button pressed");
    eq(rangeFp.calendarContainer.dataset.displayCalendar, "gregorian", "B11 calendar root dataset");
    eq(rangeFp.monthElements[0].textContent.trim(), "November", "B12 Gregorian left panel November");
    eq(rangeFp.monthElements[1].textContent.trim(), "December", "B13 Gregorian right panel December");
    startCell = findCell(rangeFp, 2026, 11, 1);
    endCell = findCell(rangeFp, 2026, 11, 15);
    check(!!startCell && startCell.classList.contains("startRange"), "B14 startRange renders under Gregorian view");
    check(!!endCell && endCell.classList.contains("endRange"), "B15 endRange renders under Gregorian view");
    eq(startCell && startCell.textContent, "1", "B16 Dec1 Gregorian numeral 1");
    eq(endCell && endCell.textContent, "15", "B17 Dec15 Gregorian numeral 15");

    /* ========== C. Switch back to Hebrew: still no onChange, values restored ========== */
    click($("cal-hebrew"));
    await sleep(40);
    eq(rangeFp.displayCalendar.id, "hebrew", "C1 back to Hebrew");
    eq(rangeChanges, changesBefore, "C2 switching back fires no onChange");
    eq(rangeFp.altInput.value, "5787-03-21 to 5787-04-05", "C3 Hebrew alt value restored");
    eq(rangeFp.input.value, "2026-12-01 to 2026-12-15", "C4 submit still Gregorian");
    eq(rangeFp.selectedDates[0].getTime(), startTs, "C5 start still unchanged");
    eq(rangeFp.selectedDates[1].getTime(), endTs, "C6 end still unchanged");
    eq($("calendar-label").textContent, "Hebrew · עברי", "C7 label restored");

    /* ========== D. Single picker initial state ========== */
    eq(singleFp.input.value, "2026-12-06", "D1 single submit Gregorian");
    eq(singleFp.altInput.value, "5787-03-26", "D2 single alt Hebrew Kislev26");
    eq($("single-submit").textContent, "2026-12-06", "D3 single readout");
    eq(singleFp.currentYear, 5787, "D4 single view year");
    eq(singleFp.currentMonth, 2, "D5 single view Kislev");

    /* ========== E. Real arrow clicks navigate Adar I -> Adar II order ========== */
    // Kislev idx2 -> Tevet3 -> Shevat4 -> Adar I5 -> Adar II6 (four next clicks)
    for (var i = 0; i < 4; i++) { click(singleFp.nextMonthNav); await sleep(10); }
    eq(singleFp.currentYear, 5787, "E1 year stays 5787");
    eq(singleFp.currentMonth, 6, "E2 four next clicks reach Adar II index6");
    eq(singleFp.monthsDropdownContainer.selectedOptions[0].textContent.trim(), "Adar II", "E3 dropdown shows Adar II");
    var mar15 = findCell(singleFp, 2027, 2, 15);
    check(!!mar15, "E4 Mar15 cell present in Adar II panel");
    eq(mar15 && mar15.textContent, "6", "E5 Mar15 renders Adar II day 6");
    approxDate(mar15 && mar15.dateObj, 2027, 2, 15, "E6 cell absolute date Mar15");
    // One more next click reaches Nisan (real month after Adar II, not a Gregorian wrap)
    click(singleFp.nextMonthNav);
    await sleep(10);
    eq(singleFp.currentMonth, 7, "E7 next after Adar II is Nisan index7");
    approxDate(panelCells(singleFp, 0).filter(function (c) {
      return !c.classList.contains("prevMonthDay") && !c.classList.contains("nextMonthDay");
    })[0].dateObj, 2027, 3, 8, "E8 Nisan 1 anchor Apr8");

    /* ========== F. Manual Hebrew input: valid commit + strict rejection ========== */
    singleFp.altInput.focus();
    singleFp.altInput.value = "5787-07-06"; // Adar II 6 = 2027-03-15
    singleFp.altInput.dispatchEvent(keyEvent("keydown", 13));
    await sleep(30);
    approxDate(singleFp.selectedDates[0], 2027, 2, 15, "F1 valid Hebrew input commits absolute Mar15");
    eq(singleFp.input.value, "2027-03-15", "F2 submit becomes Gregorian 2027-03-15");
    eq(singleFp.altInput.value, "5787-07-06", "F3 alt reformats to 5787-07-06");
    eq(singleChanges, 1, "F4 valid commit fires onChange once");
    eq($("single-changes").textContent, "1", "F5 page onChange counter");

    singleErrors.length = 0;
    var badTs = singleFp.selectedDates[0].getTime();
    singleFp.altInput.value = "5787-06-31"; // Adar I 5787 has 30 days
    singleFp.altInput.dispatchEvent(keyEvent("keydown", 13));
    await sleep(30);
    check(singleErrors.length > 0, "F6 illegal 5787-06-31 reported to errorHandler");
    eq(singleFp.selectedDates[0].getTime(), badTs, "F7 illegal date does not move selection (no overflow)");
    eq(singleFp.altInput.value, "5787-07-06", "F8 illegal input reverted to last valid value");

    singleFp.altInput.value = "5786-13-01"; // common year 5786 has 12 months
    singleFp.altInput.dispatchEvent(keyEvent("keydown", 13));
    await sleep(30);
    check(singleErrors.some(function (e) { return /5786-13-01/.test(e); }), "F9 common-year month 13 rejected");
    eq(singleFp.selectedDates[0].getTime(), badTs, "F10 selection unchanged after month-13 attempt");

    // Valid input in a common year (5786 Adar = ordinal 6) round-trips.
    singleFp.altInput.value = "5786-6-1"; // Adar 5786 = 2026-02-18
    singleFp.altInput.dispatchEvent(keyEvent("keydown", 13));
    await sleep(30);
    approxDate(singleFp.selectedDates[0], 2026, 1, 18, "F11 common-year Adar 1 commits Feb18");
    eq(singleFp.input.value, "2026-02-18", "F12 common-year submit Gregorian");

    /* ========== G. Gregorian disable/min/max mapping on the third widget ========== */
    eq(disableFp.isEnabled(new Date(2027, 2, 15), true), false, "G1 Mar15 disabled by Gregorian rule");
    eq(disableFp.isEnabled(new Date(2026, 11, 2), true), false, "G2 Dec2 inside disable range");
    eq(disableFp.isEnabled(new Date(2026, 11, 6), true), true, "G3 Dec6 at minDate enabled");
    eq(disableFp.isEnabled(new Date(2027, 3, 8), true), true, "G4 Apr8 at maxDate enabled");
    disableFp.jumpToDate(new Date(2027, 2, 15));
    await sleep(20);
    var disCell = findCell(disableFp, 2027, 2, 15);
    check(!!disCell && disCell.classList.contains("flatpickr-disabled"), "G5 Adar II day6 cell disabled via Gregorian rule");
    eq(disCell && disCell.textContent, "6", "G6 disabled cell shows Hebrew day 6");
    $("disable-status").textContent =
      "2027-03-15 ⇄ 5787-07-06 Adar II 6 · flatpickr-disabled=" +
      (!!disCell && disCell.classList.contains("flatpickr-disabled"));
    check(/flatpickr-disabled=true/.test($("disable-status").textContent), "G7 page disable readout");

    /* ========== H. Keyboard arrow movement across Hebrew days ========== */
    singleFp.setDate("2026-12-06", false);
    await sleep(40);
    var dec6 = findCell(singleFp, 2026, 11, 6);
    check(!!dec6, "H1 Dec6 cell for keyboard test");
    dec6.focus();
    dec6.dispatchEvent(keyEvent("keydown", 39)); // ArrowRight
    await sleep(30);
    var focused = document.activeElement;
    check(!!focused && focused.classList.contains("flatpickr-day"), "H2 ArrowRight focuses a day cell");
    approxDate(focused && focused.dateObj, 2026, 11, 7, "H3 ArrowRight moves Dec6 -> Dec7");

    /* ========== Finish: publish machine-readable result ========== */
    var result = $("result");
    if (failures.length === 0) {
      result.textContent = MARKER + ":" + assertions;
      result.className = "";
      if (window.console) console.log(MARKER + ":" + assertions);
    } else {
      result.textContent = "HEBREW_PAGE_FAIL:" + failures.length + "\n" + failures.join("\n");
      result.className = "fail";
      if (window.console) console.error(result.textContent);
    }
    window.__hebrewPageResult = { marker: MARKER, assertions: assertions, failures: failures };
  }

  if (document.readyState === "loading") {
    document.addEventListener("DOMContentLoaded", function () { runSuite().catch(fatal); });
  } else {
    runSuite().catch(fatal);
  }

  function fatal(err) {
    var result = document.getElementById("result");
    if (result) {
      result.textContent = "HEBREW_PAGE_FATAL: " + (err && err.stack || err);
      result.className = "fail";
    }
    if (window.console) console.error("hebrew-page fatal", err);
  }
})();
