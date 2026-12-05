/**
 * displayCalendar adapter layer
 * ----------------------------
 * flatpickr stores every selected date, limit and rule as a local Gregorian
 * civil day (a `Date` built from `new Date(year, month, day)`). The display
 * calendar adapters only translate between that absolute Gregorian day and the
 * calendar the user is looking at.
 *
 * Hard rules enforced here:
 *  - Conversion to/from the Hebrew calendar is performed with the runtime's
 *    native `Intl` APIs (`Intl.DateTimeFormat(..., { calendar: "hebrew" })`).
 *    No calendar library and no network service is used.
 *  - Display year/month numbers are NEVER passed to the `Date` constructor.
 *    `toGregorian()` resolves the display month to an Intl-verified Gregorian
 *    month start and then adds the day offset.
 *  - User-typed display dates are validated strictly (real month lengths and
 *    leap-year month counts); invalid dates are rejected instead of relying on
 *    `Date` overflow normalisation (e.g. `5787-13-40` never becomes another
 *    day).
 *
 * Month indexing convention (both adapters):
 *  `DisplayDateParts.month` is a ZERO-BASED ordinal in the calendar's canonical
 *  month order, i.e. the order the panels are navigated in. For Hebrew that is
 *  the Tishri-first civil year used by Intl/CLDR:
 *    0 Tishri, 1 Heshvan, 2 Kislev, 3 Tevet, 4 Shevat,
 *    5 Adar I, 6 Adar II        (leap years only; a common year has a single
 *                                Adar at index 5),
 *    7 Nisan, 8 Iyar, 9 Sivan, 10 Tammuz, 11 Av, 12 Elul.
 *  The numeric month identifier accepted by manual input is the same sequence
 *  but ONE-BASED (`m = parts.month + 1`), so Adar II is `7` in a leap year.
 */

export type DisplayCalendarId = "gregorian" | "hebrew";

/** A civil date expressed in the display calendar. All fields are integers. */
export interface DisplayDateParts {
  /** Calendar-native year (Gregorian `2026`, Hebrew `5787`). */
  year: number;
  /** Zero-based month ordinal in canonical navigation order (see above). */
  month: number;
  /** One-based day of the month. */
  day: number;
}

/** Resolved metadata for one display-calendar month. */
export interface CalendarMonthInfo {
  /** Display-calendar year. */
  year: number;
  /** Zero-based month ordinal. */
  month: number;
  /** Number of civil days in this month (29 or 30 for Hebrew). */
  daysInMonth: number;
  /**
   * Local Gregorian midnight (`new Date(gY, gM, gD)`) of display month day 1.
   * This is the absolute anchor all day cells are built from.
   */
  firstDay: Date;
  /** `firstDay.getDay()`: 0 = Sunday … 6 = Saturday (grid weekday offset). */
  firstWeekday: number;
  /** Long month name sourced from Intl (e.g. "Kislev", "Adar II"). */
  nameLong: string;
  /** Short month name sourced from Intl / canonical table. */
  nameShort: string;
  /** Month name in the calendar's native script/locale (e.g. "כסלו"). */
  nameNative: string;
}

/**
 * A calendar adapter maps absolute local Gregorian days to display dates and
 * back. Implementations must be deterministic and must not mutate the `Date`
 * arguments they receive.
 */
export interface DisplayCalendarAdapter {
  /** Stable identifier used by the `displayCalendar` option. */
  readonly id: DisplayCalendarId | string;
  /** Human-readable English label, e.g. "Gregorian" / "Hebrew". */
  readonly label: string;
  /** Localized/native label, e.g. "לוח עברי". */
  readonly nativeLabel: string;

  /** Whether the display year has 13 months (Hebrew leap year) / Feb 29. */
  isLeapYear(year: number): boolean;
  /** Number of months in the display year (12, or 13 for Hebrew leap). */
  monthsInYear(year: number): number;
  /** Days in the zero-based `month` of `year`. */
  daysInMonth(year: number, month: number): number;
  /** Full month metadata, including the absolute Gregorian anchor. */
  monthInfo(year: number, month: number): CalendarMonthInfo;
  /** Ordered month names for `year` (length 12 or 13 for Hebrew). */
  monthNames(year: number, shorthand?: boolean): string[];

