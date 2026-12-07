// Fiscal 4-4-5 calendar context for the opt-in `fiscal445` Day.js plugin.
//
// The 4-4-5 pattern is fixed by the convention itself: each quarter's three
// months span 4, 4 and 5 weeks. A 53rd week exists only when the gap between
// two consecutive supplied fiscal-year starts is 371 days, and it is attached
// to the last fiscal month (month 12). The enterprise's own leap-week rule is
// never guessed: every fiscal year start is caller supplied as a Gregorian
// calendar date and every adjacent pair must be exactly 364 (52 weeks) or 371
// (53 weeks) days apart.
//
// A context is plain per-instance data. It is never installed as a process
// global default and two contexts never share a year table.

export const FISCAL_CONTEXT_BRAND = '$dayjsFiscal445Context'

export const isFiscalContext = (value) =>
  !!(value && typeof value === 'object' && value[FISCAL_CONTEXT_BRAND] === true)

// Units accepted by the fiscal hooks. Camel-case method names are the primary
// API; the normalized keys are the canonical arithmetic units.
const FISCAL_UNIT_KEYS = {
  fiscalyear: 'year',
  fiscalyears: 'year',
  fy: 'year',
  fiscalquarter: 'quarter',
  fiscalquarters: 'quarter',
  fq: 'quarter',
  fiscalmonth: 'month',
  fiscalmonths: 'month',
  fm: 'month',
  fiscalweek: 'week',
  fiscalweeks: 'week',
  fw: 'week'
}

export const normalizeFiscalUnit = (unit) => {
  if (unit === undefined || unit === null) return null
  const key = String(unit).toLowerCase().replace(/[\s_-]+/g, '')
  return FISCAL_UNIT_KEYS[key] || null
}

// Week counts of fiscal months 1..12 for a 52-week (364-day) year:
// 4-4-5 repeated for the four quarters.
const BASE_MONTH_WEEKS = [4, 4, 5, 4, 4, 5, 4, 4, 5, 4, 4, 5]

const DAY_MS = 86400000

const dayIndexFromParts = (year, monthIndex, day) =>
  Math.floor(Date.UTC(year, monthIndex, day) / DAY_MS)

export const partsFromDayIndex = (dayIndex) => {
  const date = new Date(dayIndex * DAY_MS)
  return {
    y: date.getUTCFullYear(),
    m: date.getUTCMonth(),
    d: date.getUTCDate()
  }
}

// Convert a caller-supplied calendar date (string/Date/number/Dayjs-like) to a
// timezone-independent integer day index. 'YYYY-MM-DD' strings are read as
// plain calendar dates so results do not depend on the machine timezone.
const toDayIndex = (value) => {
  if (value === null || value === undefined || value === '') return NaN
  if (typeof value === 'number') {
    return Number.isFinite(value) ? Math.floor(value / DAY_MS) : NaN
  }
  if (value instanceof Date) {
    return Number.isNaN(value.getTime())
      ? NaN
      : dayIndexFromParts(value.getUTCFullYear(), value.getUTCMonth(), value.getUTCDate())
  }
  if (typeof value === 'object') {
    if (Number.isInteger(value.$y) && Number.isInteger(value.$M) && Number.isInteger(value.$D)) {
      return dayIndexFromParts(value.$y, value.$M, value.$D)
    }
    if (typeof value.valueOf === 'function') {
      const timestamp = value.valueOf()
      if (typeof timestamp === 'number' && Number.isFinite(timestamp)) {
        return Math.floor(timestamp / DAY_MS)
      }
    }
    return NaN
  }
  const text = String(value).trim()
  const iso = /^(\d{4})-(\d{1,2})-(\d{1,2})$/.exec(text)
  if (iso) {
    return dayIndexFromParts(Number(iso[1]), Number(iso[2]) - 1, Number(iso[3]))
  }
  const parsed = new Date(text)
  return Number.isNaN(parsed.getTime())
    ? NaN
    : dayIndexFromParts(parsed.getUTCFullYear(), parsed.getUTCMonth(), parsed.getUTCDate())
}

const buildMonthOffsets = (monthWeeks) => {
  const offsets = []
  let accumulated = 0
  monthWeeks.forEach((weeks) => {
    offsets.push(accumulated)
    accumulated += weeks * 7
  })
  return offsets
}

