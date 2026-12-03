import {
  Instance,
  FlatpickrFn,
  DayElement,
  ZoneChoiceState,
} from "./types/instance";
import {
  Options,
  ParsedOptions,
  DateLimit,
  DateRangeLimit,
  DateOption,
  defaults as defaultOptions,
  Hook,
  HookKey,
  HOOKS,
} from "./types/options";

import { Locale, CustomLocale, key as LocaleKey } from "./types/locale";
import English from "./l10n/default";

import { arrayify, debounce, int, pad, IncrementEvent } from "./utils";
import {
  clearNode,
  createElement,
  createNumberInput,
  findParent,
  toggleClass,
  getEventTarget,
} from "./utils/dom";
import {
  compareDates,
  createDateParser,
  createDateFormatter,
  duration,
  isBetween,
  getDefaultHours,
  calculateSecondsSinceMidnight,
  parseSeconds,
  parseDateInput,
} from "./utils/dates";

import { tokenRegex, monthToStr } from "./utils/formatting";
import {
  ZoneTable,
  ZoneCivilParts,
  ZoneCandidate,
  ZoneGapResolution,
  ZoneAmbiguousResolution,
  ZoneError,
  ZONE_GAP_CODE,
  createZoneClock,
  validateZoneTable,
  formatCivilText,
  civilDateToUtcDate,
  weekNumberFromCivil,
} from "./utils/zone";

import "./utils/polyfills";

const DEBOUNCED_CHANGE_MS = 300;