  /** Absolute local Gregorian day -> display calendar parts. */
  fromGregorian(date: Date): DisplayDateParts;
  /**
   * Display parts -> absolute local Gregorian midnight Date.
   * Throws `RangeError` when the parts are not a real date in this calendar.
   */
  toGregorian(parts: DisplayDateParts): Date;
  /** Strict calendar validity (integer ranges + real month/year lengths). */
  isValid(parts: DisplayDateParts): boolean;

  /**
   * Move by `delta` canonical months, crossing year boundaries with the real
   * month count (12 or 13). The day is clamped to the target month length.
   */
  addMonths(parts: DisplayDateParts, delta: number): DisplayDateParts;
  /** Move an absolute Gregorian day by `days` civil days. */
  addDays(date: Date, days: number): Date;

  /** Format display parts with the flatpickr-style tokens used by the UI. */
  formatParts(parts: DisplayDateParts, pattern: string): string;
  /**
   * Strictly parse manual numeric input (`YYYY-M-D` with `-`, `/` or `.`
   * separators and optional padding). Returns `undefined` for anything that is
   * not a real date in this calendar (no overflow normalisation).
   */
  parseNumericText(text: string): DisplayDateParts | undefined;
}

const pad2 = (n: number): string => `0${n}`.slice(-2);
const pad4 = (n: number): string => {
  const s = String(Math.trunc(n));
  return s.length >= 4 ? s : `0000${s}`.slice(-4);
};

const EN_WEEKDAYS_SHORT = ["Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"];
const EN_WEEKDAYS_LONG = [
  "Sunday",
  "Monday",
  "Tuesday",
  "Wednesday",
  "Thursday",
  "Friday",
  "Saturday",
];
const GREGORIAN_MONTHS_LONG = [
  "January",
  "February",
  "March",
  "April",
  "May",
  "June",
  "July",
  "August",
  "September",
  "October",
  "November",
  "December",
];
const GREGORIAN_MONTHS_SHORT = [
  "Jan",
  "Feb",
  "Mar",
  "Apr",
  "May",
  "Jun",
  "Jul",
  "Aug",
  "Sep",
  "Oct",
  "Nov",
  "Dec",
];

function isIntegerInRange(value: unknown, min: number, max: number): value is number {
  return (
    typeof value === "number" &&
    Number.isInteger(value) &&
    value >= min &&
    value <= max
  );
}

/* -------------------------------------------------------------------------- */
/* Gregorian adapter                                                          */
/* -------------------------------------------------------------------------- */

class GregorianCalendarAdapter implements DisplayCalendarAdapter {
  readonly id = "gregorian" as const;
  readonly label = "Gregorian";
  readonly nativeLabel = "Gregorian";

  isLeapYear(year: number): boolean {
    return (year % 4 === 0 && year % 100 !== 0) || year % 400 === 0;
  }

  monthsInYear(): number {
    return 12;
  }

  daysInMonth(year: number, month: number): number {
    if (!isIntegerInRange(month, 0, 11)) throw new RangeError(`Invalid Gregorian month: ${month}`);
    if (month === 1) return this.isLeapYear(year) ? 29 : 28;
    return [31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31][month];
  }

  monthInfo(year: number, month: number): CalendarMonthInfo {
    const daysInMonth = this.daysInMonth(year, month);
    const firstDay = new Date(year, month, 1);
    return {
      year,
      month,
      daysInMonth,
      firstDay,
      firstWeekday: firstDay.getDay(),
      nameLong: GREGORIAN_MONTHS_LONG[month],
      nameShort: GREGORIAN_MONTHS_SHORT[month],
      nameNative: GREGORIAN_MONTHS_LONG[month],
    };
  }

  monthNames(_year: number, shorthand = false): string[] {
    return shorthand ? GREGORIAN_MONTHS_SHORT.slice() : GREGORIAN_MONTHS_LONG.slice();
  }

  fromGregorian(date: Date): DisplayDateParts {
    return {
      year: date.getFullYear(),
      month: date.getMonth(),
      day: date.getDate(),
    };
  }

  isValid(parts: DisplayDateParts): boolean {
    if (!parts || typeof parts !== "object") return false;
    if (!Number.isInteger(parts.year) || parts.year < 1 || parts.year > 9999) return false;
    if (!isIntegerInRange(parts.month, 0, 11)) return false;
    if (!isIntegerInRange(parts.day, 1, this.daysInMonth(parts.year, parts.month)))
      return false;
    return true;
  }

