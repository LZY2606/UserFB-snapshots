import flatpickr from "index";
import { Instance } from "types/instance";
import { Options } from "types/options";
import {
  ZoneTable,
  resolveCivilParts,
  civilPartsFromUtc,
  formatOffsetLabel,
} from "utils/zone";

// Deterministic tables used by the task verification scenarios.
// Transition instant T = 2026-03-29T01:00:00.000Z.
const T = Date.UTC(2026, 2, 29, 1, 0, 0);

const FORWARD_TABLE: ZoneTable = {
  name: "Test/Forward +01 -> +02",
  initialOffsetMinutes: 60,
  transitions: [{ atUtc: T, offsetMinutes: 120 }],
};

const BACKWARD_TABLE: ZoneTable = {
  name: "Test/Back +02 -> +01",
  initialOffsetMinutes: 120,
  transitions: [{ atUtc: T, offsetMinutes: 60 }],
};

const FIXED_TABLE: ZoneTable = {
  name: "Test/Fixed +08",
  initialOffsetMinutes: 480,
  transitions: [],
};

const FORMAT = "Y-m-d H:i";

function createInstance(config?: Options): Instance {
  const input = document.createElement("input");
  document.body.appendChild(input);
  const fp = flatpickr(input, { animate: false, ...config }) as Instance;
  (fp as any).__testInput = input;
  return fp;
}

function destroyInstance(fp?: Instance) {
  if (!fp) return;
  const input = (fp as any).__testInput as HTMLInputElement | undefined;
  try {
    fp.destroy();
  } catch (_) {}
  if (input && input.parentNode) input.parentNode.removeChild(input);
}

function clickElement(el: Element) {
  el.dispatchEvent(
    new MouseEvent("click", { bubbles: true, cancelable: true })
  );
}

function pressEnterOn(el: Element) {
  const evt = new CustomEvent("keydown", { bubbles: true, cancelable: true });
  Object.assign(evt, { keyCode: 13, which: 13, key: "Enter" });
  el.dispatchEvent(evt);
}

function pressEscapeOn(el: Element) {
  const evt = new CustomEvent("keydown", { bubbles: true, cancelable: true });
  Object.assign(evt, { keyCode: 27, which: 27, key: "Escape" });
  el.dispatchEvent(evt);
}

function dayCell(fp: Instance, dayNumber: number): HTMLSpanElement {
  const cells = Array.from(
    fp.daysContainer!.querySelectorAll<HTMLSpanElement>(".flatpickr-day")
  );
  const match = cells.find(
    (c) => c.textContent === String(dayNumber) && !/MonthDay/.test(c.className)
  );
  if (!match) throw new Error(`day cell ${dayNumber} not found`);
  return match;
}

