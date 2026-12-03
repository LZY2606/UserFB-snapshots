/**
 * Deterministic, network-free zone table support for flatpickr.
 *
 * A `ZoneTable` describes the civil (wall-clock) offsets of a region as a
 * sequence of UTC instants at which an offset change takes effect. All math
 * here is performed with UTC epoch milliseconds and explicit offset minutes;
 * the host timezone and the platform's named timezone database are never
 * consulted.
 *
 * Mapping rules:
 *  - `offsetMinutes` of a transition is effective from `atUtc` (inclusive).
 *  - Before the first transition the offset is `initialOffsetMinutes`.
 *  - After the last transition the last transition's offset continues.
 *  - With no transitions `initialOffsetMinutes` is used for every instant.
 *
 * Inverting a civil wall time back to UTC can yield zero (a gap created by a
 * forward jump), one (a normal time), or two or more (an overlap created by
 * a backward jump) possible instants.
 */

export interface ZoneTransition {
  /** Strictly increasing UTC epoch milliseconds at which the offset takes effect. */
  atUtc: number;
  /** UTC offset in minutes (east of UTC positive) effective from `atUtc`. */
  offsetMinutes: number;
}

export interface ZoneTable {
  /** Optional human readable name of the region, used in messages and the chooser. */
  name?: string;
  /** Offset in minutes in effect before the first transition (and with no transitions). */
  initialOffsetMinutes: number;
  /** Offset changes, ordered by strictly increasing `atUtc`. */
  transitions: ZoneTransition[];
}

export interface ZoneCivilParts {
  /** Full year, e.g. 2026. */
  year: number;
  /** Month, 0-based (0 = January). */
  month: number;
  /** Day of month, 1-based. */
  day: number;
  hour: number;
  minute: number;
  second: number;
  millisecond: number;
  /** Day of week, 0 = Sunday. */
  weekday: number;
}

export interface ZoneCandidate {
  /** The concrete UTC instant this civil time maps to. */
  utcMs: number;
  /** Offset in minutes in effect at `utcMs`. */
  offsetMinutes: number;
  /** The civil wall components at `utcMs`. */
  civil: ZoneCivilParts;
  /** Short offset label, e.g. "+02:00" or "-05:30". */
  offsetLabel: string;
  /** Offset tag with the UTC prefix, e.g. "UTC+02:00". */
  offsetTag: string;
  /** Full ISO representation of the resolved UTC instant. */
  utcIso: string;
  /** Readable one-line label for chooser buttons. */
  label: string;
}

export interface ZoneGapResolution {
  status: "gap";
  civil: ZoneCivilParts;
  /** Human readable explanation of why the time does not exist. */
  message: string;
}

export interface ZoneAmbiguousResolution {
  status: "ambiguous";
  civil: ZoneCivilParts;
  /** All consistent instants, ordered by ascending UTC (earlier occurrence first). */
  candidates: ZoneCandidate[];
  message: string;
}

export interface ZoneOkResolution {
  status: "ok";
  /** The concrete UTC Date. */
  date: Date;
  candidate: ZoneCandidate;
}

export type ZoneResolution =
  | ZoneOkResolution
  | ZoneGapResolution
  | ZoneAmbiguousResolution;

/** Stable error code attached to zone errors for programmatic handling. */
export const ZONE_GAP_CODE = "FLATPICKR_ZONE_GAP";
export const ZONE_AMBIGUOUS_CODE = "FLATPICKR_ZONE_AMBIGUOUS";

export class ZoneError extends Error {
  code: string;
  resolution?: ZoneGapResolution | ZoneAmbiguousResolution;
  constructor(
    code: string,
    message: string,
    resolution?: ZoneGapResolution | ZoneAmbiguousResolution
  ) {
    super(message);
    this.name = "ZoneError";
    this.code = code;
    this.resolution = resolution;
  }
}

const MINUTE_MS = 60000;

/** Pad a number to at least two digits. */
function pad2(value: number): string {
  return value < 10 ? "0" + value : "" + value;
}

