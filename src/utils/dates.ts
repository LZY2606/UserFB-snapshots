import { Locale } from "../types/locale";
import {
  tokenRegex,
  RevFormatFn,
  token,
  revFormat,
  formats,
} from "./formatting";
import { defaults, ParsedOptions } from "../types/options";
import { english } from "../l10n/default";
import {
  ZoneCivilParts,
  ZoneClock,
  ZoneResolution,
  ZoneError,
  ZONE_GAP_CODE,
  ZONE_AMBIGUOUS_CODE,
  createZoneClock,
  resolveCivilParts,
  weekNumberFromCivil,
} from "./zone";

export interface FormatterArgs {
  config?: ParsedOptions;
  l10n?: Locale;
  isMobile?: boolean;
}

/**
 * A minimal Date-shaped view whose local component getters report the zone's
 * civil wall time instead of the host timezone. `getTime()`/`toISOString()`
 * still report the true UTC instant, so epoch/ISO tokens stay correct.
 */
interface ZoneDateView {
  getTime: () => number;
  toISOString: () => string;
  getFullYear: () => number;
  getMonth: () => number;
  getDate: () => number;
  getDay: () => number;
  getHours: () => number;
  getMinutes: () => number;
  getSeconds: () => number;
  getMilliseconds: () => number;
}

function createZoneDateView(dateObj: Date, clock: ZoneClock): ZoneDateView {
  const parts = clock.partsFromDate(dateObj);
  return {
    getTime: () => dateObj.getTime(),
    toISOString: () => dateObj.toISOString(),
    getFullYear: () => parts.year,
    getMonth: () => parts.month,
    getDate: () => parts.day,
    getDay: () => parts.weekday,
    getHours: () => parts.hour,
    getMinutes: () => parts.minute,
    getSeconds: () => parts.second,
    getMilliseconds: () => parts.millisecond,
  };
}

/** ISO-week number is provided by the zone module (host TZ independent). */

export const createDateFormatter = ({
  config = defaults,
  l10n = english,
  isMobile = false,
}: FormatterArgs) => (
  dateObj: Date,
  frmt: string,
  overrideLocale?: Locale
): string => {
  const locale = overrideLocale || l10n;

  if (config.formatDate !== undefined && !isMobile) {
    return config.formatDate(dateObj, frmt, locale);
  }

  const zoneClock = config.zoneTable
    ? createZoneClock(config.zoneTable)
    : undefined;

  // Route the W (week number) token through zone civil math when a table is
  // active; every other token reads components from the zone view below.
  const formatConfig: ParsedOptions = zoneClock
    ? ({
        ...config,
        getWeek: (givenDate: Date) =>
          weekNumberFromCivil(zoneClock.partsFromUtc(givenDate.getTime())),
      } as ParsedOptions)
    : config;

  const displayDate: Date = zoneClock
    ? ((createZoneDateView(dateObj, zoneClock) as unknown) as Date)
    : dateObj;

  return frmt
    .split("")
    .map((c, i, arr) =>
      formats[c as token] && arr[i - 1] !== "\\"
        ? formats[c as token](displayDate, locale, formatConfig)
        : c !== "\\"
        ? c
        : ""
    )
    .join("");
};

/**
 * Extract the civil wall components encoded by a format-driven date string.
 *
 * The legacy reverse-format pipeline mutates a scratch Date through local
 * setters; reading the same local components back yields exactly the parsed
 * wall-clock values regardless of the host timezone (setters/getters are
 * symmetric). The scratch Date's own `getTime()` is never used as truth when a
 * zone table is active.
 */
export function parseFormatStringToCivil(
  date: string,
  givenFormat: string,
  locale: Locale,
  config: ParsedOptions
): { scratch: Date; matched: boolean } | undefined {
  const format = givenFormat || (config || defaults).dateFormat;
  const datestr = String(date).trim();

  let matched = false;
  let ops: { fn: RevFormatFn; val: string }[] = [];

  for (let i = 0, matchIndex = 0, regexStr = ""; i < format.length; i++) {
    const token = format[i] as token;
    const isBackSlash = (token as string) === "\\";
    const escaped = format[i - 1] === "\\" || isBackSlash;

    if (tokenRegex[token] && !escaped) {
      regexStr += tokenRegex[token];
      const match = new RegExp(regexStr).exec(datestr);
      if (match && (matched = true)) {
        ops[token !== "Y" ? "push" : "unshift"]({
          fn: revFormat[token],
          val: match[++matchIndex],
        });
      }
    } else if (!isBackSlash) regexStr += "."; // don't really care
  }

  let parsedDate =
    !config || !config.noCalendar
      ? new Date(new Date().getFullYear(), 0, 1, 0, 0, 0, 0)
      : (new Date(new Date().setHours(0, 0, 0, 0)) as Date);

  ops.forEach(
    ({ fn, val }) =>
      (parsedDate = fn(parsedDate as Date, val, locale) || parsedDate)
  );

  return { scratch: parsedDate, matched };
}