  toGregorian(parts: DisplayDateParts): Date {
    if (!this.isValid(parts))
      throw new RangeError(
        `Invalid Gregorian date: ${parts?.year}-${(parts?.month ?? -1) + 1}-${parts?.day}`
      );
    // Validated above, so the constructor cannot overflow into another day.
    return new Date(parts.year, parts.month, parts.day);
  }

  addMonths(parts: DisplayDateParts, delta: number): DisplayDateParts {
    const total = parts.year * 12 + parts.month + Math.trunc(delta);
    const year = Math.floor(total / 12);
    const month = ((total % 12) + 12) % 12;
    const day = Math.min(parts.day, this.daysInMonth(year, month));
    return { year, month, day };
  }

  addDays(date: Date, days: number): Date {
    return new Date(
      date.getFullYear(),
      date.getMonth(),
      date.getDate() + Math.trunc(days)
    );
  }

  formatParts(parts: DisplayDateParts, pattern: string): string {
    const absolute = this.toGregorian(parts);
    return formatWithTokens(parts, pattern, absolute, null);
  }

  parseNumericText(text: string): DisplayDateParts | undefined {
    return parseNumericYmd(text, (year, oneBasedMonth, day) => {
      const parts: DisplayDateParts = { year, month: oneBasedMonth - 1, day };
      return this.isValid(parts) ? parts : undefined;
    });
  }
}

/* -------------------------------------------------------------------------- */
/* Hebrew adapter (native Intl)                                               */
/* -------------------------------------------------------------------------- */

/**
 * CLDR/ICU Hebrew month names in the `en-US` locale are stable across Node
 * and modern browsers and distinguish Adar I / Adar II in leap years.
 */
const hebrewMonthFormatterEn =
  typeof Intl !== "undefined"
    ? new Intl.DateTimeFormat("en-US-u-ca-hebrew", {
        year: "numeric",
        month: "long",
        day: "numeric",
      })
    : undefined;

const hebrewMonthFormatterHe =
  typeof Intl !== "undefined"
    ? new Intl.DateTimeFormat("he-IL-u-ca-hebrew", {
        year: "numeric",
        month: "long",
        day: "numeric",
      })
    : undefined;

interface IntlHebrewReading {
  year: number;
  monthName: string;
  monthNameNative: string;
  day: number;
}

function readIntlHebrew(date: Date): IntlHebrewReading {
  if (!hebrewMonthFormatterEn || !hebrewMonthFormatterHe)
    throw new Error("Hebrew display calendar requires the native Intl API");

  let year = NaN;
  let monthName = "";
  let day = NaN;
  for (const part of hebrewMonthFormatterEn.formatToParts(date)) {
    if (part.type === "year")
      year = parseInt(part.value.replace(/[^\d-]/g, ""), 10);
    else if (part.type === "month") monthName = part.value.trim();
    else if (part.type === "day")
      day = parseInt(part.value.replace(/\D/g, ""), 10);
  }

  let monthNameNative = "";
  for (const part of hebrewMonthFormatterHe.formatToParts(date)) {
    if (part.type === "month") {
      monthNameNative = part.value.trim();
      break;
    }
  }

  return { year, monthName, monthNameNative, day };
}

function isTishriName(name: string): boolean {
  return /^tishr/i.test(name.trim());
}

/** Canonical short name for an Intl Hebrew month name. */
function shortHebrewMonthName(longName: string): string {
  const n = longName.trim();
  const map: Record<string, string> = {
    Tishri: "Tishri",
    Tishrei: "Tishri",
    Heshvan: "Heshvan",
    Cheshvan: "Heshvan",
    Heshvan: "Heshvan",
    Kislev: "Kislev",
    Kisleu: "Kislev",
    Tevet: "Tevet",
    Tebet: "Tevet",
    Shevat: "Shevat",
    Shvat: "Shevat",
    "Adar I": "Adar I",
    "Adar II": "Adar II",
    Adar: "Adar",
    Adar1: "Adar I",
    Adar2: "Adar II",
    Nisan: "Nisan",
    Nissan: "Nisan",
    Iyar: "Iyar",
    Iyyar: "Iyar",
    Sivan: "Sivan",
    Tammuz: "Tammuz",
    Tamuz: "Tammuz",
    Av: "Av",
    Elul: "Elul",
  };
  if (map[n]) return map[n];
  // Tolerate trailing numerals / spacing variants from ICU.
  const key = n.replace(/\s+/g, " ");
  return map[key] || n;
}