/** Format an offset in minutes as a signed `±HH:MM` label, e.g. "+02:00". */
export function formatOffsetLabel(offsetMinutes: number): string {
  const sign = offsetMinutes < 0 ? "-" : "+";
  const abs = Math.abs(Math.round(offsetMinutes));
  const hours = Math.floor(abs / 60);
  const minutes = abs % 60;
  return `${sign}${pad2(hours)}:${pad2(minutes)}`;
}

/** Format an offset as `UTC±HH:MM`. */
export function formatOffsetTag(offsetMinutes: number): string {
  return `UTC${formatOffsetLabel(offsetMinutes)}`;
}

/** Format civil parts as `YYYY-MM-DD HH:mm:ss` (seconds omitted when zero). */
export function formatCivilText(
  parts: ZoneCivilParts,
  withSeconds = false
): string {
  const date = `${parts.year}-${pad2(parts.month + 1)}-${pad2(parts.day)}`;
  const time = `${pad2(parts.hour)}:${pad2(parts.minute)}${
    withSeconds || parts.second !== 0 ? ":" + pad2(parts.second) : ""
  }`;
  return `${date} ${time}`;
}

/**
 * Offset (minutes east of UTC) in effect at the given UTC epoch milliseconds.
 * Uses only the table; no host timezone data is involved.
 */
export function offsetAt(zone: ZoneTable, utcMs: number): number {
  const transitions = zone.transitions || [];
  let offset = zone.initialOffsetMinutes;

  for (let i = 0; i < transitions.length; i++) {
    const transition = transitions[i];
    if (transition.atUtc <= utcMs) offset = transition.offsetMinutes;
    else break;
  }

  return offset;
}

/** Break a UTC epoch millisecond instant into the zone's civil wall components. */
export function civilPartsFromUtc(
  zone: ZoneTable,
  utcMs: number
): ZoneCivilParts {
  const offsetMinutes = offsetAt(zone, utcMs);
  const civilMs = utcMs + offsetMinutes * MINUTE_MS;
  const d = new Date(civilMs);

  return {
    year: d.getUTCFullYear(),
    month: d.getUTCMonth(),
    day: d.getUTCDate(),
    hour: d.getUTCHours(),
    minute: d.getUTCMinutes(),
    second: d.getUTCSeconds(),
    millisecond: d.getUTCMilliseconds(),
    weekday: d.getUTCDay(),
  };
}

/** Convert civil wall components to the corresponding (pseudo) UTC epoch ms. */
export function civilPartsToUtcMs(parts: ZoneCivilParts): number {
  return Date.UTC(
    parts.year,
    parts.month,
    parts.day,
    parts.hour,
    parts.minute,
    parts.second,
    parts.millisecond
  );
}

function buildCandidate(zone: ZoneTable, utcMs: number): ZoneCandidate {
  const offsetMinutes = offsetAt(zone, utcMs);
  const civil = civilPartsFromUtc(zone, utcMs);
  const offsetLabel = formatOffsetLabel(offsetMinutes);
  const offsetTag = formatOffsetTag(offsetMinutes);
  const utcIso = new Date(utcMs).toISOString();

  return {
    utcMs,
    offsetMinutes,
    civil,
    offsetLabel,
    offsetTag,
    utcIso,
    label: `${formatCivilText(civil)} · ${offsetTag} · UTC ${utcIso}`,
  };
}

/**
 * Resolve a civil wall time to the concrete UTC instant(s) it denotes.
 *
 * Every offset that can ever apply (the initial offset plus every transition
 * offset) is tried: a candidate `utc = civilMs - offset*60000` is valid only
 * when the table actually assigns that same offset at `utc`. This exhaustive
 * inversion is what detects gaps (no valid candidate) and overlaps (two).
 */