describe("zoneTable pure mapping", () => {
  it("formats offsets", () => {
    expect(formatOffsetLabel(60)).toBe("+01:00");
    expect(formatOffsetLabel(120)).toBe("+02:00");
    expect(formatOffsetLabel(-330)).toBe("-05:30");
    expect(formatOffsetLabel(0)).toBe("+00:00");
  });

  it("maps UTC instants to civil time with the table offsets", () => {
    // Just before T the forward table is still +01:00.
    expect(civilPartsFromUtc(FORWARD_TABLE, T - 1).hour).toBe(1);
    expect(civilPartsFromUtc(FORWARD_TABLE, T - 1).minute).toBe(59);
    // At T the new +02:00 offset is inclusive -> civil 03:00.
    const atT = civilPartsFromUtc(FORWARD_TABLE, T);
    expect([atT.hour, atT.minute]).toEqual([3, 0]);

    // Backward table at T switches +02 -> +01 -> civil 02:00.
    const backAtT = civilPartsFromUtc(BACKWARD_TABLE, T);
    expect([backAtT.hour, backAtT.minute]).toEqual([2, 0]);
  });

  it("detects the forward-jump gap (+60 -> +120)", () => {
    const res = resolveCivilParts(FORWARD_TABLE, {
      year: 2026,
      month: 2,
      day: 29,
      hour: 2,
      minute: 30,
      second: 0,
      millisecond: 0,
      weekday: 0,
    });
    expect(res.status).toBe("gap");
    if (res.status === "gap") {
      expect(res.message).toMatch(/does not exist/);
      expect(res.message).toMatch(/\+01:00/);
      expect(res.message).toMatch(/\+02:00/);
    }

    // Gap boundaries: 02:00 and 02:59 are missing; 03:00 exists at T.
    for (const minute of [0, 15, 59]) {
      const r = resolveCivilParts(FORWARD_TABLE, {
        year: 2026,
        month: 2,
        day: 29,
        hour: 2,
        minute,
        second: 0,
        millisecond: 0,
        weekday: 0,
      });
      expect(r.status).toBe("gap");
    }

    const ok = resolveCivilParts(FORWARD_TABLE, {
      year: 2026,
      month: 2,
      day: 29,
      hour: 3,
      minute: 0,
      second: 0,
      millisecond: 0,
      weekday: 0,
    });
    expect(ok.status).toBe("ok");
    if (ok.status === "ok") expect(ok.date.getTime()).toBe(T);
  });

  it("detects the backward-jump overlap (+120 -> +60) with two ordered candidates", () => {
    const res = resolveCivilParts(BACKWARD_TABLE, {
      year: 2026,
      month: 2,
      day: 29,
      hour: 2,
      minute: 30,
      second: 0,
      millisecond: 0,
      weekday: 0,
    });
    expect(res.status).toBe("ambiguous");
    if (res.status === "ambiguous") {
      expect(res.candidates).toHaveLength(2);
      expect(res.candidates[0].utcMs).toBe(Date.UTC(2026, 2, 29, 0, 30));
      expect(res.candidates[0].offsetMinutes).toBe(120);
      expect(res.candidates[0].offsetTag).toBe("UTC+02:00");
      expect(res.candidates[1].utcMs).toBe(Date.UTC(2026, 2, 29, 1, 30));
      expect(res.candidates[1].offsetMinutes).toBe(60);
      expect(res.candidates[1].offsetTag).toBe("UTC+01:00");
      expect(res.candidates[0].utcMs).toBeLessThan(res.candidates[1].utcMs);
      // Both candidates share the same civil wall text.
      expect(res.candidates[0].label).toContain("2026-03-29 02:30");
      expect(res.candidates[1].label).toContain("2026-03-29 02:30");
    }

    // Civil 03:59 has only the second occurrence; 04:00 is unique again.
    const late = resolveCivilParts(BACKWARD_TABLE, {
      year: 2026,
      month: 2,
      day: 29,
      hour: 3,
      minute: 59,
      second: 0,
      millisecond: 0,
      weekday: 0,
    });
    expect(late.status).toBe("ok");
    if (late.status === "ok")
      expect(late.date.getTime()).toBe(Date.UTC(2026, 2, 29, 2, 59));
  });

  it("maps a no-transition table with a fixed offset", () => {
    const res = resolveCivilParts(FIXED_TABLE, {
      year: 2026,
      month: 2,
      day: 29,
      hour: 12,
      minute: 30,
      second: 0,
      millisecond: 0,
      weekday: 0,
    });
    expect(res.status).toBe("ok");
    if (res.status === "ok")
      expect(res.date.getTime()).toBe(Date.UTC(2026, 2, 29, 4, 30));
  });
});