interface HebrewMonthEntry extends CalendarMonthInfo {
  /** Exact Intl `month` part string used as the identity inside a year. */
  intlName: string;
}

/**
 * Builds the ordered month list for one Hebrew year entirely from Intl:
 *  1. Locate Tishri 1 by scanning the Gregorian window Sep 1 – Oct 15 of
 *     Gregorian year `hebrewYear - 3761` (Tishri 1 always falls Sep 5–Oct 5).
 *  2. Walk forward day by day, grouping Intl readings by (Hebrew year, month
 *     name). The first-appearance order is the real canonical order, so
 *     Adar I is always immediately followed by Adar II in leap years.
 * The result is cached per Hebrew year.
 */
const hebrewYearCache = new Map<number, HebrewMonthEntry[]>();

function buildHebrewYear(hebrewYear: number): HebrewMonthEntry[] {
  const cached = hebrewYearCache.get(hebrewYear);
  if (cached) return cached;

  const gregorianYearForTishri = hebrewYear - 3761;

  let tishriFirst: Date | undefined;
  for (let month = 8; month <= 9 && !tishriFirst; month++) {
    const lastDay = month === 8 ? 30 : 15; // September: 30; October scan to 15
    for (let day = 1; day <= lastDay; day++) {
      const candidate = new Date(gregorianYearForTishri, month, day);
      const reading = readIntlHebrew(candidate);
      if (
        reading.year === hebrewYear &&
        reading.day === 1 &&
        isTishriName(reading.monthName)
      ) {
        tishriFirst = new Date(
          candidate.getFullYear(),
          candidate.getMonth(),
          candidate.getDate()
        );
        break;
      }
    }
  }

  if (!tishriFirst)
    throw new Error(
      `Hebrew calendar adapter: Intl could not resolve Tishri 1 for Hebrew year ${hebrewYear}`
    );

  const months: HebrewMonthEntry[] = [];
  let cursor = new Date(
    tishriFirst.getFullYear(),
    tishriFirst.getMonth(),
    tishriFirst.getDate()
  );

  for (let index = 0; index < 13; index++) {
    const startReading = readIntlHebrew(cursor);
    const intlName = startReading.monthName;
    const nameNative = startReading.monthNameNative;

    // Count the days of this month by walking until Intl reports a different
    // (year, month) group.
    let daysInMonth = 0;
    const probe = new Date(cursor.getTime());
    for (;;) {
      const reading = readIntlHebrew(probe);
      if (reading.year !== hebrewYear || reading.monthName !== intlName) break;
      daysInMonth++;
      probe.setDate(probe.getDate() + 1);
    }

    const firstDay = new Date(
      cursor.getFullYear(),
      cursor.getMonth(),
      cursor.getDate()
    );

    months.push({
      year: hebrewYear,
      month: index,
      daysInMonth,
      firstDay,
      firstWeekday: firstDay.getDay(),
      nameLong: shortHebrewMonthName(intlName),
      nameShort: shortHebrewMonthName(intlName),
      nameNative,
      intlName,
    });

    // `probe` is now the first Gregorian day of the next Hebrew month.
    cursor = new Date(probe.getFullYear(), probe.getMonth(), probe.getDate());

    // Defensive stop once Intl has crossed into the next Hebrew year.
    if (months.length >= 12 && readIntlHebrew(cursor).year !== hebrewYear) break;
  }

  hebrewYearCache.set(hebrewYear, months);
  return months;
}

class HebrewCalendarAdapter implements DisplayCalendarAdapter {
  readonly id = "hebrew" as const;
  readonly label = "Hebrew";
  readonly nativeLabel = "לוח שנה עברי";

  isLeapYear(year: number): boolean {
    return this.monthsInYear(year) === 13;
  }

  monthsInYear(year: number): number {
    return buildHebrewYear(year).length;
  }

  daysInMonth(year: number, month: number): number {
    const entry = buildHebrewYear(year)[month];
    if (!entry)
      throw new RangeError(`Invalid Hebrew month ordinal ${month} in year ${year}`);
    return entry.daysInMonth;
  }

  monthInfo(year: number, month: number): CalendarMonthInfo {
    const entry = buildHebrewYear(year)[month];
    if (!entry)
      throw new RangeError(`Invalid Hebrew month ordinal ${month} in year ${year}`);
    return { ...entry };
  }