function readLocalCivilParts(date: Date): ZoneCivilParts {
  return {
    year: date.getFullYear(),
    month: date.getMonth(),
    day: date.getDate(),
    hour: date.getHours(),
    minute: date.getMinutes(),
    second: date.getSeconds(),
    millisecond: date.getMilliseconds(),
    weekday: date.getDay(),
  };
}

/** Structured result of parsing a user-supplied date value. */
export type DateInputParse =
  | { kind: "instant"; date: Date }
  | { kind: "civil"; parts: ZoneCivilParts; scratch: Date }
  | { kind: "invalid" };

export interface DateParserArgs {
  config?: ParsedOptions;
  l10n?: Locale;
}

/**
 * Shared parsing core used by `createDateParser` and by the zone commit gate.
 * Date/number/Z-GMT strings (and custom `parseDate` results) are concrete UTC
 * instants; format-driven strings are returned as civil wall parts so the
 * active zone table can resolve them (including gap/ambiguity detection).
 */
export function parseDateInput(
  { config = defaults, l10n = english }: DateParserArgs,
  date: Date | string | number,
  givenFormat?: string,
  customLocale?: Locale
): DateInputParse {
  if (date !== 0 && !date) return { kind: "invalid" };

  const locale = customLocale || l10n;

  if (date instanceof Date) {
    return { kind: "instant", date: new Date(date.getTime()) };
  }

  if (typeof date !== "string" && (date as number).toFixed !== undefined) {
    return { kind: "instant", date: new Date(date as number) };
  }

  if (typeof date === "string") {
    const datestr = String(date).trim();

    if (datestr === "today") {
      return { kind: "instant", date: new Date() };
    }

    if (config && config.parseDate) {
      const parsed = config.parseDate(date, givenFormat || config.dateFormat);
      return parsed instanceof Date && !isNaN(parsed.getTime())
        ? { kind: "instant", date: parsed }
        : { kind: "invalid" };
    }

    if (/Z$/.test(datestr) || /GMT$/.test(datestr)) {
      // Datestrings with an explicit timezone denote a determined UTC instant.
      const parsed = new Date(date);
      return !isNaN(parsed.getTime())
        ? { kind: "instant", date: parsed }
        : { kind: "invalid" };
    }

    const extracted = parseFormatStringToCivil(
      datestr,
      givenFormat || config.dateFormat,
      locale,
      config
    );

    if (!extracted || !extracted.matched) return { kind: "invalid" };

    const scratchValid =
      extracted.scratch instanceof Date && !isNaN(extracted.scratch.getTime());
    if (!scratchValid) return { kind: "invalid" };

    return {
      kind: "civil",
      parts: readLocalCivilParts(extracted.scratch),
      scratch: extracted.scratch,
    };
  }

  return { kind: "invalid" };
}

function zoneErrorForResolution(
  resolution: ZoneResolution
): ZoneError | undefined {
  if (resolution.status === "gap") {
    return new ZoneError(ZONE_GAP_CODE, resolution.message, resolution);
  }
  if (resolution.status === "ambiguous") {
    return new ZoneError(ZONE_AMBIGUOUS_CODE, resolution.message, resolution);
  }
  return undefined;
}