export function resolveCivilParts(
  zone: ZoneTable,
  parts: ZoneCivilParts
): ZoneResolution {
  const civilMs = civilPartsToUtcMs(parts);
  const offsetSet: number[] = [zone.initialOffsetMinutes];

  const transitions = zone.transitions || [];
  for (let i = 0; i < transitions.length; i++) {
    const off = transitions[i].offsetMinutes;
    if (offsetSet.indexOf(off) === -1) offsetSet.push(off);
  }

  const candidates: ZoneCandidate[] = [];
  for (let i = 0; i < offsetSet.length; i++) {
    const offsetMinutes = offsetSet[i];
    const utcMs = civilMs - offsetMinutes * MINUTE_MS;
    if (offsetAt(zone, utcMs) === offsetMinutes) {
      candidates.push(buildCandidate(zone, utcMs));
    }
  }

  candidates.sort((a, b) => a.utcMs - b.utcMs);

  const zoneName = zone.name || "zone";
  const civilText = formatCivilText(parts, true);

  if (candidates.length === 1) {
    const candidate = candidates[0];
    return { status: "ok", date: new Date(candidate.utcMs), candidate };
  }

  if (candidates.length === 0) {
    // Find the transition responsible for the gap to produce an actionable
    // message: the first forward jump whose skipped interval contains the time.
    let detail = "";
    for (let i = 0; i < transitions.length; i++) {
      const tr = transitions[i];
      const prevOffset =
        i === 0 ? zone.initialOffsetMinutes : transitions[i - 1].offsetMinutes;
      const delta = tr.offsetMinutes - prevOffset;
      if (delta > 0) {
        // Civil labels skipped by this forward jump: [oldCivilAtTransition,
        // newCivilAtTransition). Both boundaries are pseudo epoch ms whose UTC
        // components are the corresponding civil wall components.
        const gapStartCivil = tr.atUtc + prevOffset * MINUTE_MS;
        const gapEndCivil = tr.atUtc + tr.offsetMinutes * MINUTE_MS;
        if (civilMs >= gapStartCivil && civilMs < gapEndCivil) {
          const startParts = civilPartsFromEpochMs(gapStartCivil);
          const endParts = civilPartsFromEpochMs(gapEndCivil);
          detail = ` The clocks jump forward from ${formatOffsetTag(
            prevOffset
          )} to ${formatOffsetTag(tr.offsetMinutes)} at ${new Date(
            tr.atUtc
          ).toISOString()}; the civil interval from ${formatCivilText(
            startParts,
            true
          )} to ${formatCivilText(endParts, true)} does not exist.`;
          break;
        }
      }
    }

    const message = `The time ${civilText} does not exist in "${zoneName}" because of an offset jump.${detail} Please choose a different date or time.`;
    return { status: "gap", civil: parts, message };
  }

  const offsetTags = candidates.map((c) => c.offsetTag).join(" and ");
  const message = `The time ${civilText} in "${zoneName}" occurs twice because the offset falls back (${offsetTags}). Please choose one of the two moments.`;
  return { status: "ambiguous", civil: parts, candidates, message };
}

/** Interpret a pseudo epoch ms (UTC components == civil components) as parts. */
function civilPartsFromEpochMs(civilMs: number): ZoneCivilParts {
  const d = new Date(civilMs);
  return {
    year: d.getUTCFullYear(),
    month: d.getUTCMonth(),
    day: d.getUTCDate(),
    hour: d.getUTCHours(),
    minute: d.getUTCMinutes(),
    second: d.getUTCSeconds(),
    millisecond: d.getUTCMilliseconds(),
    weekday: d.getUTCDay(),
  };
}

/** Convenience: resolve civil components and return the Date when unique. */
export function resolveCivilDate(
  zone: ZoneTable,
  parts: ZoneCivilParts
): Date | undefined {
  const resolution = resolveCivilParts(zone, parts);
  return resolution.status === "ok" ? resolution.date : undefined;
}

/**
 * Build the true UTC Date for a calendar cell identified by its zone civil
 * year/month/day. Noon is used by default so a hypothetical midnight gap does
 * not matter; the returned instant's zone civil date is always the requested
 * date. For normal tables this is the unique civil midnight mapping.
 */