  monthNames(year: number, shorthand = false): string[] {
    return buildHebrewYear(year).map((m) =>
      shorthand ? m.nameShort : m.nameLong
    );
  }

  fromGregorian(date: Date): DisplayDateParts {
    const reading = readIntlHebrew(date);
    const yearMonths = buildHebrewYear(reading.year);
    let month = yearMonths.findIndex((m) => m.intlName === reading.monthName);
    if (month === -1) {
      // Tolerate ICU name variants by canonicalised comparison.
      const wanted = shortHebrewMonthName(reading.monthName);
      month = yearMonths.findIndex((m) => m.nameLong === wanted);
    }
    if (month === -1 || !Number.isInteger(reading.day))
      throw new Error(
        `Hebrew calendar adapter: cannot map ${date.toISOString()} to a Hebrew date`
      );
    return { year: reading.year, month, day: reading.day };
  }

  isValid(parts: DisplayDateParts): boolean {
    if (!parts || typeof parts !== "object") return false;
    if (!Number.isInteger(parts.year) || parts.year < 1 || parts.year > 9999)
      return false;
    let months: HebrewMonthEntry[];
    try {
      months = buildHebrewYear(parts.year);
    } catch {
      return false;
    }
    if (!isIntegerInRange(parts.month, 0, months.length - 1)) return false;
    if (!isIntegerInRange(parts.day, 1, months[parts.month].daysInMonth))
      return false;
    return true;
  }

  toGregorian(parts: DisplayDateParts): Date {
    if (!this.isValid(parts))
      throw new RangeError(
        `Invalid Hebrew date: ${parts?.year}-${(parts?.month ?? -1) + 1}-${parts?.day}`
      );
    const info = this.monthInfo(parts.year, parts.month);
    // Anchor is an Intl-resolved Gregorian month start; add the day offset in
    // absolute Gregorian arithmetic. Hebrew numbers never reach Date().
    return new Date(
      info.firstDay.getFullYear(),
      info.firstDay.getMonth(),
      info.firstDay.getDate() + parts.day - 1
    );
  }

  addMonths(parts: DisplayDateParts, delta: number): DisplayDateParts {
    let year = parts.year;
    let month = parts.month;
    const steps = Math.abs(Math.trunc(delta));
    const direction = delta < 0 ? -1 : 1;

    for (let i = 0; i < steps; i++) {
      month += direction;
      const count = this.monthsInYear(year);
      if (month < 0) {
        year -= 1;
        month = this.monthsInYear(year) - 1;
      } else if (month >= count) {
        year += 1;
        month = 0;
      }
    }

    const info = this.monthInfo(year, month);
    return { year, month, day: Math.min(parts.day, info.daysInMonth) };
  }

  addDays(date: Date, days: number): Date {
    return new Date(
      date.getFullYear(),
      date.getMonth(),
      date.getDate() + Math.trunc(days)
    );
  }

  formatParts(parts: DisplayDateParts, pattern: string): string {
    const absolute = this.toGregorian(parts);
    return formatWithTokens(parts, pattern, absolute, this);
  }

  parseNumericText(text: string): DisplayDateParts | undefined {
    return parseNumericYmd(text, (year, oneBasedMonth, day) => {
      const parts: DisplayDateParts = { year, month: oneBasedMonth - 1, day };
      return this.isValid(parts) ? parts : undefined;
    });
  }
}

/* -------------------------------------------------------------------------- */
/* Shared numeric parsing / token formatting                                  */
/* -------------------------------------------------------------------------- */

const NUMERIC_YMD = /^\s*(\d{1,5})\s*[-/.]\s*(\d{1,2})\s*[-/.]\s*(\d{1,2})\s*$/;

function parseNumericYmd(
  text: string,
  build: (year: number, oneBasedMonth: number, day: number) => DisplayDateParts | undefined
): DisplayDateParts | undefined {
  if (typeof text !== "string") return undefined;
  const match = NUMERIC_YMD.exec(text);
  if (!match) return undefined;
  const year = parseInt(match[1], 10);
  const monthOneBased = parseInt(match[2], 10);
  const day = parseInt(match[3], 10);
  if (!Number.isInteger(year) || !Number.isInteger(monthOneBased) || !Number.isInteger(day))
    return undefined;
  return build(year, monthOneBased, day);
}

/**
 * Flatpickr-compatible token formatter driven by display parts. Calendar
 * tokens read the adapter parts; time/weekday tokens read the absolute Date
 * (time is always Gregorian civil time and unaffected by the display calendar).
 */