const applyYearLength = (year, days) => {
  year.days = days
  year.weeks = days / 7
  const monthWeeks = BASE_MONTH_WEEKS.slice()
  if (days === 371) {
    // The extra 53rd week belongs to the last fiscal month.
    monthWeeks[11] = 6
  } else if (days !== 364) {
    throw new Error(`fiscal445: fiscal year length must be 364 or 371 days, got ${days}`)
  }
  year.monthWeeks = monthWeeks
  year.monthOffsets = buildMonthOffsets(monthWeeks)
}

// Accepts either a bare table array or an options object. The table may be
// supplied under `starts`, `fiscalYearStarts` or `fiscalYearStart`; entries
// are date values or `{ fiscalYear|year|label, start|date|fiscalYearStart }`.
// `years`/`yearLabels` may align a fiscal-year label to each start.
export const extractContextSpec = (options) => {
  if (Array.isArray(options)) return { table: options, labels: undefined, lastYearDays: undefined }
  if (!options || typeof options !== 'object') return { table: null, labels: undefined, lastYearDays: undefined }

  let labels
  if (Array.isArray(options.years) && options.years.every((item) => typeof item === 'number')) {
    labels = options.years
  }
  if (Array.isArray(options.yearLabels)) labels = options.yearLabels
  if (Array.isArray(options.labels)) labels = options.labels

  let table = null
  const tableKeys = ['starts', 'fiscalYearStarts', 'yearStarts', 'fiscalStarts', 'fiscalYearStart']
  for (let i = 0; i < tableKeys.length; i += 1) {
    if (Array.isArray(options[tableKeys[i]])) {
      table = options[tableKeys[i]]
      break
    }
  }
  if (!table && Array.isArray(options.years) && options.years.length > 0 && typeof options.years[0] === 'object') {
    table = options.years
  }
  if (!table && Array.isArray(options.fiscalYears)) table = options.fiscalYears

  const lastYearDays = options.lastYearDays ?? options.finalYearDays ?? options.lastYearLength
  return { table, labels, lastYearDays }
}

const normalizeEntry = (entry, index, labels) => {
  if (entry && typeof entry === 'object' && !(entry instanceof Date) && !Number.isInteger(entry.$y)) {
    const date = entry.start ?? entry.date ?? entry.fiscalYearStart ?? entry.startDate ?? entry.yearStart
    const label = entry.fiscalYear ?? entry.year ?? entry.label ?? entry.name
    return {
      date,
      label: label !== undefined ? label : (labels ? labels[index] : undefined)
    }
  }
  return { date: entry, label: labels ? labels[index] : undefined }
}

const truncTowardZero = (value) => {
  const truncated = value < 0 ? Math.ceil(value) : Math.floor(value)
  return truncated === 0 ? 0 : truncated // canonical +0 (never -0)
}

let contextSequence = 0

export class Fiscal445Context {
  constructor(options) {
    const { table, labels, lastYearDays } = extractContextSpec(options)
    if (!Array.isArray(table) || table.length === 0) {
      throw new Error('fiscal445: a non-empty fiscal year start table is required (starts or fiscalYearStart)')
    }

    this.id = (contextSequence += 1)
    this[FISCAL_CONTEXT_BRAND] = true
    this.years = []

    table.forEach((rawEntry, index) => {
      const { date: rawDate, label: entryLabel } = normalizeEntry(rawEntry, index, labels)
      const startIdx = toDayIndex(rawDate)
      if (!Number.isInteger(startIdx)) {
        throw new Error(`fiscal445: invalid fiscalYearStart date at table index ${index}`)
      }
      const parsedLabel = entryLabel !== undefined && entryLabel !== null && entryLabel !== ''
        ? Number(entryLabel)
        : partsFromDayIndex(startIdx).y
      if (!Number.isInteger(parsedLabel)) {
        throw new Error(`fiscal445: invalid fiscal year label at table index ${index}`)
      }
      this.years.push({
        index,
        label: parsedLabel,
        startIdx,
        days: null,
        weeks: null,
        monthWeeks: BASE_MONTH_WEEKS.slice(),
        monthOffsets: buildMonthOffsets(BASE_MONTH_WEEKS)
      })
    })

    // Validate every adjacent pair and derive each year's 4-4-5 layout from
    // the observed gap only.
    for (let i = 0; i < this.years.length - 1; i += 1) {
      const gap = this.years[i + 1].startIdx - this.years[i].startIdx
      if (gap !== 364 && gap !== 371) {
        throw new Error(
          `fiscal445: adjacent fiscal year starts must be 364 or 371 days apart, `
          + `got ${gap} days between fiscalYear ${this.years[i].label} and ${this.years[i + 1].label}`
        )
      }
      applyYearLength(this.years[i], gap)
    }

    // The final start has no following boundary in the table. Its 52/53-week
    // length may be supplied explicitly; otherwise only its first 364 days
    // (weeks 1..52) are addressable.
    if (lastYearDays !== undefined && lastYearDays !== null) {
      applyYearLength(this.years[this.years.length - 1], Number(lastYearDays))
    }

    this._byLabel = new Map()
    this.years.forEach((year) => {
      if (this._byLabel.has(year.label)) {
        throw new Error(`fiscal445: duplicate fiscal year label ${year.label} in start table`)
      }
      this._byLabel.set(year.label, year)
    })
  }