export function civilDateToUtcDate(
  zone: ZoneTable,
  year: number,
  month: number,
  day: number,
  hour = 0,
  minute = 0
): Date {
  const parts: ZoneCivilParts = {
    year,
    month,
    day,
    hour,
    minute,
    second: 0,
    millisecond: 0,
    weekday: new Date(Date.UTC(year, month, day)).getUTCDay(),
  };

  const resolution = resolveCivilParts(zone, parts);
  if (resolution.status === "ok") return resolution.date;
  if (resolution.status === "ambiguous")
    return new Date(resolution.candidates[0].utcMs);

  // Gap at the requested wall time (only possible for unusual tables); fall
  // back to the offset in effect at the civil-time estimate.
  const civilMs = civilPartsToUtcMs(parts);
  const estimatedUtc = civilMs - zone.initialOffsetMinutes * MINUTE_MS;
  const offset = offsetAt(zone, estimatedUtc);
  return new Date(civilMs - offset * MINUTE_MS);
}

/** ISO-8601 week number computed from zone civil components (host independent). */
export function weekNumberFromCivil(parts: ZoneCivilParts): number {
  const DAY = 86400000;
  // Shift the civil date to the Thursday of its ISO week.
  const shift = 3 - ((parts.weekday + 6) % 7);
  const thursdayMs = Date.UTC(parts.year, parts.month, parts.day) + shift * DAY;
  const thursday = new Date(thursdayMs);
  const thursdayYear = thursday.getUTCFullYear();

  const week1 = Date.UTC(thursdayYear, 0, 4); // January 4 is always in week 1
  const week1Day = new Date(week1).getUTCDay();

  return (
    1 + Math.round(((thursdayMs - week1) / DAY - 3 + ((week1Day + 6) % 7)) / 7)
  );
}

/** Create a reusable clock bound to a validated zone table. */
export interface ZoneClock {
  readonly zone: ZoneTable;
  readonly name: string;
  offsetAt: (utcMs: number) => number;
  partsFromUtc: (utcMs: number) => ZoneCivilParts;
  partsFromDate: (date: Date) => ZoneCivilParts;
  resolveCivil: (parts: ZoneCivilParts) => ZoneResolution;
  resolveDate: (parts: ZoneCivilParts) => Date | undefined;
  candidateFromDate: (date: Date) => ZoneCandidate;
}

export function createZoneClock(zone: ZoneTable): ZoneClock {
  return {
    zone,
    name: zone.name || "zone",
    offsetAt: (utcMs: number) => offsetAt(zone, utcMs),
    partsFromUtc: (utcMs: number) => civilPartsFromUtc(zone, utcMs),
    partsFromDate: (date: Date) => civilPartsFromUtc(zone, date.getTime()),
    resolveCivil: (parts: ZoneCivilParts) => resolveCivilParts(zone, parts),
    resolveDate: (parts: ZoneCivilParts) => resolveCivilDate(zone, parts),
    candidateFromDate: (date: Date) => buildCandidate(zone, date.getTime()),
  };
}

/**
 * Validate the shape of a user-supplied table. Returns an error message or
 * undefined when the table is usable. Defensive: the documented contract
 * already guarantees strictly increasing transitions.
 */
export function validateZoneTable(zone: unknown): string | undefined {
  if (zone === null || typeof zone !== "object")
    return "zoneTable must be an object";
  const table = zone as Partial<ZoneTable>;

  if (
    typeof table.initialOffsetMinutes !== "number" ||
    !isFinite(table.initialOffsetMinutes)
  )
    return "zoneTable.initialOffsetMinutes must be a finite number of minutes";

  if (table.transitions !== undefined && !Array.isArray(table.transitions))
    return "zoneTable.transitions must be an array";

  const transitions = table.transitions || [];
  let previousAt = -Infinity;
  for (let i = 0; i < transitions.length; i++) {
    const tr = transitions[i];
    if (!tr || typeof tr.atUtc !== "number" || !isFinite(tr.atUtc))
      return `zoneTable.transitions[${i}].atUtc must be a finite UTC epoch ms`;
    if (typeof tr.offsetMinutes !== "number" || !isFinite(tr.offsetMinutes))
      return `zoneTable.transitions[${i}].offsetMinutes must be a finite number of minutes`;
    if (tr.atUtc <= previousAt)
      return `zoneTable.transitions[${i}].atUtc must be strictly increasing`;
    previousAt = tr.atUtc;
  }

  return undefined;
}