function formatWithTokens(
  parts: DisplayDateParts,
  pattern: string,
  absolute: Date,
  adapter: DisplayCalendarAdapter | null
): string {
  const monthNamesLong = adapter
    ? adapter.monthNames(parts.year, false)
    : GREGORIAN_MONTHS_LONG;
  const monthNamesShort = adapter
    ? adapter.monthNames(parts.year, true)
    : GREGORIAN_MONTHS_SHORT;

  const amPmText = absolute.getHours() >= 12 ? "PM" : "AM";

  const tokenValue = (token: string): string | number => {
    switch (token) {
      case "Y":
        return pad4(parts.year);
      case "y":
        return String(parts.year).slice(-2);
      case "F":
        return monthNamesLong[parts.month] ?? parts.month + 1;
      case "M":
        return monthNamesShort[parts.month] ?? parts.month + 1;
      case "m":
        return pad2(parts.month + 1);
      case "n":
        return parts.month + 1;
      case "d":
        return pad2(parts.day);
      case "j":
        return parts.day;
      case "D":
        return EN_WEEKDAYS_SHORT[absolute.getDay()];
      case "l":
        return EN_WEEKDAYS_LONG[absolute.getDay()];
      case "w":
        return absolute.getDay();
      case "H":
        return pad2(absolute.getHours());
      case "G":
        return absolute.getHours();
      case "h":
        return absolute.getHours() % 12 ? absolute.getHours() % 12 : 12;
      case "g":
        return absolute.getHours() % 12 ? absolute.getHours() % 12 : 12;
      case "i":
        return pad2(absolute.getMinutes());
      case "s":
        return pad2(absolute.getSeconds());
      case "S":
        return pad2(absolute.getSeconds());
      case "K":
        return amPmText;
      case "U":
        return Math.floor(absolute.getTime() / 1000);
      case "u":
        return absolute.getTime();
      case "Z":
        return absolute.toISOString();
      default:
        return token;
    }
  };

  let out = "";
  for (let i = 0; i < pattern.length; i++) {
    const ch = pattern[i];
    if (ch === "\\") {
      // Escaped character: emit the next char literally (drop the backslash).
      if (i + 1 < pattern.length) {
        out += pattern[i + 1];
        i++;
      }
      continue;
    }
    if ("Y y F M m n d j D l w H G h g i s S K U u Z".includes(ch)) {
      out += String(tokenValue(ch));
    } else {
      out += ch;
    }
  }
  return out;
}

/* -------------------------------------------------------------------------- */
/* Registry / resolution                                                       */
/* -------------------------------------------------------------------------- */

export const gregorianCalendar: DisplayCalendarAdapter = new GregorianCalendarAdapter();
export const hebrewCalendar: DisplayCalendarAdapter = new HebrewCalendarAdapter();

export const displayCalendars: Record<DisplayCalendarId, DisplayCalendarAdapter> = {
  gregorian: gregorianCalendar,
  hebrew: hebrewCalendar,
};

/**
 * Resolves the `displayCalendar` option value to a concrete adapter.
 * Strings map to the built-in adapters; an object implementing
 * `DisplayCalendarAdapter` is used as-is (the explicit extension point).
 * Anything unknown falls back to Gregorian.
 */
export function resolveDisplayCalendar(
  value: DisplayCalendarId | string | DisplayCalendarAdapter | undefined | null
): DisplayCalendarAdapter {
  if (value && typeof value === "object") {
    const candidate = value as DisplayCalendarAdapter;
    if (typeof candidate.fromGregorian === "function" && typeof candidate.toGregorian === "function")
      return candidate;
  }
  if (value === "hebrew") return hebrewCalendar;
  return gregorianCalendar;
}

/** Type guard for the built-in calendar ids. */
export function isDisplayCalendarId(value: unknown): value is DisplayCalendarId {
  return value === "gregorian" || value === "hebrew";
}

/**
 * Formats an absolute Gregorian Date using the given display adapter and a
 * flatpickr-style format string. This is the display-side counterpart of
 * `createDateFormatter`; the submit input always keeps the Gregorian formatter.
 */
export function formatDisplayDate(
  adapter: DisplayCalendarAdapter,
  date: Date,
  pattern: string
): string {
  return adapter.formatParts(adapter.fromGregorian(date), pattern);
}