export const createDateParser = ({
  config = defaults,
  l10n = english,
}: DateParserArgs) => (
  date: Date | string | number,
  givenFormat?: string,
  timeless?: boolean,
  customLocale?: Locale
): Date | undefined => {
  const dateOrig = date;

  // Preserve upstream's silent rejection of empty/falsy values (e.g.
  // `set("minDate", null)`); genuine unparseable strings report via
  // errorHandler below.
  if (date !== 0 && !date) return undefined;

  const parsed = parseDateInput(
    { config, l10n },
    date,
    givenFormat,
    customLocale
  );

  if (parsed.kind === "invalid") {
    config.errorHandler(new Error(`Invalid date provided: ${dateOrig}`));
    return undefined;
  }

  if (config.zoneTable) {
    const clock = createZoneClock(config.zoneTable);

    if (parsed.kind === "civil") {
      const parts = parsed.parts;
      if (timeless === true) {
        parts.hour = 0;
        parts.minute = 0;
        parts.second = 0;
        parts.millisecond = 0;
      }

      const resolution = resolveCivilParts(config.zoneTable, parts);
      if (resolution.status === "ok") return resolution.date;

      const zoneError = zoneErrorForResolution(resolution);
      config.errorHandler(
        zoneError || new Error(`Invalid date provided: ${dateOrig}`)
      );
      return undefined;
    }

    // Concrete instant (Date/number/Z/custom parser).
    const instant = parsed.date;
    if (timeless === true) {
      // Canonical zone civil midnight, independent of the host timezone.
      const parts = clock.partsFromDate(instant);
      parts.hour = 0;
      parts.minute = 0;
      parts.second = 0;
      parts.millisecond = 0;
      const resolution = resolveCivilParts(config.zoneTable, parts);
      if (resolution.status === "ok") return resolution.date;

      const zoneError = zoneErrorForResolution(resolution);
      config.errorHandler(
        zoneError || new Error(`Invalid date provided: ${dateOrig}`)
      );
      return undefined;
    }

    return instant;
  }

  if (parsed.kind === "civil") {
    // Without a zone table the scratch Date carries the parsed wall components
    // in the host timezone, exactly as upstream flatpickr.
    const parsedDate = parsed.scratch;

    if (!(parsedDate instanceof Date && !isNaN(parsedDate.getTime()))) {
      config.errorHandler(new Error(`Invalid date provided: ${dateOrig}`));
      return undefined;
    }

    if (timeless === true) parsedDate.setHours(0, 0, 0, 0);
    return parsedDate;
  }

  if (timeless === true) parsed.date.setHours(0, 0, 0, 0);
  return parsed.date;
};

/**
 * Compute the difference in dates, measured in ms
 */
export function compareDates(date1: Date, date2: Date, timeless = true) {
  if (timeless !== false) {
    return (
      new Date(date1.getTime()).setHours(0, 0, 0, 0) -
      new Date(date2.getTime()).setHours(0, 0, 0, 0)
    );
  }

  return date1.getTime() - date2.getTime();
}

/**
 * Compute the difference in times, measured in ms
 */
export function compareTimes(date1: Date, date2: Date) {
  return (
    3600 * (date1.getHours() - date2.getHours()) +
    60 * (date1.getMinutes() - date2.getMinutes()) +
    date1.getSeconds() -
    date2.getSeconds()
  );
}

export const isBetween = (ts: number, ts1: number, ts2: number) => {
  return ts > Math.min(ts1, ts2) && ts < Math.max(ts1, ts2);
};

export const calculateSecondsSinceMidnight = (
  hours: number,
  minutes: number,
  seconds: number
) => {
  return hours * 3600 + minutes * 60 + seconds;
};

export const parseSeconds = (secondsSinceMidnight: number) => {
  const hours = Math.floor(secondsSinceMidnight / 3600),
    minutes = (secondsSinceMidnight - hours * 3600) / 60;
  return [hours, minutes, secondsSinceMidnight - hours * 3600 - minutes * 60];
};

export const duration = {
  DAY: 86400000,
};

export function getDefaultHours(config: ParsedOptions) {
  let hours = config.defaultHour;
  let minutes = config.defaultMinute;
  let seconds = config.defaultSeconds;

  if (config.minDate !== undefined) {
    const minHour = config.minDate.getHours();
    const minMinutes = config.minDate.getMinutes();
    const minSeconds = config.minDate.getSeconds();

    if (hours < minHour) {
      hours = minHour;
    }

    if (hours === minHour && minutes < minMinutes) {
      minutes = minMinutes;
    }

    if (hours === minHour && minutes === minMinutes && seconds < minSeconds)
      seconds = config.minDate.getSeconds();
  }

  if (config.maxDate !== undefined) {
    const maxHr = config.maxDate.getHours();
    const maxMinutes = config.maxDate.getMinutes();
    hours = Math.min(hours, maxHr);

    if (hours === maxHr) minutes = Math.min(maxMinutes, minutes);
    if (hours === maxHr && minutes === maxMinutes)
      seconds = config.maxDate.getSeconds();
  }

  return { hours, minutes, seconds };
}