describe("zoneTable integration", () => {
  let fp: Instance | undefined;

  afterEach(() => destroyInstance(fp));

  it("displays zone civil time while selectedDates hold true UTC instants (fixed table)", () => {
    const onChange = jest.fn();
    fp = createInstance({
      zoneTable: FIXED_TABLE,
      enableTime: true,
      time_24hr: true,
      dateFormat: FORMAT,
      onChange,
    });

    fp.setDate("2026-03-29 12:30", true, FORMAT);

    expect(fp.selectedDates).toHaveLength(1);
    expect(fp.selectedDates[0].getTime()).toBe(Date.UTC(2026, 2, 29, 4, 30));
    expect(fp.selectedDates[0].toISOString()).toBe("2026-03-29T04:30:00.000Z");
    expect(fp.input.value).toBe("2026-03-29 12:30");
    expect(onChange).toHaveBeenCalledTimes(1);
    expect(onChange.mock.calls[0][0][0].toISOString()).toBe(
      "2026-03-29T04:30:00.000Z"
    );

    // The Z format token renders the true UTC ISO even alongside civil tokens.
    expect(fp.formatDate(fp.selectedDates[0], "Z")).toBe(
      "2026-03-29T04:30:00.000Z"
    );
    expect(fp.formatDate(fp.selectedDates[0], "Y-m-d H:i")).toBe(
      "2026-03-29 12:30"
    );

    // Calendar day label and aria label follow the zone civil date.
    fp.setDate("2026-03-29", false, "Y-m-d");
    const cell = dayCell(fp, 29);
    expect(cell.textContent).toBe("29");
    expect(cell.getAttribute("aria-label")).toContain("March 29, 2026");
  });

  it("rejects a nonexistent forward-jump time, keeps the old value and reports an error", () => {
    const errorHandler = jest.fn();
    const onChange = jest.fn();
    fp = createInstance({
      zoneTable: FORWARD_TABLE,
      enableTime: true,
      time_24hr: true,
      dateFormat: FORMAT,
      defaultDate: "2026-03-28 10:00",
      errorHandler,
      onChange,
    });

    expect(fp.input.value).toBe("2026-03-28 10:00");
    const previousUtc = fp.selectedDates[0].getTime();
    onChange.mockClear();
    errorHandler.mockClear();

    fp.setDate("2026-03-29 02:30", true, FORMAT);

    // Submission rejected: selection and displayed value preserved.
    expect(fp.selectedDates[0].getTime()).toBe(previousUtc);
    expect(fp.input.value).toBe("2026-03-28 10:00");
    expect(onChange).not.toHaveBeenCalled();

    expect(errorHandler).toHaveBeenCalledTimes(1);
    const err = errorHandler.mock.calls[0][0] as Error & { code?: string };
    expect(err.code).toBe("FLATPICKR_ZONE_GAP");
    expect(err.message).toMatch(/does not exist/);

    // Readable inline error is rendered with role=alert.
    const errorEl = fp.calendarContainer.querySelector(
      ".flatpickr-zone-error"
    ) as HTMLDivElement;
    expect(errorEl).toBeTruthy();
    expect(errorEl.getAttribute("role")).toBe("alert");
    expect(errorEl.classList.contains("active")).toBe(true);
    expect(errorEl.textContent).toContain("02:30");

    // A valid time after the jump commits and clears the error.
    fp.setDate("2026-03-29 03:30", true, FORMAT);
    expect(fp.selectedDates[0].getTime()).toBe(Date.UTC(2026, 2, 29, 1, 30));
    expect(fp.input.value).toBe("2026-03-29 03:30");
    expect(errorEl.classList.contains("active")).toBe(false);
    expect(onChange).toHaveBeenCalledTimes(1);
  });

  it("presents two offset-labeled choices for a backward-jump overlap and waits for explicit selection", () => {
    const onChange = jest.fn();
    fp = createInstance({
      zoneTable: BACKWARD_TABLE,
      enableTime: true,
      time_24hr: true,
      dateFormat: FORMAT,
      defaultDate: "2026-03-28 10:00",
      onChange,
    });

    const previousUtc = fp.selectedDates[0].getTime();
    onChange.mockClear();

    fp.setDate("2026-03-29 02:30", true, FORMAT);

    // No commit yet: previous value and selection intact, no change event.
    expect(fp.zoneChoice).toBeTruthy();
    expect(fp.selectedDates[0].getTime()).toBe(previousUtc);
    expect(fp.input.value).toBe("2026-03-28 10:00");
    expect(onChange).not.toHaveBeenCalled();

    const buttons = Array.from(
      fp.calendarContainer.querySelectorAll<HTMLButtonElement>(
        ".flatpickr-zone-choice"
      )
    );
    expect(buttons).toHaveLength(2);
    expect(buttons.map((b) => b.getAttribute("data-utc-ms"))).toEqual([
      String(Date.UTC(2026, 2, 29, 0, 30)),
      String(Date.UTC(2026, 2, 29, 1, 30)),
    ]);
    expect(buttons[0].textContent).toContain("UTC+02:00");
    expect(buttons[1].textContent).toContain("UTC+01:00");
    // Nothing is pre-selected by default.
    expect(
      buttons.some(
        (b) =>
          b.classList.contains("selected") ||
          b.getAttribute("aria-pressed") === "true"
      )
    ).toBe(false);

    // Explicitly choose the second (later UTC, +01:00) occurrence.
    clickElement(buttons[1]);

    expect(fp.zoneChoice).toBeNull();
    expect(fp.selectedDates[0].getTime()).toBe(Date.UTC(2026, 2, 29, 1, 30));
    expect(fp.selectedDates[0].toISOString()).toBe("2026-03-29T01:30:00.000Z");
    // Civil display text is identical for both occurrences.
    expect(fp.input.value).toBe("2026-03-29 02:30");
    expect(onChange).toHaveBeenCalledTimes(1);
  });

  it("cancels the ambiguity chooser and restores the previous value without change", () => {
    const onChange = jest.fn();
    fp = createInstance({
      zoneTable: BACKWARD_TABLE,
      enableTime: true,
      time_24hr: true,
      dateFormat: FORMAT,
      defaultDate: "2026-03-28 10:00",
      onChange,
    });

    const previousUtc = fp.selectedDates[0].getTime();

    fp.setDate("2026-03-29 02:30", true, FORMAT);
    expect(fp.zoneChoice).toBeTruthy();

    const cancel = fp.calendarContainer.querySelector<HTMLButtonElement>(
      ".flatpickr-zone-choices-cancel"
    )!;
    clickElement(cancel);

    expect(fp.zoneChoice).toBeNull();
    expect(fp.selectedDates[0].getTime()).toBe(previousUtc);
    expect(fp.input.value).toBe("2026-03-28 10:00");
    expect(onChange).not.toHaveBeenCalled();

    // Escape also cancels.
    fp.setDate("2026-03-29 02:30", true, FORMAT);
    expect(fp.zoneChoice).toBeTruthy();
    pressEscapeOn(fp.calendarContainer);
    expect(fp.zoneChoice).toBeNull();
    expect(fp.input.value).toBe("2026-03-28 10:00");
    expect(onChange).not.toHaveBeenCalled();
  });

  it("treats a Z-suffixed ISO setDate as a determined instant with no chooser", () => {
    fp = createInstance({
      zoneTable: BACKWARD_TABLE,
      enableTime: true,
      time_24hr: true,
      dateFormat: FORMAT,
    });

    fp.setDate("2026-03-29T01:30:00.000Z", true);

    expect(fp.zoneChoice).toBeNull();
    expect(fp.selectedDates[0].getTime()).toBe(Date.UTC(2026, 2, 29, 1, 30));
    // At 01:30Z the backward table is on +01:00 -> civil 02:30.
    expect(fp.input.value).toBe("2026-03-29 02:30");
    expect(
      fp.calendarContainer.querySelectorAll(".flatpickr-zone-choice")
    ).toHaveLength(0);
  });

  it("routes typed Enter text through the same gap/ambiguity path", () => {
    // Gap via typed input + Enter.
    const gapHandler = jest.fn();
    fp = createInstance({
      zoneTable: FORWARD_TABLE,
      allowInput: true,
      enableTime: true,
      time_24hr: true,
      dateFormat: FORMAT,
      defaultDate: "2026-03-28 10:00",
      errorHandler: gapHandler,
    });

    fp._input.value = "2026-03-29 02:30";
    pressEnterOn(fp._input);

    expect(gapHandler).toHaveBeenCalled();
    expect(fp.input.value).toBe("2026-03-28 10:00");
    expect(fp.zoneBlocked).toBe(true);

    destroyInstance(fp);

    // Ambiguity via typed input + Enter, then pick the first occurrence.
    const onChange = jest.fn();
    fp = createInstance({
      zoneTable: BACKWARD_TABLE,
      allowInput: true,
      enableTime: true,
      time_24hr: true,
      dateFormat: FORMAT,
      defaultDate: "2026-03-28 10:00",
      onChange,
    });

    fp._input.value = "2026-03-29 02:30";
    pressEnterOn(fp._input);
    expect(fp.zoneChoice).toBeTruthy();

    const buttons = fp.calendarContainer.querySelectorAll<HTMLButtonElement>(
      ".flatpickr-zone-choice"
    );
    clickElement(buttons[0]);

    expect(fp.selectedDates[0].getTime()).toBe(Date.UTC(2026, 2, 29, 0, 30));
    expect(fp.input.value).toBe("2026-03-29 02:30");
    expect(onChange).toHaveBeenCalledTimes(1);
  });

  it("routes mouse day clicks with the time box through the ambiguity gate", () => {
    const onChange = jest.fn();
    fp = createInstance({
      zoneTable: BACKWARD_TABLE,
      enableTime: true,
      time_24hr: true,
      dateFormat: FORMAT,
      defaultDate: "2026-03-01 12:00",
      onChange,
    });

    // Set the time box to the ambiguous wall time 02:30.
    fp.hourElement!.value = "02";
    fp.minuteElement!.value = "30";

    const cell = dayCell(fp, 29);
    clickElement(cell);

    expect(fp.zoneChoice).toBeTruthy();
    expect(onChange).not.toHaveBeenCalled();

    const buttons = fp.calendarContainer.querySelectorAll<HTMLButtonElement>(
      ".flatpickr-zone-choice"
    );
    // Pick the earlier occurrence (+02:00, 00:30Z).
    clickElement(buttons[0]);

    expect(fp.zoneChoice).toBeNull();
    expect(fp.selectedDates[0].getTime()).toBe(Date.UTC(2026, 2, 29, 0, 30));
    expect(fp.input.value).toBe("2026-03-29 02:30");
    expect(onChange).toHaveBeenCalledTimes(1);
    // The selected day cell is marked selected.
    const selected = fp.daysContainer!.querySelector(".flatpickr-day.selected");
    expect(selected?.textContent).toBe("29");
  });

  it("routes time-box increment/keyboard edits through the ambiguity gate", () => {
    const onChange = jest.fn();
    fp = createInstance({
      zoneTable: BACKWARD_TABLE,
      enableTime: true,
      time_24hr: true,
      dateFormat: FORMAT,
      defaultDate: "2026-03-29 01:00",
      onChange,
    });

    // Initial time box reflects the zone civil hour (01), not the host TZ.
    expect(fp.hourElement!.value).toBe("01");

    // The same "increment" event used by the spinner arrows and ArrowUp/Down
    // keyboard handling raises the hour to the ambiguous wall time 02:00.
    const inc = new CustomEvent("increment", {
      bubbles: true,
      cancelable: true,
    });
    Object.assign(inc, { delta: 1 });
    fp.hourElement!.dispatchEvent(inc);

    expect(fp.zoneChoice).toBeTruthy();
    expect(onChange).not.toHaveBeenCalled();

    const buttons = fp.calendarContainer.querySelectorAll<HTMLButtonElement>(
      ".flatpickr-zone-choice"
    );
    expect(buttons).toHaveLength(2);
    // Choose the second occurrence: 2026-03-29 02:00 +01:00 == 01:00Z (the transition instant).
    clickElement(buttons[1]);

    expect(fp.zoneChoice).toBeNull();
    expect(fp.selectedDates[0].getTime()).toBe(T);
    expect(fp.selectedDates[0].toISOString()).toBe("2026-03-29T01:00:00.000Z");
    expect(fp.input.value).toBe("2026-03-29 02:00");
    expect(fp.hourElement!.value).toBe("02");
    expect(onChange).toHaveBeenCalledTimes(1);
  });

  it("orders range endpoints by UTC and keeps both same-display-time occurrences", () => {
    const onChange = jest.fn();
    fp = createInstance({
      zoneTable: BACKWARD_TABLE,
      mode: "range",
      enableTime: true,
      time_24hr: true,
      dateFormat: FORMAT,
      onChange,
    });

    // Two determined instants that both display as 2026-03-29 02:30 in zone.
    fp.setDate(["2026-03-29T00:30:00.000Z", "2026-03-29T01:30:00.000Z"], true);

    expect(fp.selectedDates).toHaveLength(2);
    expect(fp.selectedDates[0].getTime()).toBe(Date.UTC(2026, 2, 29, 0, 30));
    expect(fp.selectedDates[1].getTime()).toBe(Date.UTC(2026, 2, 29, 1, 30));
    expect(fp.selectedDates[0].getTime()).toBeLessThan(
      fp.selectedDates[1].getTime()
    );
    expect(fp.formatDate(fp.selectedDates[0], FORMAT)).toBe("2026-03-29 02:30");
    expect(fp.formatDate(fp.selectedDates[1], FORMAT)).toBe("2026-03-29 02:30");
    // With enableTime the range string keeps both identical civil displays.
    expect(fp.input.value).toBe("2026-03-29 02:30 to 2026-03-29 02:30");
    expect(onChange).toHaveBeenCalledTimes(1);
  });

  it("resolves a no-transition table identically through setDate and mouse selection", () => {
    const onChange = jest.fn();
    fp = createInstance({
      zoneTable: FIXED_TABLE,
      dateFormat: "Y-m-d",
      defaultDate: "2026-03-01",
      onChange,
    });

    fp.setDate("2026-03-29", true, "Y-m-d");
    expect(fp.selectedDates[0].getTime()).toBe(
      Date.UTC(2026, 2, 28, 16, 0) // 2026-03-29 00:00 +08:00
    );
    expect(fp.input.value).toBe("2026-03-29");

    // Mouse click on the 28th (same zone, fixed offset) commits zone midnight.
    clickElement(dayCell(fp, 28));
    expect(fp.selectedDates[0].getTime()).toBe(Date.UTC(2026, 2, 27, 16, 0));
    expect(fp.input.value).toBe("2026-03-28");
    expect(onChange).toHaveBeenCalled();
  });

  it("does not affect plain host-timezone instances when zoneTable is absent", () => {
    fp = createInstance({ dateFormat: "Y-m-d" });
    fp.setDate("2026-02-28");
    expect(fp.selectedDates[0].getDate()).toBe(28);
    expect(fp.input.value).toBe("2026-02-28");
    expect(fp.zone).toBeUndefined();
    expect(
      fp.calendarContainer.querySelector(".flatpickr-zone-choices")
    ).toBeNull();
  });
});