  yearByLabel(label) {
    const year = this._byLabel.get(Number(label))
    if (!year) {
      throw new Error(`fiscal445: fiscal year ${label} is not present in the supplied start table`)
    }
    return year
  }

  // Resolve a Dayjs-like instance (local Y/M/D components) to fiscal coordinates.
  locate(instance) {
    const idx = dayIndexFromParts(instance.$y, instance.$M, instance.$D)
    let year = null
    for (let i = 0; i < this.years.length; i += 1) {
      const candidate = this.years[i]
      const addressableSpan = candidate.days || 364
      if (idx >= candidate.startIdx && idx < candidate.startIdx + addressableSpan) {
        year = candidate
        break
      }
    }
    if (!year) {
      throw new Error('fiscal445: date is outside the range covered by the supplied fiscal year start table')
    }
    const yi = year.index
    const offset = idx - year.startIdx
    if (year.days === null && offset >= 364) {
      throw new Error(
        `fiscal445: fiscal year ${year.label} is the last table entry and its 52/53-week length is unknown; `
        + 'add the next year start or provide lastYearDays'
      )
    }

    let mi = 11
    while (mi > 0 && offset < year.monthOffsets[mi]) mi -= 1
    const monthStartOffset = year.monthOffsets[mi]
    const monthWeeks = year.monthWeeks[mi]
    const monthRelative = offset - monthStartOffset
    const weekInMonthIndex = Math.floor(monthRelative / 7) // 0-based
    const weekdayInWeek = monthRelative % 7 // 0 = fiscal week start weekday

    return {
      ctx: this,
      yi,
      y: year,
      idx,
      offset,
      mi,
      monthIndexAbsolute: yi * 12 + mi,
      monthRelative,
      weekInMonthIndex,
      weekdayInWeek,
      weekInMonth: weekInMonthIndex + 1,
      month: mi + 1,
      quarter: Math.floor(mi / 3) + 1,
      weekOfYear: Math.floor(offset / 7) + 1,
      fiscalYear: year.label
    }
  }

  // Clamp-aware month shift. The source week-within-month and weekday position
  // are preserved; when the target month has fewer weeks the week index is
  // clamped to the target's last week while keeping the same weekday. This is
  // a direct target-month mapping (equivalent to Day.js setting the month and
  // clamping the day), not a step-by-step walk.
  shiftMonths(loc, monthDelta) {
    const targetAbsolute = loc.monthIndexAbsolute + monthDelta
    const yi = Math.floor(targetAbsolute / 12)
    const mi = targetAbsolute - yi * 12
    if (yi < 0 || yi >= this.years.length) {
      throw new Error('fiscal445: fiscal month arithmetic leaves the supplied year start table')
    }
    const targetYear = this.years[yi]
    const targetWeekCount = targetYear.monthWeeks[mi]
    const clampedWeekIndex = Math.min(loc.weekInMonthIndex, targetWeekCount - 1)
    const targetMonthRelative = clampedWeekIndex * 7 + loc.weekdayInWeek
    return targetYear.startIdx + targetYear.monthOffsets[mi] + targetMonthRelative
  }