function FlatpickrInstance(
  element: HTMLElement,
  instanceConfig?: Options
): Instance {
  const self = {
    config: {
      ...defaultOptions,
      ...flatpickr.defaultConfig,
    } as ParsedOptions,
    l10n: English,
  } as Instance;
  self.parseDate = createDateParser({ config: self.config, l10n: self.l10n });

  self._handlers = [];
  self.pluginElements = [];
  self.loadedPlugins = [];
  self._bind = bind;
  self._setHoursFromDate = setHoursFromDate;
  self._positionCalendar = positionCalendar;

  self.changeMonth = changeMonth;
  self.changeYear = changeYear;
  self.clear = clear;
  self.close = close;
  self.onMouseOver = onMouseOver;

  self._createElement = createElement;
  self.createDay = createDay;
  self.destroy = destroy;
  self.isEnabled = isEnabled;
  self.jumpToDate = jumpToDate;
  self.updateValue = updateValue;
  self.open = open;
  self.redraw = redraw;
  self.set = set;
  self.setDate = setDate;
  self.toggle = toggle;

  // -------------------------------------------------------------------------
  // Zone table support
  //
  // When config.zoneTable is present every civil component read goes through
  // self.zone and every committed value is a true UTC Date. When absent the
  // legacy host-timezone paths below are used unchanged.
  // -------------------------------------------------------------------------

  /** (Re)build the zone clock from the current config. */
  function setupZone() {
    self.zoneChoice = null;
    self.zoneBlocked = false;

    if (self.config.zoneTable) {
      const validationError = validateZoneTable(self.config.zoneTable);
      if (validationError) {
        self.config.errorHandler(new Error(`flatpickr: ${validationError}`));
        self.config.zoneTable = undefined;
        self.zone = undefined;
        return;
      }
      self.zone = createZoneClock(self.config.zoneTable as ZoneTable);
    } else {
      self.zone = undefined;
    }
  }

  /** Civil year/month of a Date in the active zone (host components without one). */
  function zoneYM(date: Date): { year: number; month: number } {
    if (self.zone) {
      const parts = self.zone.partsFromDate(date);
      return { year: parts.year, month: parts.month };
    }
    return { year: date.getFullYear(), month: date.getMonth() };
  }

  /** Civil time-of-day of a Date in the active zone. */
  function zoneTimeParts(
    date: Date
  ): {
    hours: number;
    minutes: number;
    seconds: number;
  } {
    if (self.zone) {
      const parts = self.zone.partsFromDate(date);
      return {
        hours: parts.hour,
        minutes: parts.minute,
        seconds: parts.second,
      };
    }
    return {
      hours: date.getHours(),
      minutes: date.getMinutes(),
      seconds: date.getSeconds(),
    };
  }

  /**
   * Compare two dates by calendar day in the active zone. With no zone table
   * this is the legacy host-midnight comparison. `timeless === false` compares
   * the true UTC instants.
   */
  function compareCalendarDates(
    date1: Date,
    date2: Date,
    timeless = true
  ): number {
    if (!self.zone) return compareDates(date1, date2, timeless);
    if (timeless === false) return date1.getTime() - date2.getTime();

    const p1 = self.zone.partsFromDate(date1);
    const p2 = self.zone.partsFromDate(date2);
    if (p1.year !== p2.year) return p1.year - p2.year;
    if (p1.month !== p2.month) return p1.month - p2.month;
    return p1.day - p2.day;
  }

  /** True UTC Date backing a calendar cell's zone civil day. */
  function cellDate(year: number, month: number, day: number): Date {
    if (self.zone) return civilDateToUtcDate(self.zone.zone, year, month, day);
    return new Date(year, month, day);
  }

  function getWeekForDate(date: Date): string | number {
    if (self.zone) return weekNumberFromCivil(self.zone.partsFromDate(date));
    return self.config.getWeek(date);
  }

  /** Configured default H/M/S with zone-aware min/max time clamping. */
  function getDefaultTimeParts(): {
    hours: number;
    minutes: number;
    seconds: number;
  } {
    if (!self.zone) return getDefaultHours(self.config);

    let hours = self.config.defaultHour;
    let minutes = self.config.defaultMinute;
    let seconds = self.config.defaultSeconds;

    const clampBoundary = (
      boundary: Date | undefined,
      hasTime: boolean,
      direction: "min" | "max"
    ) => {
      if (!boundary || !hasTime) return;
      const t = zoneTimeParts(boundary);
      if (direction === "min") {
        if (hours < t.hours) hours = t.hours;
        if (hours === t.hours && minutes < t.minutes) minutes = t.minutes;
        if (hours === t.hours && minutes === t.minutes && seconds < t.seconds)
          seconds = t.seconds;
      } else {
        hours = Math.min(hours, t.hours);
        if (hours === t.hours) minutes = Math.min(minutes, t.minutes);
        if (hours === t.hours && minutes === t.minutes)
          seconds = Math.min(seconds, t.seconds);
      }
    };

    clampBoundary(self.config.minDate, self.minDateHasTime, "min");
    clampBoundary(self.config.maxDate, self.maxDateHasTime, "max");
    clampBoundary(self.config._minTime, true, "min");
    clampBoundary(self.config._maxTime, true, "max");

    return { hours, minutes, seconds };
  }

  function ensureZoneErrorElem(): HTMLDivElement {
    if (self.zoneErrorElem) return self.zoneErrorElem;
    const el = createElement<HTMLDivElement>("div", "flatpickr-zone-error");
    el.setAttribute("role", "alert");
    el.style.display = "none";
    self.calendarContainer?.appendChild(el);
    self.zoneErrorElem = el;
    return el;
  }

  function showZoneGap(resolution: ZoneGapResolution) {
    const el = ensureZoneErrorElem();
    el.textContent = resolution.message;
    el.classList.add("active");
    el.style.display = "";
    self.zoneBlocked = true;

    // A programmatic setDate may reject while the panel is closed; reveal the
    // readable inline error in the calendar panel. Idempotent when already open.
    if (!self.isOpen && !self.config.inline && !self.config.static) {
      self.open();
    }
  }

  function clearZoneFeedback() {
    if (self.zoneErrorElem) {
      self.zoneErrorElem.classList.remove("active");
      self.zoneErrorElem.style.display = "none";
      self.zoneErrorElem.textContent = "";
    }
    if (!self.zoneChoice) self.zoneBlocked = false;
  }

  function ensureZoneChooser(): HTMLDivElement {
    if (self.zoneChooser) return self.zoneChooser;

    const chooser = createElement<HTMLDivElement>(
      "div",
      "flatpickr-zone-choices"
    );
    chooser.tabIndex = -1;
    chooser.setAttribute("role", "dialog");
    chooser.setAttribute(
      "aria-label",
      "Ambiguous zone time — choose the intended UTC moment"
    );

    const title = createElement<HTMLDivElement>(
      "div",
      "flatpickr-zone-choices-title"
    );
    const list = createElement<HTMLDivElement>(
      "div",
      "flatpickr-zone-choices-list"
    );
    const cancelBtn = createElement<HTMLButtonElement>(
      "button",
      "flatpickr-zone-choices-cancel",
      "Cancel"
    );
    cancelBtn.type = "button";

    chooser.appendChild(title);
    chooser.appendChild(list);
    chooser.appendChild(cancelBtn);
    self.calendarContainer?.appendChild(chooser);

    bind(cancelBtn, "click", (e?: Event) => {
      if (e) {
        e.preventDefault();
        e.stopPropagation();
      }
      cancelZoneChoice();
    });

    self.zoneChooser = chooser;
    return chooser;
  }

  function openZoneChooser(
    resolution: ZoneAmbiguousResolution,
    handlers: Pick<ZoneChoiceState, "origin" | "commit" | "cancel">
  ) {
    const chooser = ensureZoneChooser();
    const titleEl = chooser.querySelector(
      ".flatpickr-zone-choices-title"
    ) as HTMLDivElement;
    const list = chooser.querySelector(
      ".flatpickr-zone-choices-list"
    ) as HTMLDivElement;

    titleEl.textContent = resolution.message;
    clearNode(list);

    resolution.candidates.forEach((candidate, index) => {
      const btn = createElement<HTMLButtonElement>(
        "button",
        "flatpickr-zone-choice"
      );
      btn.type = "button";
      btn.setAttribute("data-zone-choice-index", String(index));
      btn.setAttribute("data-utc-ms", String(candidate.utcMs));
      btn.setAttribute("aria-label", candidate.label);

      btn.appendChild(
        createElement<HTMLSpanElement>(
          "span",
          "flatpickr-zone-choice-time",
          formatCivilText(candidate.civil)
        )
      );
      btn.appendChild(
        createElement<HTMLSpanElement>(
          "span",
          "flatpickr-zone-choice-offset",
          candidate.offsetTag
        )
      );
      btn.appendChild(
        createElement<HTMLSpanElement>(
          "span",
          "flatpickr-zone-choice-utc",
          candidate.utcIso
        )
      );

      bind(btn, "click", (e?: Event) => {
        if (e) {
          e.preventDefault();
          e.stopPropagation();
        }
        chooseZoneCandidate(candidate);
      });

      list.appendChild(btn);
    });

    // The first candidate is never selected by default: no candidate receives
    // any selected state and the commit only runs from an explicit click.
    self.zoneChoice = {
      civil: resolution.civil,
      candidates: resolution.candidates,
      origin: handlers.origin,
      commit: handlers.commit,
      cancel: handlers.cancel,
    };
    self.zoneBlocked = true;

    chooser.classList.add("active");
    chooser.style.display = "";

    // Programmatic setDate may resolve while the calendar is closed; surface
    // the chooser in the calendar panel.
    if (!self.isOpen && !self.config.inline && !self.config.static) {
      self.open();
    }

    try {
      chooser.focus();
    } catch (_) {
      /* focus is best-effort in headless environments */
    }
  }

  function closeZoneChooser() {
    if (self.zoneChooser) {
      self.zoneChooser.classList.remove("active");
      self.zoneChooser.style.display = "none";
      const list = self.zoneChooser.querySelector(
        ".flatpickr-zone-choices-list"
      );
      if (list) clearNode(list as HTMLElement);
    }
    self.zoneChoice = null;
    if (
      !self.zoneErrorElem ||
      !self.zoneErrorElem.classList.contains("active")
    ) {
      self.zoneBlocked = false;
    }
  }

  function chooseZoneCandidate(candidate: ZoneCandidate) {
    const state = self.zoneChoice;
    if (!state) return;
    closeZoneChooser();
    clearZoneFeedback();
    state.commit(new Date(candidate.utcMs), candidate);
  }

  function cancelZoneChoice() {
    const state = self.zoneChoice;
    if (!state) {
      closeZoneChooser();
      return;
    }
    closeZoneChooser();
    clearZoneFeedback();
    state.cancel();
  }

  function zoneGateActive(): boolean {
    return !!self.zoneChoice || self.zoneBlocked === true;
  }

  /** Re-render inputs from the committed selection (used after rejection/cancel). */
  function restoreCommittedInputs() {
    updateValue(false);
    syncTimeInputsFromDate(self.latestSelectedDateObj);
  }

  /**
   * Shared resolution gate for every civil-wall-time edit: mouse day clicks,
   * time-box spinner/keyboard edits, and text/setDate parsing.
   *
   * - unique mapping  -> `onResolved` with the true UTC Date
   * - gap (0 candidates) -> readable error, feedback, `onCancel` restore
   * - overlap (2+) -> explicit chooser; `onChoose` only after a user pick
   *
   * No change event is emitted by this gate itself; callers own change firing
   * for their interaction surface.
   */
  function commitZoneCivil(
    parts: ZoneCivilParts,
    handlers: {
      origin: ZoneChoiceState["origin"];
      onResolved?: (date: Date, candidate: ZoneCandidate) => void;
      onChoose?: (date: Date, candidate: ZoneCandidate) => void;
      onCancel?: () => void;
    }
  ): boolean {
    if (!self.zone) {
      const fallback = new Date(
        parts.year,
        parts.month,
        parts.day,
        parts.hour,
        parts.minute,
        parts.second
      );
      if (handlers.onResolved)
        handlers.onResolved(fallback, {
          utcMs: fallback.getTime(),
          offsetMinutes: 0,
          civil: parts,
          offsetLabel: "+00:00",
          offsetTag: "UTC+00:00",
          utcIso: fallback.toISOString(),
          label: "",
        });
      return true;
    }

    const resolution = self.zone.resolveCivil(parts);

    if (resolution.status === "ok") {
      closeZoneChooser();
      clearZoneFeedback();
      if (handlers.onResolved)
        handlers.onResolved(resolution.date, resolution.candidate);
      return true;
    }

    if (resolution.status === "gap") {
      closeZoneChooser();
      showZoneGap(resolution);
      self.config.errorHandler(
        new ZoneError(ZONE_GAP_CODE, resolution.message, resolution)
      );
      if (handlers.onCancel) handlers.onCancel();
      return false;
    }

    openZoneChooser(resolution, {
      origin: handlers.origin,
      commit: (date, candidate) => {
        if (handlers.onChoose) handlers.onChoose(date, candidate);
        else if (handlers.onResolved) handlers.onResolved(date, candidate);
      },
      cancel: () => {
        if (handlers.onCancel) handlers.onCancel();
      },
    });
    return false;
  }

  function replaceLatestSelectedDate(date: Date) {
    const latest = self.latestSelectedDateObj;
    const index = latest ? self.selectedDates.indexOf(latest) : -1;
    if (index >= 0) self.selectedDates[index] = date;
    else if (self.selectedDates.length > 0)
      self.selectedDates[self.selectedDates.length - 1] = date;
    self.latestSelectedDateObj = date;
  }

  /** Write military H/M/S into the time boxes and the AM/PM label. */
  function syncTimeInputValues(
    hours: number,
    minutes: number,
    seconds: number
  ) {
    if (!self.hourElement || !self.minuteElement || self.isMobile) return;

    self.hourElement.value = pad(
      !self.config.time_24hr
        ? ((12 + hours) % 12) + 12 * int(hours % 12 === 0)
        : hours
    );
    self.minuteElement.value = pad(minutes);

    if (self.amPM !== undefined)
      self.amPM.textContent = self.l10n.amPM[int(hours >= 12)];

    if (self.secondElement !== undefined)
      self.secondElement.value = pad(seconds);
  }

  function syncTimeInputsFromDate(dateObj?: Date) {
    const date = dateObj || self.latestSelectedDateObj;
    if (date && date instanceof Date) {
      const t = zoneTimeParts(date);
      syncTimeInputValues(t.hours, t.minutes, t.seconds);
    }
  }

  function setupHelperFunctions() {
    self.utils = {
      getDaysInMonth(month = self.currentMonth, yr = self.currentYear) {
        if (month === 1 && ((yr % 4 === 0 && yr % 100 !== 0) || yr % 400 === 0))
          return 29;

        return self.l10n.daysInMonth[month];
      },
    };
  }

  function init() {
    self.element = self.input = element as HTMLInputElement;
    self.isOpen = false;

    parseConfig();
    setupZone();
    setupLocale();
    setupInputs();
    setupDates();
    setupHelperFunctions();

    if (!self.isMobile) build();

    bindEvents();

    if (self.selectedDates.length || self.config.noCalendar) {
      if (self.config.enableTime) {
        setHoursFromDate(
          self.config.noCalendar ? self.latestSelectedDateObj : undefined
        );
      }
      updateValue(false);
    }

    setCalendarWidth();

    const isSafari = /^((?!chrome|android).)*safari/i.test(navigator.userAgent);

    /* TODO: investigate this further

      Currently, there is weird positioning behavior in safari causing pages
      to scroll up. https://github.com/chmln/flatpickr/issues/563

      However, most browsers are not Safari and positioning is expensive when used
      in scale. https://github.com/chmln/flatpickr/issues/1096
    */
    if (!self.isMobile && isSafari) {
      positionCalendar();
    }

    triggerEvent("onReady");
  }

  function getClosestActiveElement() {
    return (
      ((self.calendarContainer?.getRootNode() as unknown) as DocumentOrShadowRoot)
        .activeElement || document.activeElement
    );
  }

  function bindToInstance<F extends Function>(fn: F): F {
    return fn.bind(self);
  }

  function setCalendarWidth() {
    const config = self.config;

    if (config.weekNumbers === false && config.showMonths === 1) {
      return;
    } else if (config.noCalendar !== true) {
      window.requestAnimationFrame(function () {
        if (self.calendarContainer !== undefined) {
          self.calendarContainer.style.visibility = "hidden";
          self.calendarContainer.style.display = "block";
        }
        if (self.daysContainer !== undefined) {
          const daysWidth = (self.days.offsetWidth + 1) * config.showMonths;

          self.daysContainer.style.width = daysWidth + "px";

          self.calendarContainer.style.width =
            daysWidth +
            (self.weekWrapper !== undefined
              ? self.weekWrapper.offsetWidth
              : 0) +
            "px";

          self.calendarContainer.style.removeProperty("visibility");
          self.calendarContainer.style.removeProperty("display");
        }
      });
    }
  }

  /**
   * The handler for all events targeting the time inputs
   */
  function updateTime(
    e?: MouseEvent | IncrementEvent | KeyboardEvent | FocusEvent
  ) {
    // Focus moving onto the ambiguity chooser/candidate buttons triggers a
    // captured blur on the time container; the pending choice already owns
    // this civil time, so do not re-run the gate and rebuild the chooser.
    if (e !== undefined && e.type === "blur" && self.zoneChoice) return;

    if (self.selectedDates.length === 0) {
      const baseInstant =
        self.config.minDate === undefined ||
        compareCalendarDates(new Date(), self.config.minDate) >= 0
          ? new Date()
          : new Date(self.config.minDate.getTime());

      const defaults = getDefaultTimeParts();

      if (self.zone) {
        const baseParts = self.zone.partsFromDate(baseInstant);
        const parts: ZoneCivilParts = {
          ...baseParts,
          hour: defaults.hours,
          minute: defaults.minutes,
          second: defaults.seconds,
          millisecond: 0,
        };

        const resolution = self.zone.resolveCivil(parts);
        if (resolution.status === "ok") {
          self.selectedDates = [resolution.date];
          self.latestSelectedDateObj = resolution.date;
        } else {
          // Gap/ambiguity on the implicit default time goes through the same
          // gate; the time boxes already hold the default civil values.
          commitZoneCivil(parts, {
            origin: "time",
            onResolved: (date) => {
              self.selectedDates = [date];
              self.latestSelectedDateObj = date;
              syncTimeInputValues(
                defaults.hours,
                defaults.minutes,
                defaults.seconds
              );
              updateValue();
            },
            onCancel: () => syncTimeInputsFromDate(self.latestSelectedDateObj),
          });
          return;
        }
      } else {
        baseInstant.setHours(
          defaults.hours,
          defaults.minutes,
          defaults.seconds,
          baseInstant.getMilliseconds()
        );

        self.selectedDates = [baseInstant];
        self.latestSelectedDateObj = baseInstant;
      }
    }
    if (e !== undefined && e.type !== "blur") {
      timeWrapper(e);
    }

    const prevValue = self._input.value;

    setHoursFromInputs();
    updateValue();

    if (self._input.value !== prevValue) {
      self._debouncedChange();
    }
  }

  function ampm2military(hour: number, amPM: string) {
    return (hour % 12) + 12 * int(amPM === self.l10n.amPM[1]);
  }

  function military2ampm(hour: number) {
    switch (hour % 24) {
      case 0:
      case 12:
        return 12;

      default:
        return hour % 12;
    }
  }

  /**
   * Read the time inputs as military H/M/S, converting AM/PM and applying
   * min/max time clamping. Returns undefined when the time UI is absent.
   */
  function readTimeFromInputs():
    | { hours: number; minutes: number; seconds: number }
    | undefined {
    if (self.hourElement === undefined || self.minuteElement === undefined)
      return undefined;

    let hours = (parseInt(self.hourElement.value.slice(-2), 10) || 0) % 24,
      minutes = (parseInt(self.minuteElement.value, 10) || 0) % 60,
      seconds =
        self.secondElement !== undefined
          ? (parseInt(self.secondElement.value, 10) || 0) % 60
          : 0;

    if (self.amPM !== undefined) {
      hours = ampm2military(hours, self.amPM.textContent as string);
    }

    const limitMinHours =
      self.config.minTime !== undefined ||
      (self.config.minDate &&
        self.minDateHasTime &&
        self.latestSelectedDateObj &&
        compareCalendarDates(
          self.latestSelectedDateObj,
          self.config.minDate,
          true
        ) === 0);

    const limitMaxHours =
      self.config.maxTime !== undefined ||
      (self.config.maxDate &&
        self.maxDateHasTime &&
        self.latestSelectedDateObj &&
        compareCalendarDates(
          self.latestSelectedDateObj,
          self.config.maxDate,
          true
        ) === 0);

    if (
      self.config.maxTime !== undefined &&
      self.config.minTime !== undefined &&
      self.config.minTime > self.config.maxTime
    ) {
      const minParts = zoneTimeParts(self.config.minTime);
      const maxParts = zoneTimeParts(self.config.maxTime);
      const minBound = calculateSecondsSinceMidnight(
        minParts.hours,
        minParts.minutes,
        minParts.seconds
      );
      const maxBound = calculateSecondsSinceMidnight(
        maxParts.hours,
        maxParts.minutes,
        maxParts.seconds
      );
      const currentTime = calculateSecondsSinceMidnight(
        hours,
        minutes,
        seconds
      );

      if (currentTime > maxBound && currentTime < minBound) {
        const result = parseSeconds(minBound);
        hours = result[0];
        minutes = result[1];
        seconds = result[2];
      }
    } else {
      if (limitMaxHours) {
        const maxTime =
          self.config.maxTime !== undefined
            ? self.config.maxTime
            : (self.config.maxDate as Date);
        const maxParts = zoneTimeParts(maxTime);
        hours = Math.min(hours, maxParts.hours);
        if (hours === maxParts.hours)
          minutes = Math.min(minutes, maxParts.minutes);

        if (minutes === maxParts.minutes)
          seconds = Math.min(seconds, maxParts.seconds);
      }

      if (limitMinHours) {
        const minTime =
          self.config.minTime !== undefined
            ? self.config.minTime
            : self.config.minDate!;
        const minParts = zoneTimeParts(minTime);

        hours = Math.max(hours, minParts.hours);
        if (hours === minParts.hours && minutes < minParts.minutes)
          minutes = minParts.minutes;

        if (minutes === minParts.minutes)
          seconds = Math.max(seconds, minParts.seconds);
      }
    }

    return { hours, minutes, seconds };
  }

  /**
   * Syncs the selected date object time with user's time input.
   *
   * With a zone table the entered civil time is resolved through the shared
   * gap/ambiguity gate: nonexistent times are rejected and overlap times ask
   * for an explicit choice. Without a zone table the legacy host mutation
   * path (`setHours`) is used.
   */
  function setHoursFromInputs() {
    const time = readTimeFromInputs();
    if (!time) return;

    if (self.zone) {
      const base =
        self.latestSelectedDateObj ||
        self.selectedDates[self.selectedDates.length - 1] ||
        self.now;
      const baseParts = self.zone.partsFromDate(base);
      const parts: ZoneCivilParts = {
        ...baseParts,
        hour: time.hours,
        minute: time.minutes,
        second: time.seconds,
        millisecond: 0,
      };

      commitZoneCivil(parts, {
        origin: "time",
        onResolved: (date) => {
          replaceLatestSelectedDate(date);
          syncTimeInputValues(time.hours, time.minutes, time.seconds);
        },
        onChoose: (date) => {
          replaceLatestSelectedDate(date);
          syncTimeInputValues(time.hours, time.minutes, time.seconds);
          updateValue();
          triggerEvent("onChange");
        },
        onCancel: () => {
          // Restore the time boxes to the last committed civil time.
          syncTimeInputsFromDate(self.latestSelectedDateObj);
        },
      });
      return;
    }

    setHours(time.hours, time.minutes, time.seconds);
  }

  /**
   * Syncs time input values with a date (zone civil components when a zone
   * table is active, otherwise host components via the legacy `setHours`).
   */
  function setHoursFromDate(dateObj?: Date) {
    const date = dateObj || self.latestSelectedDateObj;

    if (date && date instanceof Date) {
      if (self.zone) {
        syncTimeInputsFromDate(date);
      } else {
        setHours(date.getHours(), date.getMinutes(), date.getSeconds());
      }
    }
  }

  /**
   * Sets the hours, minutes, and optionally seconds
   * of the latest selected date object and the
   * corresponding time inputs
   * @param {Number} hours the hour. whether its military
   *                 or am-pm gets inferred from config
   * @param {Number} minutes the minutes
   * @param {Number} seconds the seconds (optional)
   */
  function setHours(hours: number, minutes: number, seconds: number) {
    if (self.latestSelectedDateObj !== undefined) {
      self.latestSelectedDateObj.setHours(hours % 24, minutes, seconds || 0, 0);
    }

    if (!self.hourElement || !self.minuteElement || self.isMobile) return;

    self.hourElement.value = pad(
      !self.config.time_24hr
        ? ((12 + hours) % 12) + 12 * int(hours % 12 === 0)
        : hours
    );

    self.minuteElement.value = pad(minutes);

    if (self.amPM !== undefined)
      self.amPM.textContent = self.l10n.amPM[int(hours >= 12)];

    if (self.secondElement !== undefined)
      self.secondElement.value = pad(seconds);
  }

  /**
   * Handles the year input and incrementing events
   * @param {Event} event the keyup or increment event
   */
  function onYearInput(event: KeyboardEvent & IncrementEvent) {
    const eventTarget = getEventTarget(event) as HTMLInputElement;
    const year = parseInt(eventTarget.value) + (event.delta || 0);

    if (
      year / 1000 > 1 ||
      (event.key === "Enter" && !/[^\d]/.test(year.toString()))
    ) {
      changeYear(year);
    }
  }

  /**
   * Essentially addEventListener + tracking
   * @param {Element} element the element to addEventListener to
   * @param {String} event the event name
   * @param {Function} handler the event handler
   */
  function bind<E extends Element | Window | Document>(
    element: E | E[],
    event: string | string[],
    handler: (e?: any) => void,
    options?: { capture?: boolean; once?: boolean; passive?: boolean }
  ): void {
    if (event instanceof Array)
      return event.forEach((ev) => bind(element, ev, handler, options));

    if (element instanceof Array)
      return element.forEach((el) => bind(el, event, handler, options));

    element.addEventListener(event, handler, options);
    self._handlers.push({
      remove: () => element.removeEventListener(event, handler, options),
    });
  }

  function triggerChange() {
    triggerEvent("onChange");
  }

  /**
   * Adds all the necessary event listeners
   */
  function bindEvents(): void {
    if (self.config.wrap) {
      ["open", "close", "toggle", "clear"].forEach((evt) => {
        Array.prototype.forEach.call(
          self.element.querySelectorAll(`[data-${evt}]`),
          (el: HTMLElement) =>
            bind(
              el,
              "click",
              self[evt as "open" | "close" | "toggle" | "clear"]
            )
        );
      });
    }

    if (self.isMobile) {
      setupMobile();
      return;
    }

    const debouncedResize = debounce(onResize, 50);
    self._debouncedChange = debounce(triggerChange, DEBOUNCED_CHANGE_MS);

    if (self.daysContainer && !/iPhone|iPad|iPod/i.test(navigator.userAgent))
      bind(self.daysContainer, "mouseover", (e: MouseEvent) => {
        if (self.config.mode === "range")
          onMouseOver(getEventTarget(e) as DayElement);
      });

    bind(self._input, "keydown", onKeyDown);
    if (self.calendarContainer !== undefined) {
      bind(self.calendarContainer, "keydown", onKeyDown);
    }

    if (!self.config.inline && !self.config.static)
      bind(window, "resize", debouncedResize);

    if (window.ontouchstart !== undefined)
      bind(window.document, "touchstart", documentClick);
    else bind(window.document, "mousedown", documentClick);
    bind(window.document, "focus", documentClick, { capture: true });

    if (self.config.clickOpens === true) {
      bind(self._input, "focus", self.open);
      bind(self._input, "click", self.open);
    }

    if (self.daysContainer !== undefined) {
      bind(self.monthNav, "click", onMonthNavClick);

      bind(self.monthNav, ["keyup", "increment"], onYearInput);
      bind(self.daysContainer, "click", selectDate);
    }

    if (
      self.timeContainer !== undefined &&
      self.minuteElement !== undefined &&
      self.hourElement !== undefined
    ) {
      const selText = (e: FocusEvent) =>
        (getEventTarget(e) as HTMLInputElement).select();
      bind(self.timeContainer, ["increment"], updateTime);
      bind(self.timeContainer, "blur", updateTime, { capture: true });
      bind(self.timeContainer, "click", timeIncrement);

      bind([self.hourElement, self.minuteElement], ["focus", "click"], selText);

      if (self.secondElement !== undefined)
        bind(
          self.secondElement,
          "focus",
          () => self.secondElement && self.secondElement.select()
        );

      if (self.amPM !== undefined) {
        bind(self.amPM, "click", (e) => {
          updateTime(e);
        });
      }
    }

    if (self.config.allowInput) {
      bind(self._input, "blur", onBlur);
    }
  }

  /**
   * Set the calendar view to a particular date.
   * @param {Date} jumpDate the date to set the view to
   * @param {boolean} triggerChange if change events should be triggered
   */
  function jumpToDate(jumpDate?: DateOption, triggerChange?: boolean) {
    const jumpTo =
      jumpDate !== undefined
        ? self.parseDate(jumpDate)
        : self.latestSelectedDateObj ||
          (self.config.minDate && self.config.minDate > self.now
            ? self.config.minDate
            : self.config.maxDate && self.config.maxDate < self.now
            ? self.config.maxDate
            : self.now);

    const oldYear = self.currentYear;
    const oldMonth = self.currentMonth;

    try {
      if (jumpTo !== undefined) {
        const ym = zoneYM(jumpTo);
        self.currentYear = ym.year;
        self.currentMonth = ym.month;
      }
    } catch (e) {
      /* istanbul ignore next */
      e.message = "Invalid date supplied: " + jumpTo;
      self.config.errorHandler(e);
    }

    if (triggerChange && self.currentYear !== oldYear) {
      triggerEvent("onYearChange");
      buildMonthSwitch();
    }

    if (
      triggerChange &&
      (self.currentYear !== oldYear || self.currentMonth !== oldMonth)
    ) {
      triggerEvent("onMonthChange");
    }

    self.redraw();
  }

  /**
   * The up/down arrow handler for time inputs
   * @param {Event} e the click event
   */
  function timeIncrement(e: KeyboardEvent | MouseEvent) {
    const eventTarget = getEventTarget(e) as Element;
    if (~eventTarget.className.indexOf("arrow"))
      incrementNumInput(e, eventTarget.classList.contains("arrowUp") ? 1 : -1);
  }

  /**
   * Increments/decrements the value of input associ-
   * ated with the up/down arrow by dispatching an
   * "increment" event on the input.
   *
   * @param {Event} e the click event
   * @param {Number} delta the diff (usually 1 or -1)
   * @param {Element} inputElem the input element
   */
  function incrementNumInput(
    e: KeyboardEvent | MouseEvent | undefined,
    delta: number,
    inputElem?: HTMLInputElement
  ) {
    const target = e && (getEventTarget(e) as Element);
    const input =
      inputElem ||
      (target && target.parentNode && target.parentNode.firstChild);
    const event = createEvent("increment") as IncrementEvent;
    event.delta = delta;
    input && input.dispatchEvent(event);
  }

  function build() {
    const fragment = window.document.createDocumentFragment();
    self.calendarContainer = createElement<HTMLDivElement>(
      "div",
      "flatpickr-calendar"
    );
    self.calendarContainer.tabIndex = -1;

    if (!self.config.noCalendar) {
      fragment.appendChild(buildMonthNav());
      self.innerContainer = createElement<HTMLDivElement>(
        "div",
        "flatpickr-innerContainer"
      );

      if (self.config.weekNumbers) {
        const { weekWrapper, weekNumbers } = buildWeeks();
        self.innerContainer.appendChild(weekWrapper);
        self.weekNumbers = weekNumbers;
        self.weekWrapper = weekWrapper;
      }

      self.rContainer = createElement<HTMLDivElement>(
        "div",
        "flatpickr-rContainer"
      );
      self.rContainer.appendChild(buildWeekdays());

      if (!self.daysContainer) {
        self.daysContainer = createElement<HTMLDivElement>(
          "div",
          "flatpickr-days"
        );
        self.daysContainer.tabIndex = -1;
      }

      buildDays();

      self.rContainer.appendChild(self.daysContainer);
      self.innerContainer.appendChild(self.rContainer);
      fragment.appendChild(self.innerContainer);
    }

    if (self.config.enableTime) {
      fragment.appendChild(buildTime());
    }

    toggleClass(
      self.calendarContainer,
      "rangeMode",
      self.config.mode === "range"
    );

    toggleClass(
      self.calendarContainer,
      "animate",
      self.config.animate === true
    );

    toggleClass(
      self.calendarContainer,
      "multiMonth",
      self.config.showMonths > 1
    );

    self.calendarContainer.appendChild(fragment);

    const customAppend =
      self.config.appendTo !== undefined &&
      self.config.appendTo.nodeType !== undefined;

    if (self.config.inline || self.config.static) {
      self.calendarContainer.classList.add(
        self.config.inline ? "inline" : "static"
      );

      if (self.config.inline) {
        if (!customAppend && self.element.parentNode)
          self.element.parentNode.insertBefore(
            self.calendarContainer,
            self._input.nextSibling
          );
        else if (self.config.appendTo !== undefined)
          self.config.appendTo.appendChild(self.calendarContainer);
      }

      if (self.config.static) {
        const wrapper = createElement("div", "flatpickr-wrapper");
        if (self.element.parentNode)
          self.element.parentNode.insertBefore(wrapper, self.element);
        wrapper.appendChild(self.element);

        if (self.altInput) wrapper.appendChild(self.altInput);

        wrapper.appendChild(self.calendarContainer);
      }
    }

    if (!self.config.static && !self.config.inline)
      (self.config.appendTo !== undefined
        ? self.config.appendTo
        : window.document.body
      ).appendChild(self.calendarContainer);
  }

  function createDay(
    className: string,
    date: Date,
    _dayNumber: number,
    i: number
  ) {
    const dateIsEnabled = isEnabled(date, true),
      dayNumberLabel = self.zone
        ? self.zone.partsFromDate(date).day
        : date.getDate(),
      dayElement = createElement<DayElement>(
        "span",
        className,
        dayNumberLabel.toString()
      );

    dayElement.dateObj = date;
    dayElement.$i = i;
    dayElement.setAttribute(
      "aria-label",
      self.formatDate(date, self.config.ariaDateFormat)
    );

    if (
      className.indexOf("hidden") === -1 &&
      compareCalendarDates(date, self.now) === 0
    ) {
      self.todayDateElem = dayElement;
      dayElement.classList.add("today");
      dayElement.setAttribute("aria-current", "date");
    }

    if (dateIsEnabled) {
      dayElement.tabIndex = -1;
      if (isDateSelected(date)) {
        dayElement.classList.add("selected");
        self.selectedDateElem = dayElement;

        if (self.config.mode === "range") {
          toggleClass(
            dayElement,
            "startRange",
            self.selectedDates[0] &&
              compareCalendarDates(date, self.selectedDates[0], true) === 0
          );

          toggleClass(
            dayElement,
            "endRange",
            self.selectedDates[1] &&
              compareCalendarDates(date, self.selectedDates[1], true) === 0
          );

          if (className === "nextMonthDay") dayElement.classList.add("inRange");
        }
      }
    } else {
      dayElement.classList.add("flatpickr-disabled");
    }

    if (self.config.mode === "range") {
      if (isDateInRange(date) && !isDateSelected(date))
        dayElement.classList.add("inRange");
    }

    if (
      self.weekNumbers &&
      self.config.showMonths === 1 &&
      className !== "prevMonthDay" &&
      i % 7 === 6
    ) {
      self.weekNumbers.insertAdjacentHTML(
        "beforeend",
        "<span class='flatpickr-day'>" + getWeekForDate(date) + "</span>"
      );
    }

    triggerEvent("onDayCreate", dayElement);

    return dayElement;
  }

  function focusOnDayElem(targetNode: DayElement) {
    targetNode.focus();
    if (self.config.mode === "range") onMouseOver(targetNode);
  }

  function getFirstAvailableDay(delta: number) {
    const startMonth = delta > 0 ? 0 : self.config.showMonths - 1;
    const endMonth = delta > 0 ? self.config.showMonths : -1;

    for (let m = startMonth; m != endMonth; m += delta) {
      const month = (self.daysContainer as HTMLDivElement).children[m];
      const startIndex = delta > 0 ? 0 : month.children.length - 1;
      const endIndex = delta > 0 ? month.children.length : -1;

      for (let i = startIndex; i != endIndex; i += delta) {
        const c = month.children[i] as DayElement;
        if (c.className.indexOf("hidden") === -1 && isEnabled(c.dateObj))
          return c;
      }
    }
    return undefined;
  }

  function getNextAvailableDay(current: DayElement, delta: number) {
    const givenMonth =
      current.className.indexOf("Month") === -1
        ? zoneYM(current.dateObj).month
        : self.currentMonth;
    const endMonth = delta > 0 ? self.config.showMonths : -1;
    const loopDelta = delta > 0 ? 1 : -1;

    for (
      let m = givenMonth - self.currentMonth;
      m != endMonth;
      m += loopDelta
    ) {
      const month = (self.daysContainer as HTMLDivElement).children[m];
      const startIndex =
        givenMonth - self.currentMonth === m
          ? current.$i + delta
          : delta < 0
          ? month.children.length - 1
          : 0;
      const numMonthDays = month.children.length;

      for (
        let i = startIndex;
        i >= 0 && i < numMonthDays && i != (delta > 0 ? numMonthDays : -1);
        i += loopDelta
      ) {
        const c = month.children[i] as DayElement;
        if (
          c.className.indexOf("hidden") === -1 &&
          isEnabled(c.dateObj) &&
          Math.abs(current.$i - i) >= Math.abs(delta)
        )
          return focusOnDayElem(c);
      }
    }

    self.changeMonth(loopDelta);
    focusOnDay(getFirstAvailableDay(loopDelta), 0);
    return undefined;
  }

  function focusOnDay(current: DayElement | undefined, offset: number) {
    const activeElement = getClosestActiveElement();

    const dayFocused = isInView(activeElement || document.body);
    const startElem =
      current !== undefined
        ? current
        : dayFocused
        ? (activeElement as DayElement)
        : self.selectedDateElem !== undefined && isInView(self.selectedDateElem)
        ? self.selectedDateElem
        : self.todayDateElem !== undefined && isInView(self.todayDateElem)
        ? self.todayDateElem
        : getFirstAvailableDay(offset > 0 ? 1 : -1);

    if (startElem === undefined) {
      self._input.focus();
    } else if (!dayFocused) {
      focusOnDayElem(startElem);
    } else {
      getNextAvailableDay(startElem, offset);
    }
  }

  function buildMonthDays(year: number, month: number) {
    const firstOfMonth =
      (new Date(year, month, 1).getDay() - self.l10n.firstDayOfWeek + 7) % 7;

    const prevMonthDays = self.utils.getDaysInMonth(
      (month - 1 + 12) % 12,
      year
    );

    const daysInMonth = self.utils.getDaysInMonth(month, year),
      days = window.document.createDocumentFragment(),
      isMultiMonth = self.config.showMonths > 1,
      prevMonthDayClass = isMultiMonth ? "prevMonthDay hidden" : "prevMonthDay",
      nextMonthDayClass = isMultiMonth ? "nextMonthDay hidden" : "nextMonthDay";

    let dayNumber = prevMonthDays + 1 - firstOfMonth,
      dayIndex = 0;

    // prepend days from the ending of previous month
    for (; dayNumber <= prevMonthDays; dayNumber++, dayIndex++) {
      days.appendChild(
        createDay(
          `flatpickr-day ${prevMonthDayClass}`,
          cellDate(year, month - 1, dayNumber),
          dayNumber,
          dayIndex
        )
      );
    }

    // Start at 1 since there is no 0th day
    for (dayNumber = 1; dayNumber <= daysInMonth; dayNumber++, dayIndex++) {
      days.appendChild(
        createDay(
          "flatpickr-day",
          cellDate(year, month, dayNumber),
          dayNumber,
          dayIndex
        )
      );
    }

    // append days from the next month
    for (
      let dayNum = daysInMonth + 1;
      dayNum <= 42 - firstOfMonth &&
      (self.config.showMonths === 1 || dayIndex % 7 !== 0);
      dayNum++, dayIndex++
    ) {
      days.appendChild(
        createDay(
          `flatpickr-day ${nextMonthDayClass}`,
          cellDate(year, month + 1, dayNum % daysInMonth),
          dayNum,
          dayIndex
        )
      );
    }

    //updateNavigationCurrentMonth();

    const dayContainer = createElement<HTMLDivElement>("div", "dayContainer");
    dayContainer.appendChild(days);

    return dayContainer;
  }

  function buildDays() {
    if (self.daysContainer === undefined) {
      return;
    }

    clearNode(self.daysContainer);

    // TODO: week numbers for each month
    if (self.weekNumbers) clearNode(self.weekNumbers);

    const frag = document.createDocumentFragment();

    for (let i = 0; i < self.config.showMonths; i++) {
      const d = new Date(self.currentYear, self.currentMonth, 1);
      d.setMonth(self.currentMonth + i);

      frag.appendChild(buildMonthDays(d.getFullYear(), d.getMonth()));
    }

    self.daysContainer.appendChild(frag);

    self.days = self.daysContainer.firstChild as HTMLDivElement;
    if (self.config.mode === "range" && self.selectedDates.length === 1) {
      onMouseOver();
    }
  }

  function buildMonthSwitch() {
    if (
      self.config.showMonths > 1 ||
      self.config.monthSelectorType !== "dropdown"
    )
      return;

    const shouldBuildMonth = function (month: number): boolean {
      if (
        self.config.minDate !== undefined &&
        self.currentYear === zoneYM(self.config.minDate).year &&
        month < zoneYM(self.config.minDate).month
      ) {
        return false;
      }

      return !(
        self.config.maxDate !== undefined &&
        self.currentYear === zoneYM(self.config.maxDate).year &&
        month > zoneYM(self.config.maxDate).month
      );
    };

    self.monthsDropdownContainer.tabIndex = -1;

    self.monthsDropdownContainer.innerHTML = "";

    for (let i = 0; i < 12; i++) {
      if (!shouldBuildMonth(i)) continue;

      const month = createElement<HTMLOptionElement>(
        "option",
        "flatpickr-monthDropdown-month"
      );

      month.value = new Date(self.currentYear, i).getMonth().toString();
      month.textContent = monthToStr(
        i,
        self.config.shorthandCurrentMonth,
        self.l10n
      );
      month.tabIndex = -1;

      if (self.currentMonth === i) {
        month.selected = true;
      }

      self.monthsDropdownContainer.appendChild(month);
    }
  }

  function buildMonth() {
    const container = createElement("div", "flatpickr-month");
    const monthNavFragment = window.document.createDocumentFragment();

    let monthElement;

    if (
      self.config.showMonths > 1 ||
      self.config.monthSelectorType === "static"
    ) {
      monthElement = createElement<HTMLSpanElement>("span", "cur-month");
    } else {
      self.monthsDropdownContainer = createElement<HTMLSelectElement>(
        "select",
        "flatpickr-monthDropdown-months"
      );

      self.monthsDropdownContainer.setAttribute(
        "aria-label",
        self.l10n.monthAriaLabel
      );

      bind(self.monthsDropdownContainer, "change", (e: Event) => {
        const target = getEventTarget(e) as HTMLSelectElement;
        const selectedMonth = parseInt(target.value, 10);

        self.changeMonth(selectedMonth - self.currentMonth);

        triggerEvent("onMonthChange");
      });

      buildMonthSwitch();

      monthElement = self.monthsDropdownContainer;
    }

    const yearInput = createNumberInput("cur-year", { tabindex: "-1" });

    const yearElement = yearInput.getElementsByTagName(
      "input"
    )[0] as HTMLInputElement;
    yearElement.setAttribute("aria-label", self.l10n.yearAriaLabel);

    if (self.config.minDate) {
      yearElement.setAttribute(
        "min",
        zoneYM(self.config.minDate).year.toString()
      );
    }

    if (self.config.maxDate) {
      yearElement.setAttribute(
        "max",
        zoneYM(self.config.maxDate).year.toString()
      );

      yearElement.disabled =
        !!self.config.minDate &&
        zoneYM(self.config.minDate).year === zoneYM(self.config.maxDate).year;
    }

    const currentMonth = createElement<HTMLDivElement>(
      "div",
      "flatpickr-current-month"
    );
    currentMonth.appendChild(monthElement);
    currentMonth.appendChild(yearInput);

    monthNavFragment.appendChild(currentMonth);
    container.appendChild(monthNavFragment);

    return {
      container,
      yearElement,
      monthElement,
    };
  }

  function buildMonths() {
    clearNode(self.monthNav);
    self.monthNav.appendChild(self.prevMonthNav);

    if (self.config.showMonths) {
      self.yearElements = [];
      self.monthElements = [];
    }

    for (let m = self.config.showMonths; m--; ) {
      const month = buildMonth();
      self.yearElements.push(month.yearElement);
      self.monthElements.push(month.monthElement);
      self.monthNav.appendChild(month.container);
    }

    self.monthNav.appendChild(self.nextMonthNav);
  }

  function buildMonthNav() {
    self.monthNav = createElement<HTMLDivElement>("div", "flatpickr-months");
    self.yearElements = [];
    self.monthElements = [];

    self.prevMonthNav = createElement<HTMLSpanElement>(
      "span",
      "flatpickr-prev-month"
    );
    self.prevMonthNav.innerHTML = self.config.prevArrow;

    self.nextMonthNav = createElement("span", "flatpickr-next-month");
    self.nextMonthNav.innerHTML = self.config.nextArrow;

    buildMonths();

    Object.defineProperty(self, "_hidePrevMonthArrow", {
      get: () => self.__hidePrevMonthArrow,
      set(bool: boolean) {
        if (self.__hidePrevMonthArrow !== bool) {
          toggleClass(self.prevMonthNav, "flatpickr-disabled", bool);
          self.__hidePrevMonthArrow = bool;
        }
      },
    });

    Object.defineProperty(self, "_hideNextMonthArrow", {
      get: () => self.__hideNextMonthArrow,
      set(bool: boolean) {
        if (self.__hideNextMonthArrow !== bool) {
          toggleClass(self.nextMonthNav, "flatpickr-disabled", bool);
          self.__hideNextMonthArrow = bool;
        }
      },
    });

    self.currentYearElement = self.yearElements[0];

    updateNavigationCurrentMonth();

    return self.monthNav;
  }

  function buildTime() {
    self.calendarContainer.classList.add("hasTime");
    if (self.config.noCalendar)
      self.calendarContainer.classList.add("noCalendar");

    const defaults = getDefaultTimeParts();
    const initialTime = self.latestSelectedDateObj
      ? zoneTimeParts(self.latestSelectedDateObj)
      : defaults;

    self.timeContainer = createElement<HTMLDivElement>("div", "flatpickr-time");
    self.timeContainer.tabIndex = -1;
    const separator = createElement("span", "flatpickr-time-separator", ":");

    const hourInput = createNumberInput("flatpickr-hour", {
      "aria-label": self.l10n.hourAriaLabel,
    });
    self.hourElement = hourInput.getElementsByTagName(
      "input"
    )[0] as HTMLInputElement;

    const minuteInput = createNumberInput("flatpickr-minute", {
      "aria-label": self.l10n.minuteAriaLabel,
    });

    self.minuteElement = minuteInput.getElementsByTagName(
      "input"
    )[0] as HTMLInputElement;

    self.hourElement.tabIndex = self.minuteElement.tabIndex = -1;

    self.hourElement.value = pad(
      self.latestSelectedDateObj
        ? initialTime.hours
        : self.config.time_24hr
        ? defaults.hours
        : military2ampm(defaults.hours)
    );

    self.minuteElement.value = pad(
      self.latestSelectedDateObj ? initialTime.minutes : defaults.minutes
    );

    self.hourElement.setAttribute("step", self.config.hourIncrement.toString());
    self.minuteElement.setAttribute(
      "step",
      self.config.minuteIncrement.toString()
    );

    self.hourElement.setAttribute("min", self.config.time_24hr ? "0" : "1");
    self.hourElement.setAttribute("max", self.config.time_24hr ? "23" : "12");
    self.hourElement.setAttribute("maxlength", "2");

    self.minuteElement.setAttribute("min", "0");
    self.minuteElement.setAttribute("max", "59");
    self.minuteElement.setAttribute("maxlength", "2");

    self.timeContainer.appendChild(hourInput);
    self.timeContainer.appendChild(separator);
    self.timeContainer.appendChild(minuteInput);

    if (self.config.time_24hr) self.timeContainer.classList.add("time24hr");

    if (self.config.enableSeconds) {
      self.timeContainer.classList.add("hasSeconds");

      const secondInput = createNumberInput("flatpickr-second");
      self.secondElement = secondInput.getElementsByTagName(
        "input"
      )[0] as HTMLInputElement;

      self.secondElement.value = pad(
        self.latestSelectedDateObj ? initialTime.seconds : defaults.seconds
      );

      self.secondElement.setAttribute(
        "step",
        self.minuteElement.getAttribute("step") as string
      );
      self.secondElement.setAttribute("min", "0");
      self.secondElement.setAttribute("max", "59");
      self.secondElement.setAttribute("maxlength", "2");

      self.timeContainer.appendChild(
        createElement("span", "flatpickr-time-separator", ":")
      );
      self.timeContainer.appendChild(secondInput);
    }

    if (!self.config.time_24hr) {
      // add self.amPM if appropriate
      self.amPM = createElement(
        "span",
        "flatpickr-am-pm",
        self.l10n.amPM[
          int(
            (self.latestSelectedDateObj
              ? self.hourElement.value
              : self.config.defaultHour) > 11
          )
        ]
      );
      self.amPM.title = self.l10n.toggleTitle;
      self.amPM.tabIndex = -1;
      self.timeContainer.appendChild(self.amPM);
    }

    return self.timeContainer;
  }

  function buildWeekdays() {
    if (!self.weekdayContainer)
      self.weekdayContainer = createElement<HTMLDivElement>(
        "div",
        "flatpickr-weekdays"
      );
    else clearNode(self.weekdayContainer);

    for (let i = self.config.showMonths; i--; ) {
      const container = createElement<HTMLDivElement>(
        "div",
        "flatpickr-weekdaycontainer"
      );

      self.weekdayContainer.appendChild(container);
    }

    updateWeekdays();

    return self.weekdayContainer;
  }

  function updateWeekdays() {
    if (!self.weekdayContainer) {
      return;
    }

    const firstDayOfWeek = self.l10n.firstDayOfWeek;
    let weekdays = [...self.l10n.weekdays.shorthand];

    if (firstDayOfWeek > 0 && firstDayOfWeek < weekdays.length) {
      weekdays = [
        ...weekdays.splice(firstDayOfWeek, weekdays.length),
        ...weekdays.splice(0, firstDayOfWeek),
      ];
    }

    for (let i = self.config.showMonths; i--; ) {
      self.weekdayContainer.children[i].innerHTML = `
      <span class='flatpickr-weekday'>
        ${weekdays.join("</span><span class='flatpickr-weekday'>")}
      </span>
      `;
    }
  }

  /* istanbul ignore next */
  function buildWeeks() {
    self.calendarContainer.classList.add("hasWeeks");
    const weekWrapper = createElement<HTMLDivElement>(
      "div",
      "flatpickr-weekwrapper"
    );
    weekWrapper.appendChild(
      createElement("span", "flatpickr-weekday", self.l10n.weekAbbreviation)
    );
    const weekNumbers = createElement<HTMLDivElement>("div", "flatpickr-weeks");
    weekWrapper.appendChild(weekNumbers);

    return {
      weekWrapper,
      weekNumbers,
    };
  }

  function changeMonth(value: number, isOffset = true) {
    const delta = isOffset ? value : value - self.currentMonth;

    if (
      (delta < 0 && self._hidePrevMonthArrow === true) ||
      (delta > 0 && self._hideNextMonthArrow === true)
    )
      return;

    self.currentMonth += delta;

    if (self.currentMonth < 0 || self.currentMonth > 11) {
      self.currentYear += self.currentMonth > 11 ? 1 : -1;
      self.currentMonth = (self.currentMonth + 12) % 12;

      triggerEvent("onYearChange");
      buildMonthSwitch();
    }

    buildDays();

    triggerEvent("onMonthChange");
    updateNavigationCurrentMonth();
  }

  function clear(triggerChangeEvent = true, toInitial = true) {
    closeZoneChooser();
    clearZoneFeedback();

    self.input.value = "";

    if (self.altInput !== undefined) self.altInput.value = "";

    if (self.mobileInput !== undefined) self.mobileInput.value = "";

    self.selectedDates = [];
    self.latestSelectedDateObj = undefined;
    if (toInitial === true) {
      const initialYM = zoneYM(self._initialDate);
      self.currentYear = initialYM.year;
      self.currentMonth = initialYM.month;
    }

    if (self.config.enableTime === true) {
      const { hours, minutes, seconds } = getDefaultTimeParts();
      setHours(hours, minutes, seconds);
    }

    self.redraw();

    if (triggerChangeEvent)
      // triggerChangeEvent is true (default) or an Event
      triggerEvent("onChange");
  }

  function close() {
    self.isOpen = false;

    if (!self.isMobile) {
      if (self.calendarContainer !== undefined) {
        self.calendarContainer.classList.remove("open");
      }
      if (self._input !== undefined) {
        self._input.classList.remove("active");
      }
    }

    triggerEvent("onClose");
  }

  function destroy() {
    if (self.config !== undefined) triggerEvent("onDestroy");

    for (let i = self._handlers.length; i--; ) {
      self._handlers[i].remove();
    }

    self._handlers = [];

    if (self.mobileInput) {
      if (self.mobileInput.parentNode)
        self.mobileInput.parentNode.removeChild(self.mobileInput);
      self.mobileInput = undefined;
    } else if (self.calendarContainer && self.calendarContainer.parentNode) {
      if (self.config.static && self.calendarContainer.parentNode) {
        const wrapper = self.calendarContainer.parentNode;
        wrapper.lastChild && wrapper.removeChild(wrapper.lastChild);

        if (wrapper.parentNode) {
          while (wrapper.firstChild)
            wrapper.parentNode.insertBefore(wrapper.firstChild, wrapper);
          wrapper.parentNode.removeChild(wrapper);
        }
      } else
        self.calendarContainer.parentNode.removeChild(self.calendarContainer);
    }

    if (self.altInput) {
      self.input.type = "text";
      if (self.altInput.parentNode)
        self.altInput.parentNode.removeChild(self.altInput);
      delete self.altInput;
    }

    if (self.input) {
      self.input.type = (self.input as any)._type;
      self.input.classList.remove("flatpickr-input");
      self.input.removeAttribute("readonly");
    }

    ([
      "_showTimeInput",
      "latestSelectedDateObj",
      "_hideNextMonthArrow",
      "_hidePrevMonthArrow",
      "__hideNextMonthArrow",
      "__hidePrevMonthArrow",
      "isMobile",
      "isOpen",
      "selectedDateElem",
      "minDateHasTime",
      "maxDateHasTime",
      "days",
      "daysContainer",
      "_input",
      "_positionElement",
      "innerContainer",
      "rContainer",
      "monthNav",
      "todayDateElem",
      "calendarContainer",
      "weekdayContainer",
      "prevMonthNav",
      "nextMonthNav",
      "monthsDropdownContainer",
      "currentMonthElement",
      "currentYearElement",
      "navigationCurrentMonth",
      "selectedDateElem",
      "config",
    ] as (keyof Instance)[]).forEach((k) => {
      try {
        delete self[k as keyof Instance];
      } catch (_) {}
    });
  }

  function isCalendarElem(elem: HTMLElement) {
    return self.calendarContainer.contains(elem);
  }

  function documentClick(e: MouseEvent) {
    if (self.isOpen && !self.config.inline) {
      const eventTarget = getEventTarget(e);
      const isCalendarElement = isCalendarElem(eventTarget as HTMLElement);
      const isInput =
        eventTarget === self.input ||
        eventTarget === self.altInput ||
        self.element.contains(eventTarget as HTMLElement) ||
        // web components
        // e.path is not present in all browsers. circumventing typechecks
        ((e as any).path &&
          (e as any).path.indexOf &&
          (~(e as any).path.indexOf(self.input) ||
            ~(e as any).path.indexOf(self.altInput)));

      const lostFocus =
        !isInput &&
        !isCalendarElement &&
        !isCalendarElem(e.relatedTarget as HTMLElement);

      const isIgnored = !self.config.ignoredFocusElements.some((elem) =>
        elem.contains(eventTarget as Node)
      );

      if (lostFocus && isIgnored) {
        // An open ambiguity chooser is a pending decision: clicking outside
        // cancels it and restores the previous committed value.
        const hadZoneChoice = !!self.zoneChoice;
        if (hadZoneChoice) cancelZoneChoice();

        if (self.config.allowInput && !hadZoneChoice) {
          self.setDate(
            self._input.value,
            false,
            self.config.altInput
              ? self.config.altFormat
              : self.config.dateFormat
          );
        }

        if (
          !zoneGateActive() &&
          self.timeContainer !== undefined &&
          self.minuteElement !== undefined &&
          self.hourElement !== undefined &&
          self.input.value !== "" &&
          self.input.value !== undefined
        ) {
          updateTime();
        }

        // If the just-submitted text opened a gap error or an ambiguity
        // chooser, keep the panel open so the user can correct/choose.
        if (!zoneGateActive()) {
          self.close();

          if (
            self.config &&
            self.config.mode === "range" &&
            self.selectedDates.length === 1
          )
            self.clear(false);
        }
      }
    }
  }

  function changeYear(newYear: number) {
    if (
      !newYear ||
      (self.config.minDate && newYear < zoneYM(self.config.minDate).year) ||
      (self.config.maxDate && newYear > zoneYM(self.config.maxDate).year)
    )
      return;

    const newYearNum = newYear,
      isNewYear = self.currentYear !== newYearNum;

    self.currentYear = newYearNum || self.currentYear;

    if (
      self.config.maxDate &&
      self.currentYear === zoneYM(self.config.maxDate).year
    ) {
      self.currentMonth = Math.min(
        zoneYM(self.config.maxDate).month,
        self.currentMonth
      );
    } else if (
      self.config.minDate &&
      self.currentYear === zoneYM(self.config.minDate).year
    ) {
      self.currentMonth = Math.max(
        zoneYM(self.config.minDate).month,
        self.currentMonth
      );
    }

    if (isNewYear) {
      self.redraw();
      triggerEvent("onYearChange");
      buildMonthSwitch();
    }
  }

  function isEnabled(date: DateOption, timeless = true): boolean {
    const dateToCheck = self.parseDate(date, undefined, timeless); // timeless

    if (
      (self.config.minDate &&
        dateToCheck &&
        compareCalendarDates(
          dateToCheck,
          self.config.minDate,
          timeless !== undefined ? timeless : !self.minDateHasTime
        ) < 0) ||
      (self.config.maxDate &&
        dateToCheck &&
        compareCalendarDates(
          dateToCheck,
          self.config.maxDate,
          timeless !== undefined ? timeless : !self.maxDateHasTime
        ) > 0)
    )
      return false;
    if (!self.config.enable && self.config.disable.length === 0) return true;

    if (dateToCheck === undefined) return false;

    const bool = !!self.config.enable,
      array = self.config.enable ?? self.config.disable;

    for (let i = 0, d; i < array.length; i++) {
      d = array[i];

      if (
        typeof d === "function" &&
        d(dateToCheck) // disabled by function
      )
        return bool;
      else if (
        d instanceof Date &&
        dateToCheck !== undefined &&
        d.getTime() === dateToCheck.getTime()
      )
        // disabled by date
        return bool;
      else if (typeof d === "string") {
        // disabled by date string
        const parsed = self.parseDate(d, undefined, true);
        return parsed && parsed.getTime() === dateToCheck.getTime()
          ? bool
          : !bool;
      } else if (
        // disabled by range
        typeof d === "object" &&
        dateToCheck !== undefined &&
        (d as DateRangeLimit).from &&
        (d as DateRangeLimit).to &&
        dateToCheck.getTime() >= (d as DateRangeLimit<Date>).from.getTime() &&
        dateToCheck.getTime() <= (d as DateRangeLimit<Date>).to.getTime()
      )
        return bool;
    }

    return !bool;
  }

  function isInView(elem: Element) {
    if (self.daysContainer !== undefined)
      return (
        elem.className.indexOf("hidden") === -1 &&
        elem.className.indexOf("flatpickr-disabled") === -1 &&
        self.daysContainer.contains(elem)
      );
    return false;
  }

  function onBlur(e: FocusEvent) {
    const isInput = e.target === self._input;
    const valueChanged = self._input.value.trimEnd() !== getDateStr();

    if (
      isInput &&
      valueChanged &&
      !(e.relatedTarget && isCalendarElem(e.relatedTarget as HTMLElement))
    ) {
      self.setDate(
        self._input.value,
        true,
        e.target === self.altInput
          ? self.config.altFormat
          : self.config.dateFormat
      );
    }
  }

  function onKeyDown(e: KeyboardEvent) {
    // e.key                      e.keyCode
    // "Backspace"                        8
    // "Tab"                              9
    // "Enter"                           13
    // "Escape"     (IE "Esc")           27
    // "ArrowLeft"  (IE "Left")          37
    // "ArrowUp"    (IE "Up")            38
    // "ArrowRight" (IE "Right")         39
    // "ArrowDown"  (IE "Down")          40
    // "Delete"     (IE "Del")           46

    const eventTarget = getEventTarget(e);
    const isInput = self.config.wrap
      ? element.contains(eventTarget as HTMLElement)
      : eventTarget === self._input;
    const allowInput = self.config.allowInput;
    const allowKeydown = self.isOpen && (!allowInput || !isInput);
    const allowInlineKeydown = self.config.inline && isInput && !allowInput;

    if (e.keyCode === 13 && isInput) {
      if (allowInput) {
        self.setDate(
          self._input.value,
          true,
          eventTarget === self.altInput
            ? self.config.altFormat
            : self.config.dateFormat
        );

        // A gap error or pending ambiguity choice keeps the panel open so the
        // user can correct the time or pick a concrete occurrence.
        if (self.zone && zoneGateActive()) return;

        self.close();
        return (eventTarget as HTMLElement).blur();
      } else {
        self.open();
      }
    } else if (
      isCalendarElem(eventTarget as HTMLElement) ||
      allowKeydown ||
      allowInlineKeydown
    ) {
      const isTimeObj =
        !!self.timeContainer &&
        self.timeContainer.contains(eventTarget as HTMLElement);

      switch (e.keyCode) {
        case 13:
          if (isTimeObj) {
            e.preventDefault();
            updateTime();
            focusAndClose();
          } else selectDate(e);

          break;

        case 27: // escape
          e.preventDefault();
          if (self.zoneChoice) {
            cancelZoneChoice();
          } else {
            focusAndClose();
          }
          break;

        case 8:
        case 46:
          if (isInput && !self.config.allowInput) {
            e.preventDefault();
            self.clear();
          }
          break;

        case 37:
        case 39:
          if (!isTimeObj && !isInput) {
            e.preventDefault();

            const activeElement = getClosestActiveElement();
            if (
              self.daysContainer !== undefined &&
              (allowInput === false ||
                (activeElement && isInView(activeElement)))
            ) {
              const delta = e.keyCode === 39 ? 1 : -1;

              if (!e.ctrlKey) focusOnDay(undefined, delta);
              else {
                e.stopPropagation();
                changeMonth(delta);
                focusOnDay(getFirstAvailableDay(1), 0);
              }
            }
          } else if (self.hourElement) self.hourElement.focus();

          break;

        case 38:
        case 40:
          e.preventDefault();
          const delta = e.keyCode === 40 ? 1 : -1;
          if (
            (self.daysContainer &&
              (eventTarget as DayElement).$i !== undefined) ||
            eventTarget === self.input ||
            eventTarget === self.altInput
          ) {
            if (e.ctrlKey) {
              e.stopPropagation();
              changeYear(self.currentYear - delta);
              focusOnDay(getFirstAvailableDay(1), 0);
            } else if (!isTimeObj) focusOnDay(undefined, delta * 7);
          } else if (eventTarget === self.currentYearElement) {
            changeYear(self.currentYear - delta);
          } else if (self.config.enableTime) {
            if (!isTimeObj && self.hourElement) self.hourElement.focus();
            updateTime(e);
            self._debouncedChange();
          }

          break;

        case 9:
          if (isTimeObj) {
            const elems = ([
              self.hourElement,
              self.minuteElement,
              self.secondElement,
              self.amPM,
            ] as Node[])
              .concat(self.pluginElements)
              .filter((x) => x) as HTMLInputElement[];

            const i = elems.indexOf(eventTarget as HTMLInputElement);

            if (i !== -1) {
              const target = elems[i + (e.shiftKey ? -1 : 1)];
              e.preventDefault();
              (target || self._input).focus();
            }
          } else if (
            !self.config.noCalendar &&
            self.daysContainer &&
            self.daysContainer.contains(eventTarget as Node) &&
            e.shiftKey
          ) {
            e.preventDefault();
            self._input.focus();
          }

          break;

        default:
          break;
      }
    }

    if (self.amPM !== undefined && eventTarget === self.amPM) {
      switch (e.key) {
        case self.l10n.amPM[0].charAt(0):
        case self.l10n.amPM[0].charAt(0).toLowerCase():
          self.amPM.textContent = self.l10n.amPM[0];
          setHoursFromInputs();
          updateValue();

          break;

        case self.l10n.amPM[1].charAt(0):
        case self.l10n.amPM[1].charAt(0).toLowerCase():
          self.amPM.textContent = self.l10n.amPM[1];
          setHoursFromInputs();
          updateValue();

          break;
      }
    }

    if (isInput || isCalendarElem(eventTarget as HTMLElement)) {
      triggerEvent("onKeyDown", e);
    }
  }

  function onMouseOver(elem?: DayElement, cellClass = "flatpickr-day") {
    if (
      self.selectedDates.length !== 1 ||
      (elem &&
        (!elem.classList.contains(cellClass) ||
          elem.classList.contains("flatpickr-disabled")))
    )
      return;

    const hoverDate = elem
        ? elem.dateObj.getTime()
        : (self.days.firstElementChild as DayElement).dateObj.getTime(),
      initialDate = (self.parseDate(
        self.selectedDates[0],
        undefined,
        true
      ) as Date).getTime(),
      // In a zone table both the hover cell and the selected anchor are
      // civil-midnight instants; compare by those day anchors so transition
      // days (23/25h) do not shift the hover scan.
      anchorTime = self.zone ? initialDate : self.selectedDates[0].getTime(),
      rangeStartDate = Math.min(hoverDate, anchorTime),
      rangeEndDate = Math.max(hoverDate, anchorTime);

    let containsDisabled = false;

    let minRange = 0,
      maxRange = 0;

    const markDisabledRange = (t: number) => {
      if (!isEnabled(new Date(t), true)) {
        containsDisabled =
          containsDisabled || (t > rangeStartDate && t < rangeEndDate);

        if (t < initialDate && (!minRange || t > minRange)) minRange = t;
        else if (t > initialDate && (!maxRange || t < maxRange)) maxRange = t;
      }
    };

    if (self.zone) {
      // Iterate zone civil days (not fixed 24h steps) across the hover range.
      const startParts = self.zone.partsFromUtc(rangeStartDate);
      const endParts = self.zone.partsFromUtc(rangeEndDate);
      let cur = {
        year: startParts.year,
        month: startParts.month,
        day: startParts.day,
      };

      for (let guard = 0; guard < 400; guard++) {
        const t = civilDateToUtcDate(
          self.zone.zone,
          cur.year,
          cur.month,
          cur.day,
          0
        ).getTime();
        markDisabledRange(t);

        if (
          cur.year === endParts.year &&
          cur.month === endParts.month &&
          cur.day === endParts.day
        )
          break;

        const next = new Date(Date.UTC(cur.year, cur.month, cur.day + 1));
        cur = {
          year: next.getUTCFullYear(),
          month: next.getUTCMonth(),
          day: next.getUTCDate(),
        };
      }
    } else {
      for (let t = rangeStartDate; t < rangeEndDate; t += duration.DAY) {
        markDisabledRange(t);
      }
    }

    const hoverableCells = Array.from(
      self.rContainer!.querySelectorAll(
        `*:nth-child(-n+${self.config.showMonths}) > .${cellClass}`
      )
    ) as DayElement[];

    hoverableCells.forEach((dayElem) => {
      const date = dayElem.dateObj;

      const timestamp = date.getTime();

      const outOfRange =
        (minRange > 0 && timestamp < minRange) ||
        (maxRange > 0 && timestamp > maxRange);

      if (outOfRange) {
        dayElem.classList.add("notAllowed");
        ["inRange", "startRange", "endRange"].forEach((c) => {
          dayElem.classList.remove(c);
        });
        return;
      } else if (containsDisabled && !outOfRange) return;

      ["startRange", "inRange", "endRange", "notAllowed"].forEach((c) => {
        dayElem.classList.remove(c);
      });

      if (elem !== undefined) {
        elem.classList.add(hoverDate <= anchorTime ? "startRange" : "endRange");

        if (initialDate < hoverDate && timestamp === initialDate)
          dayElem.classList.add("startRange");
        else if (initialDate > hoverDate && timestamp === initialDate)
          dayElem.classList.add("endRange");
        if (
          timestamp >= minRange &&
          (maxRange === 0 || timestamp <= maxRange) &&
          isBetween(timestamp, initialDate, hoverDate)
        )
          dayElem.classList.add("inRange");
      }
    });
  }

  function onResize() {
    if (self.isOpen && !self.config.static && !self.config.inline)
      positionCalendar();
  }

  function open(
    e?: FocusEvent | MouseEvent,
    positionElement = self._positionElement
  ) {
    if (self.isMobile === true) {
      if (e) {
        e.preventDefault();
        const eventTarget = getEventTarget(e);
        if (eventTarget) {
          (eventTarget as HTMLInputElement).blur();
        }
      }

      if (self.mobileInput !== undefined) {
        self.mobileInput.focus();
        self.mobileInput.click();
      }

      triggerEvent("onOpen");
      return;
    } else if (self._input.disabled || self.config.inline) {
      return;
    }

    const wasOpen = self.isOpen;

    self.isOpen = true;

    if (!wasOpen) {
      self.calendarContainer.classList.add("open");
      self._input.classList.add("active");
      triggerEvent("onOpen");
      positionCalendar(positionElement);
    }

    if (self.config.enableTime === true && self.config.noCalendar === true) {
      if (
        self.config.allowInput === false &&
        (e === undefined ||
          !(self.timeContainer as HTMLDivElement).contains(
            e.relatedTarget as Node
          ))
      ) {
        setTimeout(() => (self.hourElement as HTMLInputElement).select(), 50);
      }
    }
  }

  function minMaxDateSetter(type: "min" | "max") {
    return (date: DateOption) => {
      const dateObj = (self.config[
        `_${type}Date` as "_minDate" | "_maxDate"
      ] = self.parseDate(date, self.config.dateFormat));

      const inverseDateObj =
        self.config[
          `_${type === "min" ? "max" : "min"}Date` as "_minDate" | "_maxDate"
        ];

      if (dateObj !== undefined) {
        const dateTimeParts = zoneTimeParts(dateObj);
        self[type === "min" ? "minDateHasTime" : "maxDateHasTime"] =
          dateTimeParts.hours > 0 ||
          dateTimeParts.minutes > 0 ||
          dateTimeParts.seconds > 0;
      }

      if (self.selectedDates) {
        self.selectedDates = self.selectedDates.filter((d) => isEnabled(d));
        if (!self.selectedDates.length && type === "min")
          setHoursFromDate(dateObj);
        updateValue();
      }

      if (self.daysContainer) {
        redraw();

        if (dateObj !== undefined)
          self.currentYearElement[type] = zoneYM(dateObj).year.toString();
        else self.currentYearElement.removeAttribute(type);

        self.currentYearElement.disabled =
          !!inverseDateObj &&
          dateObj !== undefined &&
          zoneYM(inverseDateObj).year === zoneYM(dateObj).year;
      }
    };
  }

  function parseConfig() {
    const boolOpts: (keyof Options)[] = [
      "wrap",
      "weekNumbers",
      "allowInput",
      "allowInvalidPreload",
      "clickOpens",
      "time_24hr",
      "enableTime",
      "noCalendar",
      "altInput",
      "shorthandCurrentMonth",
      "inline",
      "static",
      "enableSeconds",
      "disableMobile",
    ];

    const userConfig = {
      ...JSON.parse(JSON.stringify(element.dataset || {})),
      ...instanceConfig,
    } as Options;

    const formats = {} as Record<"dateFormat" | "altFormat", string>;

    self.config.parseDate = userConfig.parseDate;
    self.config.formatDate = userConfig.formatDate;

    Object.defineProperty(self.config, "enable", {
      get: () => self.config._enable,
      set: (dates) => {
        self.config._enable = parseDateRules(dates);
      },
    });

    Object.defineProperty(self.config, "disable", {
      get: () => self.config._disable,
      set: (dates) => {
        self.config._disable = parseDateRules(dates);
      },
    });

    const timeMode = userConfig.mode === "time";

    if (!userConfig.dateFormat && (userConfig.enableTime || timeMode)) {
      const defaultDateFormat =
        flatpickr.defaultConfig.dateFormat || defaultOptions.dateFormat;
      formats.dateFormat =
        userConfig.noCalendar || timeMode
          ? "H:i" + (userConfig.enableSeconds ? ":S" : "")
          : defaultDateFormat + " H:i" + (userConfig.enableSeconds ? ":S" : "");
    }

    if (
      userConfig.altInput &&
      (userConfig.enableTime || timeMode) &&
      !userConfig.altFormat
    ) {
      const defaultAltFormat =
        flatpickr.defaultConfig.altFormat || defaultOptions.altFormat;
      formats.altFormat =
        userConfig.noCalendar || timeMode
          ? "h:i" + (userConfig.enableSeconds ? ":S K" : " K")
          : defaultAltFormat + ` h:i${userConfig.enableSeconds ? ":S" : ""} K`;
    }

    Object.defineProperty(self.config, "minDate", {
      get: () => self.config._minDate,
      set: minMaxDateSetter("min"),
    });

    Object.defineProperty(self.config, "maxDate", {
      get: () => self.config._maxDate,
      set: minMaxDateSetter("max"),
    });

    const minMaxTimeSetter = (type: string) => (val: any) => {
      self.config[type === "min" ? "_minTime" : "_maxTime"] = self.parseDate(
        val,
        "H:i:S"
      );
    };

    Object.defineProperty(self.config, "minTime", {
      get: () => self.config._minTime,
      set: minMaxTimeSetter("min"),
    });

    Object.defineProperty(self.config, "maxTime", {
      get: () => self.config._maxTime,
      set: minMaxTimeSetter("max"),
    });

    if (userConfig.mode === "time") {
      self.config.noCalendar = true;
      self.config.enableTime = true;
    }

    Object.assign(self.config, formats, userConfig);

    for (let i = 0; i < boolOpts.length; i++)
      // https://github.com/microsoft/TypeScript/issues/31663
      (self.config as any)[boolOpts[i]] =
        self.config[boolOpts[i]] === true ||
        self.config[boolOpts[i]] === "true";

    HOOKS.filter((hook) => self.config[hook] !== undefined).forEach((hook) => {
      self.config[hook] = arrayify(self.config[hook] || []).map(bindToInstance);
    });

    self.isMobile =
      !self.config.disableMobile &&
      !self.config.inline &&
      self.config.mode === "single" &&
      !self.config.disable.length &&
      !self.config.enable &&
      !self.config.weekNumbers &&
      /Android|webOS|iPhone|iPad|iPod|BlackBerry|IEMobile|Opera Mini/i.test(
        navigator.userAgent
      );

    for (let i = 0; i < self.config.plugins.length; i++) {
      const pluginConf = self.config.plugins[i](self) || ({} as Options);
      for (const key in pluginConf) {
        if (HOOKS.indexOf(key as HookKey) > -1) {
          (self.config as any)[key] = arrayify(
            pluginConf[key as HookKey] as Hook
          )
            .map(bindToInstance)
            .concat(self.config[key as HookKey]);
        } else if (typeof userConfig[key as keyof Options] === "undefined")
          (self.config as any)[key] = pluginConf[key as keyof Options] as any;
      }
    }

    if (!userConfig.altInputClass) {
      self.config.altInputClass =
        getInputElem().className + " " + self.config.altInputClass;
    }

    triggerEvent("onParseConfig");
  }

  function getInputElem() {
    return self.config.wrap
      ? (element.querySelector("[data-input]") as HTMLInputElement)
      : (element as HTMLInputElement);
  }

  function setupLocale() {
    if (
      typeof self.config.locale !== "object" &&
      typeof flatpickr.l10ns[self.config.locale as LocaleKey] === "undefined"
    )
      self.config.errorHandler(
        new Error(`flatpickr: invalid locale ${self.config.locale}`)
      );

    self.l10n = {
      ...(flatpickr.l10ns.default as Locale),
      ...(typeof self.config.locale === "object"
        ? self.config.locale
        : self.config.locale !== "default"
        ? flatpickr.l10ns[self.config.locale as LocaleKey]
        : undefined),
    };

    tokenRegex.D = `(${self.l10n.weekdays.shorthand.join("|")})`;
    tokenRegex.l = `(${self.l10n.weekdays.longhand.join("|")})`;
    tokenRegex.M = `(${self.l10n.months.shorthand.join("|")})`;
    tokenRegex.F = `(${self.l10n.months.longhand.join("|")})`;
    tokenRegex.K = `(${self.l10n.amPM[0]}|${
      self.l10n.amPM[1]
    }|${self.l10n.amPM[0].toLowerCase()}|${self.l10n.amPM[1].toLowerCase()})`;

    const userConfig = {
      ...instanceConfig,
      ...JSON.parse(JSON.stringify(element.dataset || {})),
    } as Options;

    if (
      userConfig.time_24hr === undefined &&
      flatpickr.defaultConfig.time_24hr === undefined
    ) {
      self.config.time_24hr = self.l10n.time_24hr;
    }

    self.formatDate = createDateFormatter(self);
    self.parseDate = createDateParser({ config: self.config, l10n: self.l10n });
  }

  function positionCalendar(customPositionElement?: HTMLElement) {
    if (typeof self.config.position === "function") {
      return void self.config.position(self, customPositionElement);
    }
    if (self.calendarContainer === undefined) return;

    triggerEvent("onPreCalendarPosition");
    const positionElement = customPositionElement || self._positionElement;

    const calendarHeight = Array.prototype.reduce.call(
        self.calendarContainer.children,
        ((acc: number, child: HTMLElement) => acc + child.offsetHeight) as any,
        0
      ) as number,
      calendarWidth = self.calendarContainer.offsetWidth,
      configPos = self.config.position.split(" "),
      configPosVertical = configPos[0],
      configPosHorizontal = configPos.length > 1 ? configPos[1] : null,
      inputBounds = positionElement.getBoundingClientRect(),
      distanceFromBottom = window.innerHeight - inputBounds.bottom,
      showOnTop =
        configPosVertical === "above" ||
        (configPosVertical !== "below" &&
          distanceFromBottom < calendarHeight &&
          inputBounds.top > calendarHeight);

    const top =
      window.pageYOffset +
      inputBounds.top +
      (!showOnTop ? positionElement.offsetHeight + 2 : -calendarHeight - 2);

    toggleClass(self.calendarContainer, "arrowTop", !showOnTop);
    toggleClass(self.calendarContainer, "arrowBottom", showOnTop);

    if (self.config.inline) return;

    let left = window.pageXOffset + inputBounds.left;
    let isCenter = false;
    let isRight = false;

    if (configPosHorizontal === "center") {
      left -= (calendarWidth - inputBounds.width) / 2;
      isCenter = true;
    } else if (configPosHorizontal === "right") {
      left -= calendarWidth - inputBounds.width;
      isRight = true;
    }

    toggleClass(self.calendarContainer, "arrowLeft", !isCenter && !isRight);
    toggleClass(self.calendarContainer, "arrowCenter", isCenter);
    toggleClass(self.calendarContainer, "arrowRight", isRight);

    const right =
      window.document.body.offsetWidth -
      (window.pageXOffset + inputBounds.right);
    const rightMost = left + calendarWidth > window.document.body.offsetWidth;
    const centerMost = right + calendarWidth > window.document.body.offsetWidth;

    toggleClass(self.calendarContainer, "rightMost", rightMost);

    if (self.config.static) return;

    self.calendarContainer.style.top = `${top}px`;

    if (!rightMost) {
      self.calendarContainer.style.left = `${left}px`;
      self.calendarContainer.style.right = "auto";
    } else if (!centerMost) {
      self.calendarContainer.style.left = "auto";
      self.calendarContainer.style.right = `${right}px`;
    } else {
      const doc = getDocumentStyleSheet() as CSSStyleSheet;
      // some testing environments don't have css support
      if (doc === undefined) return;
      const bodyWidth = window.document.body.offsetWidth;
      const centerLeft = Math.max(0, bodyWidth / 2 - calendarWidth / 2);
      const centerBefore = ".flatpickr-calendar.centerMost:before";
      const centerAfter = ".flatpickr-calendar.centerMost:after";
      const centerIndex = doc.cssRules.length;
      const centerStyle = `{left:${inputBounds.left}px;right:auto;}`;
      toggleClass(self.calendarContainer, "rightMost", false);
      toggleClass(self.calendarContainer, "centerMost", true);
      doc.insertRule(
        `${centerBefore},${centerAfter}${centerStyle}`,
        centerIndex
      );
      self.calendarContainer.style.left = `${centerLeft}px`;
      self.calendarContainer.style.right = "auto";
    }
  }

  function getDocumentStyleSheet() {
    let editableSheet = null;
    for (let i = 0; i < document.styleSheets.length; i++) {
      const sheet = document.styleSheets[i] as CSSStyleSheet;
      if (!sheet.cssRules) continue;
      try {
        sheet.cssRules;
      } catch (err) {
        continue;
      }
      editableSheet = sheet;
      break;
    }
    return editableSheet != null ? editableSheet : createStyleSheet();
  }

  function createStyleSheet() {
    const style = document.createElement("style");
    document.head.appendChild(style);
    return style.sheet as CSSStyleSheet;
  }

  function redraw() {
    if (self.config.noCalendar || self.isMobile) return;

    buildMonthSwitch();
    updateNavigationCurrentMonth();
    buildDays();
  }

  function focusAndClose() {
    self._input.focus();

    if (
      window.navigator.userAgent.indexOf("MSIE") !== -1 ||
      navigator.msMaxTouchPoints !== undefined
    ) {
      // hack - bugs in the way IE handles focus keeps the calendar open
      setTimeout(self.close, 0);
    } else {
      self.close();
    }
  }

  function selectDate(e: MouseEvent | KeyboardEvent) {
    e.preventDefault();
    e.stopPropagation();

    const isSelectable = (day: Element) =>
      day.classList &&
      day.classList.contains("flatpickr-day") &&
      !day.classList.contains("flatpickr-disabled") &&
      !day.classList.contains("notAllowed");

    const t = findParent(getEventTarget(e) as Element, isSelectable);

    if (t === undefined) return;

    const target = t as DayElement;

    if (self.zone) {
      // Mouse/keyboard day selection goes through the same civil-time
      // resolution gate as text input and setDate: the clicked cell supplies
      // the zone civil date and the time boxes supply the civil H/M/S.
      const dayParts = self.zone.partsFromDate(target.dateObj);
      const time = readTimeFromInputs();
      const parts: ZoneCivilParts = {
        ...dayParts,
        hour: time ? time.hours : 0,
        minute: time ? time.minutes : 0,
        second: time ? time.seconds : 0,
        millisecond: 0,
      };

      commitZoneCivil(parts, {
        origin: "day",
        onResolved: (date) => applyDaySelection(target, date),
        onChoose: (date) => applyDaySelection(target, date),
        onCancel: () => syncTimeInputsFromDate(self.latestSelectedDateObj),
      });
      return;
    }

    const selectedDate = new Date(target.dateObj.getTime());
    applyDaySelection(target, selectedDate);
  }

  /**
   * Apply a resolved day selection: mode bookkeeping, view navigation,
   * redraw, input update, focus and change notification. Shared by the legacy
   * host-timezone click path and the zone gate's resolved/chosen callbacks.
   */
  function applyDaySelection(target: DayElement, selectedDate: Date) {
    self.latestSelectedDateObj = selectedDate;

    const selectedYM = zoneYM(selectedDate);
    const shouldChangeMonth =
      (selectedYM.month < self.currentMonth ||
        selectedYM.month > self.currentMonth + self.config.showMonths - 1) &&
      self.config.mode !== "range";

    self.selectedDateElem = target;

    if (self.config.mode === "single") self.selectedDates = [selectedDate];
    else if (self.config.mode === "multiple") {
      const selectedIndex = isDateSelected(selectedDate);

      if (selectedIndex) self.selectedDates.splice(parseInt(selectedIndex), 1);
      else self.selectedDates.push(selectedDate);
    } else if (self.config.mode === "range") {
      if (self.selectedDates.length === 2) {
        self.clear(false, false);
      }
      self.latestSelectedDateObj = selectedDate;
      self.selectedDates.push(selectedDate);

      // Range endpoints are ordered by true UTC magnitude. Without a zone
      // table the legacy same-day click order is preserved; with a zone table
      // two occurrences of the same civil wall time (fall-back overlap) must
      // still be ordered by their UTC instants.
      if (self.zone) {
        self.selectedDates.sort((a, b) => a.getTime() - b.getTime());
      } else if (compareDates(selectedDate, self.selectedDates[0], true) !== 0)
        self.selectedDates.sort((a, b) => a.getTime() - b.getTime());
    }

    if (self.zone) {
      syncTimeInputsFromDate(selectedDate);
    } else {
      setHoursFromInputs();
    }

    if (shouldChangeMonth) {
      const isNewYear = self.currentYear !== selectedYM.year;
      self.currentYear = selectedYM.year;
      self.currentMonth = selectedYM.month;

      if (isNewYear) {
        triggerEvent("onYearChange");
        buildMonthSwitch();
      }

      triggerEvent("onMonthChange");
    }

    updateNavigationCurrentMonth();
    buildDays();

    updateValue();

    // maintain focus
    if (
      !shouldChangeMonth &&
      self.config.mode !== "range" &&
      self.config.showMonths === 1
    )
      focusOnDayElem(target);
    else if (
      self.selectedDateElem !== undefined &&
      self.hourElement === undefined
    ) {
      self.selectedDateElem && self.selectedDateElem.focus();
    }

    if (self.hourElement !== undefined)
      self.hourElement !== undefined && self.hourElement.focus();

    if (self.config.closeOnSelect) {
      const single = self.config.mode === "single" && !self.config.enableTime;
      const range =
        self.config.mode === "range" &&
        self.selectedDates.length === 2 &&
        !self.config.enableTime;

      if (single || range) {
        focusAndClose();
      }
    }
    triggerChange();
  }

  const CALLBACKS: { [k in keyof Options]: Function[] } = {
    locale: [setupLocale, updateWeekdays],
    showMonths: [buildMonths, setCalendarWidth, buildWeekdays],
    minDate: [jumpToDate],
    maxDate: [jumpToDate],
    zoneTable: [setupZone, () => jumpToDate(undefined, false)],
    positionElement: [updatePositionElement],
    clickOpens: [
      () => {
        if (self.config.clickOpens === true) {
          bind(self._input, "focus", self.open);
          bind(self._input, "click", self.open);
        } else {
          self._input.removeEventListener("focus", self.open);
          self._input.removeEventListener("click", self.open);
        }
      },
    ],
  };

  function set<K extends keyof Options>(
    option: K | { [k in K]?: Options[k] },
    value?: any
  ) {
    if (option !== null && typeof option === "object") {
      Object.assign(self.config, option);
      for (const key in option) {
        if (CALLBACKS[key] !== undefined)
          (CALLBACKS[key] as Function[]).forEach((x) => x());
      }
    } else {
      self.config[option] = value;

      if (CALLBACKS[option] !== undefined)
        (CALLBACKS[option] as Function[]).forEach((x) => x());
      else if (HOOKS.indexOf(option as HookKey) > -1)
        (self.config as any)[option] = arrayify(value);
    }

    self.redraw();
    updateValue(true);
  }

  function setSelectedDate(
    inputDate: DateOption | DateOption[],
    format?: string
  ) {
    let dates: (Date | undefined)[] = [];
    if (inputDate instanceof Array)
      dates = inputDate.map((d) => self.parseDate(d, format));
    else if (inputDate instanceof Date || typeof inputDate === "number")
      dates = [self.parseDate(inputDate, format)];
    else if (typeof inputDate === "string") {
      switch (self.config.mode) {
        case "single":
        case "time":
          dates = [self.parseDate(inputDate, format)];
          break;

        case "multiple":
          dates = inputDate
            .split(self.config.conjunction)
            .map((date) => self.parseDate(date, format));
          break;

        case "range":
          dates = inputDate
            .split(self.l10n.rangeSeparator)
            .map((date) => self.parseDate(date, format));

          break;

        default:
          break;
      }
    } else
      self.config.errorHandler(
        new Error(`Invalid date supplied: ${JSON.stringify(inputDate)}`)
      );

    self.selectedDates = (self.config.allowInvalidPreload
      ? dates
      : dates.filter(
          (d) => d instanceof Date && isEnabled(d, false)
        )) as Date[];

    if (self.config.mode === "range")
      self.selectedDates.sort((a, b) => a.getTime() - b.getTime());
  }

  function setDate(
    date: DateOption | DateOption[],
    triggerChange = false,
    format = self.config.dateFormat
  ) {
    if ((date !== 0 && !date) || (date instanceof Array && date.length === 0))
      return self.clear(triggerChange);

    // Zone table: route plain civil strings through the shared resolution
    // gate (gap rejection / explicit ambiguity choice). Determined instants
    // (Date objects, numbers, Z/GMT ISO strings, custom parseDate results)
    // and arrays keep the legacy path, which itself is zone-aware in the
    // parser/formatting layer.
    if (self.zone && typeof date === "string") {
      const outcome = tryZoneStringSetDate(date, format, triggerChange);
      if (outcome === "handled") return;
    }

    setSelectedDate(date, format);

    self.latestSelectedDateObj =
      self.selectedDates[self.selectedDates.length - 1];

    self.redraw();
    jumpToDate(undefined, triggerChange);

    setHoursFromDate();
    if (self.selectedDates.length === 0) {
      self.clear(false);
    }
    updateValue(triggerChange);

    if (triggerChange) triggerEvent("onChange");
  }

  /** Split a raw input string the same way setSelectedDate does per mode. */
  function splitInputForMode(raw: string): string[] {
    switch (self.config.mode) {
      case "multiple":
        return raw.split(self.config.conjunction);
      case "range":
        return raw.split(self.l10n.rangeSeparator);
      case "single":
      case "time":
      default:
        return [raw];
    }
  }

  /**
   * Parse a text/setDate string through the shared zone path. Pieces are
   * processed in order so a range/multiple value with several ambiguous
   * endpoints presents the explicit choice for each unresolved piece before
   * any change is emitted. Returns "handled" when the zone gate took
   * ownership (including rejection and pending choice), or "fallthrough" when
   * the legacy parser should run (e.g. unparseable input).
   */
  function tryZoneStringSetDate(
    raw: string,
    format: string,
    triggerChange: boolean
  ): "handled" | "fallthrough" {
    const pieces = splitInputForMode(raw);
    if (pieces.length === 0) return "fallthrough";

    const processPiece = (
      index: number,
      dates: Date[]
    ): "handled" | "fallthrough" => {
      if (index >= pieces.length) {
        finishZoneDates(dates, triggerChange);
        return "handled";
      }

      const parsed = parseDateInput(
        { config: self.config, l10n: self.l10n },
        pieces[index],
        format
      );

      if (parsed.kind === "invalid") return "fallthrough";

      if (parsed.kind === "instant") {
        dates.push(parsed.date);
        return processPiece(index + 1, dates);
      }

      const resolution = self.zone!.resolveCivil(parsed.parts);

      if (resolution.status === "ok") {
        dates.push(resolution.date);
        return processPiece(index + 1, dates);
      }

      if (resolution.status === "gap") {
        closeZoneChooser();
        showZoneGap(resolution);
        self.config.errorHandler(
          new ZoneError(ZONE_GAP_CODE, resolution.message, resolution)
        );
        // Reject submission and preserve the previously committed value.
        restoreCommittedInputs();
        return "handled";
      }

      // Ambiguous: never default to the first candidate; continue only after
      // the user explicitly picks one.
      openZoneChooser(resolution, {
        origin: "text",
        commit: (chosen) => {
          dates.push(chosen);
          processPiece(index + 1, dates);
        },
        cancel: () => {
          // Cancel restores the previous committed value; no change event.
          restoreCommittedInputs();
        },
      });
      return "handled";
    };

    return processPiece(0, []);
  }

  /** Commit already-resolved UTC dates through the standard setDate tail. */
  function finishZoneDates(dates: Date[], triggerChange: boolean) {
    // A successful resolution dismisses any previous gap error / chooser.
    closeZoneChooser();
    clearZoneFeedback();

    self.selectedDates = (self.config.allowInvalidPreload
      ? dates
      : dates.filter(
          (d) => d instanceof Date && isEnabled(d, false)
        )) as Date[];

    if (self.config.mode === "range")
      self.selectedDates.sort((a, b) => a.getTime() - b.getTime());

    self.latestSelectedDateObj =
      self.selectedDates[self.selectedDates.length - 1];

    self.redraw();
    jumpToDate(undefined, triggerChange);

    setHoursFromDate();
    if (self.selectedDates.length === 0) {
      self.clear(false);
    }
    updateValue(triggerChange);

    if (triggerChange) triggerEvent("onChange");
  }

  function parseDateRules(arr: DateLimit[]): DateLimit<Date>[] {
    return arr
      .slice()
      .map((rule) => {
        if (
          typeof rule === "string" ||
          typeof rule === "number" ||
          rule instanceof Date
        ) {
          return self.parseDate(
            rule as Date | string | number,
            undefined,
            true
          ) as Date;
        } else if (
          rule &&
          typeof rule === "object" &&
          (rule as DateRangeLimit).from &&
          (rule as DateRangeLimit).to
        )
          return {
            from: self.parseDate(
              (rule as DateRangeLimit).from,
              undefined
            ) as Date,
            to: self.parseDate((rule as DateRangeLimit).to, undefined) as Date,
          };

        return rule;
      })
      .filter((x) => x) as DateLimit<Date>[]; // remove falsy values
  }

  function setupDates() {
    self.selectedDates = [];
    self.now = self.parseDate(self.config.now) || new Date();

    // Workaround IE11 setting placeholder as the input's value
    const preloadedDate =
      self.config.defaultDate ||
      ((self.input.nodeName === "INPUT" ||
        self.input.nodeName === "TEXTAREA") &&
      self.input.placeholder &&
      self.input.value === self.input.placeholder
        ? null
        : self.input.value);

    if (preloadedDate) setSelectedDate(preloadedDate, self.config.dateFormat);

    self._initialDate =
      self.selectedDates.length > 0
        ? self.selectedDates[0]
        : self.config.minDate &&
          self.config.minDate.getTime() > self.now.getTime()
        ? self.config.minDate
        : self.config.maxDate &&
          self.config.maxDate.getTime() < self.now.getTime()
        ? self.config.maxDate
        : self.now;

    self.currentYear = zoneYM(self._initialDate).year;
    self.currentMonth = zoneYM(self._initialDate).month;

    if (self.selectedDates.length > 0)
      self.latestSelectedDateObj = self.selectedDates[0];

    if (self.config.minTime !== undefined)
      self.config.minTime = self.parseDate(self.config.minTime, "H:i");

    if (self.config.maxTime !== undefined)
      self.config.maxTime = self.parseDate(self.config.maxTime, "H:i");

    self.minDateHasTime =
      !!self.config.minDate &&
      (() => {
        const t = zoneTimeParts(self.config.minDate as Date);
        return t.hours > 0 || t.minutes > 0 || t.seconds > 0;
      })();

    self.maxDateHasTime =
      !!self.config.maxDate &&
      (() => {
        const t = zoneTimeParts(self.config.maxDate as Date);
        return t.hours > 0 || t.minutes > 0 || t.seconds > 0;
      })();
  }

  function setupInputs() {
    self.input = getInputElem();

    /* istanbul ignore next */
    if (!self.input) {
      self.config.errorHandler(new Error("Invalid input element specified"));
      return;
    }

    // hack: store previous type to restore it after destroy()
    (self.input as any)._type = (self.input as any).type;
    (self.input as any).type = "text";

    self.input.classList.add("flatpickr-input");
    self._input = self.input;

    if (self.config.altInput) {
      // replicate self.element
      self.altInput = createElement<HTMLInputElement>(
        self.input.nodeName as "input",
        self.config.altInputClass
      );
      self._input = self.altInput;
      self.altInput.placeholder = self.input.placeholder;
      self.altInput.disabled = self.input.disabled;
      self.altInput.required = self.input.required;
      self.altInput.tabIndex = self.input.tabIndex;
      self.altInput.type = "text";
      self.input.setAttribute("type", "hidden");

      if (!self.config.static && self.input.parentNode)
        self.input.parentNode.insertBefore(
          self.altInput,
          self.input.nextSibling
        );
    }

    if (!self.config.allowInput)
      self._input.setAttribute("readonly", "readonly");

    updatePositionElement();
  }

  function updatePositionElement() {
    self._positionElement = self.config.positionElement || self._input;
  }

  function setupMobile() {
    const inputType = self.config.enableTime
      ? self.config.noCalendar
        ? "time"
        : "datetime-local"
      : "date";

    self.mobileInput = createElement<HTMLInputElement>(
      "input",
      self.input.className + " flatpickr-mobile"
    );
    self.mobileInput.tabIndex = 1;
    self.mobileInput.type = inputType;
    self.mobileInput.disabled = self.input.disabled;
    self.mobileInput.required = self.input.required;
    self.mobileInput.placeholder = self.input.placeholder;

    self.mobileFormatStr =
      inputType === "datetime-local"
        ? "Y-m-d\\TH:i:S"
        : inputType === "date"
        ? "Y-m-d"
        : "H:i:S";

    if (self.selectedDates.length > 0) {
      self.mobileInput.defaultValue = self.mobileInput.value = self.formatDate(
        self.selectedDates[0],
        self.mobileFormatStr
      );
    }

    if (self.config.minDate)
      self.mobileInput.min = self.formatDate(self.config.minDate, "Y-m-d");

    if (self.config.maxDate)
      self.mobileInput.max = self.formatDate(self.config.maxDate, "Y-m-d");

    if (self.input.getAttribute("step"))
      self.mobileInput.step = String(self.input.getAttribute("step"));

    self.input.type = "hidden";
    if (self.altInput !== undefined) self.altInput.type = "hidden";

    try {
      if (self.input.parentNode)
        self.input.parentNode.insertBefore(
          self.mobileInput,
          self.input.nextSibling
        );
    } catch {}

    bind(self.mobileInput, "change", (e: KeyboardEvent) => {
      self.setDate(
        (getEventTarget(e) as HTMLInputElement).value,
        false,
        self.mobileFormatStr
      );
      triggerEvent("onChange");
      triggerEvent("onClose");
    });
  }

  function toggle(e?: FocusEvent | MouseEvent) {
    if (self.isOpen === true) return self.close();
    self.open(e);
  }

  function triggerEvent(event: HookKey, data?: any) {
    // If the instance has been destroyed already, all hooks have been removed
    if (self.config === undefined) return;

    const hooks = self.config[event];

    if (hooks !== undefined && hooks.length > 0) {
      for (let i = 0; hooks[i] && i < hooks.length; i++)
        hooks[i](self.selectedDates, self.input.value, self, data);
    }

    if (event === "onChange") {
      self.input.dispatchEvent(createEvent("change"));

      // many front-end frameworks bind to the input event
      self.input.dispatchEvent(createEvent("input"));
    }
  }

  function createEvent(name: string): Event {
    const e = document.createEvent("Event");
    e.initEvent(name, true, true);
    return e;
  }

  function isDateSelected(date: Date) {
    for (let i = 0; i < self.selectedDates.length; i++) {
      const selectedDate = self.selectedDates[i];
      if (
        selectedDate instanceof Date &&
        compareCalendarDates(selectedDate, date) === 0
      )
        return "" + i;
    }

    return false;
  }

  function isDateInRange(date: Date) {
    if (self.config.mode !== "range" || self.selectedDates.length < 2)
      return false;
    return (
      compareCalendarDates(date, self.selectedDates[0]) >= 0 &&
      compareCalendarDates(date, self.selectedDates[1]) <= 0
    );
  }

  function updateNavigationCurrentMonth() {
    if (self.config.noCalendar || self.isMobile || !self.monthNav) return;

    self.yearElements.forEach((yearElement, i) => {
      const d = new Date(self.currentYear, self.currentMonth, 1);
      d.setMonth(self.currentMonth + i);

      if (
        self.config.showMonths > 1 ||
        self.config.monthSelectorType === "static"
      ) {
        self.monthElements[i].textContent =
          monthToStr(
            d.getMonth(),
            self.config.shorthandCurrentMonth,
            self.l10n
          ) + " ";
      } else {
        self.monthsDropdownContainer.value = d.getMonth().toString();
      }

      yearElement.value = d.getFullYear().toString();
    });

    const minYM = self.config.minDate ? zoneYM(self.config.minDate) : undefined;
    const maxYM = self.config.maxDate ? zoneYM(self.config.maxDate) : undefined;

    self._hidePrevMonthArrow =
      minYM !== undefined &&
      (self.currentYear === minYM.year
        ? self.currentMonth <= minYM.month
        : self.currentYear < minYM.year);

    self._hideNextMonthArrow =
      maxYM !== undefined &&
      (self.currentYear === maxYM.year
        ? self.currentMonth + 1 > maxYM.month
        : self.currentYear > maxYM.year);
  }

  function getDateStr(specificFormat?: string) {
    const format =
      specificFormat ||
      (self.config.altInput ? self.config.altFormat : self.config.dateFormat);

    return self.selectedDates
      .map((dObj) => self.formatDate(dObj, format))
      .filter(
        (d, i, arr) =>
          self.config.mode !== "range" ||
          self.config.enableTime ||
          arr.indexOf(d) === i
      )
      .join(
        self.config.mode !== "range"
          ? self.config.conjunction
          : self.l10n.rangeSeparator
      );
  }

  /**
   * Updates the values of inputs associated with the calendar
   */
  function updateValue(triggerChange = true) {
    if (self.mobileInput !== undefined && self.mobileFormatStr) {
      self.mobileInput.value =
        self.latestSelectedDateObj !== undefined
          ? self.formatDate(self.latestSelectedDateObj, self.mobileFormatStr)
          : "";
    }

    self.input.value = getDateStr(self.config.dateFormat);

    if (self.altInput !== undefined) {
      self.altInput.value = getDateStr(self.config.altFormat);
    }

    if (triggerChange !== false) triggerEvent("onValueUpdate");
  }

  function onMonthNavClick(e: MouseEvent) {
    const eventTarget = getEventTarget(e);
    const isPrevMonth = self.prevMonthNav.contains(eventTarget as Node);
    const isNextMonth = self.nextMonthNav.contains(eventTarget as Node);

    if (isPrevMonth || isNextMonth) {
      changeMonth(isPrevMonth ? -1 : 1);
    } else if (
      self.yearElements.indexOf(eventTarget as HTMLInputElement) >= 0
    ) {
      (eventTarget as HTMLInputElement).select();
    } else if ((eventTarget as Element).classList.contains("arrowUp")) {
      self.changeYear(self.currentYear + 1);
    } else if ((eventTarget as Element).classList.contains("arrowDown")) {
      self.changeYear(self.currentYear - 1);
    }
  }

  function timeWrapper(
    e: MouseEvent | KeyboardEvent | FocusEvent | IncrementEvent
  ): void {
    e.preventDefault();

    const isKeyDown = e.type === "keydown",
      eventTarget = getEventTarget(e),
      input = eventTarget as HTMLInputElement;

    if (self.amPM !== undefined && eventTarget === self.amPM) {
      self.amPM.textContent =
        self.l10n.amPM[int(self.amPM.textContent === self.l10n.amPM[0])];
    }

    const min = parseFloat(input.getAttribute("min") as string),
      max = parseFloat(input.getAttribute("max") as string),
      step = parseFloat(input.getAttribute("step") as string),
      curValue = parseInt(input.value, 10),
      delta =
        (e as IncrementEvent).delta ||
        (isKeyDown ? ((e as KeyboardEvent).which === 38 ? 1 : -1) : 0);

    let newValue = curValue + step * delta;

    if (typeof input.value !== "undefined" && input.value.length === 2) {
      const isHourElem = input === self.hourElement,
        isMinuteElem = input === self.minuteElement;

      if (newValue < min) {
        newValue =
          max +
          newValue +
          int(!isHourElem) +
          (int(isHourElem) && int(!self.amPM));

        if (isMinuteElem) incrementNumInput(undefined, -1, self.hourElement);
      } else if (newValue > max) {
        newValue =
          input === self.hourElement ? newValue - max - int(!self.amPM) : min;

        if (isMinuteElem) incrementNumInput(undefined, 1, self.hourElement);
      }

      if (
        self.amPM &&
        isHourElem &&
        (step === 1
          ? newValue + curValue === 23
          : Math.abs(newValue - curValue) > step)
      ) {
        self.amPM.textContent =
          self.l10n.amPM[int(self.amPM.textContent === self.l10n.amPM[0])];
      }

      input.value = pad(newValue);
    }
  }

  init();
  return self;
}