  shiftUnitDayIndex(loc, unit, amount) {
    const n = Number(amount)
    if (!Number.isFinite(n)) throw new Error('fiscal445: add amount must be a finite number')
    if (unit === 'week') return loc.idx + Math.round(n) * 7
    const stepMonths = unit === 'year' ? 12 : unit === 'quarter' ? 3 : 1
    return this.shiftMonths(loc, n * stepMonths)
  }

  // Signed fractional fiscal-month distance from b to a, using the same
  // anchor-and-ratio method as Day.js core month diff but with clamp-aware
  // fiscal month anchors and whole-day ratios. The position swap makes the
  // signed result antisymmetric; integer diff truncates toward zero.
  monthFraction(aLoc, bLoc) {
    if (aLoc.monthRelative < bLoc.monthRelative) {
      return -this.monthFraction(bLoc, aLoc)
    }
    const whole = bLoc.monthIndexAbsolute - aLoc.monthIndexAbsolute
    const anchorIdx = this.shiftMonths(aLoc, whole)
    const beforeAnchor = bLoc.idx < anchorIdx
    const anchor2Idx = this.shiftMonths(aLoc, whole + (beforeAnchor ? -1 : 1))
    const denominator = beforeAnchor ? anchorIdx - anchor2Idx : anchor2Idx - anchorIdx
    const fraction = -(whole + ((bLoc.idx - anchorIdx) / denominator))
    return fraction === 0 ? 0 : fraction
  }

  diff(instanceA, instanceB, unit, float) {
    const a = this.locate(instanceA)
    const b = this.locate(instanceB)
    let result
    if (unit === 'week') {
      result = (a.idx - b.idx) / 7
    } else {
      const monthFractionValue = this.monthFraction(a, b)
      if (unit === 'month') result = monthFractionValue
      else if (unit === 'quarter') result = monthFractionValue / 3
      else if (unit === 'year') result = monthFractionValue / 12
      else throw new Error(`fiscal445: unsupported fiscal diff unit ${unit}`)
    }
    return float ? result : truncTowardZero(result)
  }

  // Integer day index of a fiscal unit boundary. `isStart` selects the first
  // instant-day (midnight) or last day (end of day is applied by the plugin).
  boundaryDayIndex(instance, unit, isStart) {
    const loc = this.locate(instance)
    const y = loc.y
    if (unit === 'year') {
      if (isStart) return y.startIdx
      if (y.days === null) {
        throw new Error(
          `fiscal445: endOf('fiscalYear') for the last table entry needs the next year start or lastYearDays`
        )
      }
      return y.startIdx + y.days - 1
    }
    if (unit === 'quarter') {
      const firstMi = Math.floor(loc.mi / 3) * 3
      const lastMi = firstMi + 2
      if (isStart) return y.startIdx + y.monthOffsets[firstMi]
      return y.startIdx + y.monthOffsets[lastMi] + (y.monthWeeks[lastMi] * 7) - 1
    }
    if (unit === 'month') {
      if (isStart) return y.startIdx + y.monthOffsets[loc.mi]
      return y.startIdx + y.monthOffsets[loc.mi] + (y.monthWeeks[loc.mi] * 7) - 1
    }
    if (unit === 'week') {
      const weekStartOffset = (loc.weekOfYear - 1) * 7
      return isStart ? y.startIdx + weekStartOffset : y.startIdx + weekStartOffset + 6
    }
    throw new Error(`fiscal445: unsupported fiscal boundary unit ${unit}`)
  }

  monthIndexForWeekOffset(y, weekStartOffset) {
    let mi = 11
    while (mi > 0 && weekStartOffset < y.monthOffsets[mi]) mi -= 1
    return mi
  }

  // Reconstruct a local Date from parsed fiscal markers. Every value is
  // validated against the table: an illegal month (13+) or a week beyond the
  // year's 52/53 weeks throws instead of rolling over into the next year.
  fromFiscalTime(time) {
    const fiscalYear = time.fiscalYear
    if (fiscalYear === undefined || fiscalYear === null || Number.isNaN(Number(fiscalYear))) {
      throw new Error('fiscal445: fiscal marker parsing requires FY (fiscal year)')
    }
    const y = this.yearByLabel(fiscalYear)

    let mi = 0
    let hasMonth = false
    let hasQuarter = false
    let hasWeek = false
    let weekOfYear = null

    if (time.fiscalMonth !== undefined && time.fiscalMonth !== null) {
      const parsedMonth = Number(time.fiscalMonth)
      if (!Number.isInteger(parsedMonth) || parsedMonth < 1 || parsedMonth > 12) {
        throw new Error(`fiscal445: illegal fiscal month ${time.fiscalMonth} (must be 1..12)`)
      }
      mi = parsedMonth - 1
      hasMonth = true
    }

    if (time.fiscalQuarter !== undefined && time.fiscalQuarter !== null) {
      const parsedQuarter = Number(time.fiscalQuarter)
      if (!Number.isInteger(parsedQuarter) || parsedQuarter < 1 || parsedQuarter > 4) {
        throw new Error(`fiscal445: illegal fiscal quarter ${time.fiscalQuarter} (must be 1..4)`)
      }
      hasQuarter = true
      if (hasMonth && Math.floor(mi / 3) + 1 !== parsedQuarter) {
        throw new Error('fiscal445: fiscal quarter does not match fiscal month')
      }
      if (!hasMonth) mi = (parsedQuarter - 1) * 3
    }

    if (time.fiscalWeek !== undefined && time.fiscalWeek !== null) {
      const parsedWeek = Number(time.fiscalWeek)
      const maxWeek = y.weeks || 52
      if (!Number.isInteger(parsedWeek) || parsedWeek < 1 || parsedWeek > maxWeek) {
        throw new Error(
          `fiscal445: fiscal week ${time.fiscalWeek} does not exist in fiscal year ${y.label} `
          + `(${maxWeek} weeks; the 53rd week is only valid for a 371-day year)`
        )
      }
      weekOfYear = parsedWeek
      hasWeek = true
      const weekStartOffset = (parsedWeek - 1) * 7
      const weekMi = this.monthIndexForWeekOffset(y, weekStartOffset)
      if (hasMonth && weekMi !== mi) {
        throw new Error('fiscal445: fiscal week does not belong to the supplied fiscal month')
      }
      if (hasQuarter && Math.floor(weekMi / 3) + 1 !== Number(time.fiscalQuarter)) {
        throw new Error('fiscal445: fiscal week does not belong to the supplied fiscal quarter')
      }
      if (!hasMonth && hasQuarter) {
        // Quarter already set mi to its first month; the week may sit in a
        // later month of the quarter, so trust the week for the date anchor.
      }
      if (!hasMonth) mi = weekMi
    }

    const targetIdx = hasWeek
      ? y.startIdx + (weekOfYear - 1) * 7
      : y.startIdx + y.monthOffsets[mi]
    const parts = partsFromDayIndex(targetIdx)
    return new Date(
      parts.y,
      parts.m,
      parts.d,
      Number(time.hours) || 0,
      Number(time.minutes) || 0,
      Number(time.seconds) || 0,
      Number(time.milliseconds) || 0
    )
  }
}

// Resolve a context carried by an instance, its shared $x bag (used by the
// core clone/wrapper path) or a construction config/arguments slot.
export const resolveFiscalContext = (instance, cfg, args) => {
  if (instance) {
    if (isFiscalContext(instance.$fiscal)) return instance.$fiscal
    if (instance.$x && isFiscalContext(instance.$x.fiscal445)) return instance.$x.fiscal445
  }
  if (isFiscalContext(cfg)) return cfg
  if (cfg && typeof cfg === 'object') {
    if (isFiscalContext(cfg.fiscal445)) return cfg.fiscal445
    if (isFiscalContext(cfg.fiscalContext)) return cfg.fiscalContext
    if (isFiscalContext(cfg.fiscal)) return cfg.fiscal
    if (cfg.x && isFiscalContext(cfg.x.fiscal445)) return cfg.x.fiscal445
  }
  // cfg.args is the dayjs factory's `arguments` object (array-like, not an
  // Array), so scan by length/index rather than Array.isArray.
  if (args && typeof args.length === 'number') {
    for (let i = 0; i < args.length; i += 1) {
      if (isFiscalContext(args[i])) return args[i]
    }
  }
  return null
}

// Build a context from a raw table spec found in config/arguments (used when a
// caller passes the table directly instead of a prebuilt context).
export const contextFromSpec = (spec) => {
  try {
    return new Fiscal445Context(spec)
  } catch (error) {
    if (extractContextSpec(spec).table) throw error
    return null
  }
}