/* istanbul ignore next */
function _flatpickr(
  nodeList: ArrayLike<Node>,
  config?: Options
): Instance | Instance[] {
  // static list
  const nodes = Array.prototype.slice
    .call(nodeList)
    .filter((x) => x instanceof HTMLElement) as HTMLElement[];

  const instances: Instance[] = [];
  for (let i = 0; i < nodes.length; i++) {
    const node = nodes[i];
    try {
      if (node.getAttribute("data-fp-omit") !== null) continue;

      if (node._flatpickr !== undefined) {
        node._flatpickr.destroy();
        node._flatpickr = undefined;
      }

      node._flatpickr = FlatpickrInstance(node, config || {});
      instances.push(node._flatpickr);
    } catch (e) {
      console.error(e);
    }
  }

  return instances.length === 1 ? instances[0] : instances;
}

/* istanbul ignore next */
if (
  typeof HTMLElement !== "undefined" &&
  typeof HTMLCollection !== "undefined" &&
  typeof NodeList !== "undefined"
) {
  // browser env
  HTMLCollection.prototype.flatpickr = NodeList.prototype.flatpickr = function (
    config?: Options
  ) {
    return _flatpickr(this, config);
  };

  HTMLElement.prototype.flatpickr = function (config?: Options) {
    return _flatpickr([this], config) as Instance;
  };
}

/* istanbul ignore next */
var flatpickr = function (
  selector: ArrayLike<Node> | Node | string,
  config?: Options
) {
  if (typeof selector === "string") {
    return _flatpickr(window.document.querySelectorAll(selector), config);
  } else if (selector instanceof Node) {
    return _flatpickr([selector], config);
  } else {
    return _flatpickr(selector, config);
  }
} as FlatpickrFn;

/* istanbul ignore next */
flatpickr.defaultConfig = {};

flatpickr.l10ns = {
  en: { ...English },
  default: { ...English },
};

flatpickr.localize = (l10n: CustomLocale) => {
  flatpickr.l10ns.default = {
    ...flatpickr.l10ns.default,
    ...l10n,
  };
};
flatpickr.setDefaults = (config: Options) => {
  flatpickr.defaultConfig = {
    ...flatpickr.defaultConfig,
    ...(config as ParsedOptions),
  };
};

flatpickr.parseDate = createDateParser({});
flatpickr.formatDate = createDateFormatter({});
flatpickr.compareDates = compareDates;

/* istanbul ignore next */
if (typeof jQuery !== "undefined" && typeof jQuery.fn !== "undefined") {
  (jQuery.fn as any).flatpickr = function (config: Options) {
    return _flatpickr(this, config);
  };
}

Date.prototype.fp_incr = function (days: number | string) {
  return new Date(
    this.getFullYear(),
    this.getMonth(),
    this.getDate() + (typeof days === "string" ? parseInt(days, 10) : days)
  );
};

if (typeof window !== "undefined") {
  window.flatpickr = flatpickr;
}

export type {
  ZoneTable,
  ZoneTransition,
  ZoneCivilParts,
  ZoneCandidate,
  ZoneResolution,
  ZoneGapResolution,
  ZoneAmbiguousResolution,
} from "./utils/zone";

export default flatpickr;
