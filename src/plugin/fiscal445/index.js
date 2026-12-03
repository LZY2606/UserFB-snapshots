import * as C from '../../constant'

const MS_A_DAY = C.MILLISECONDS_A_DAY
const MS_A_WEEK = C.MILLISECONDS_A_WEEK

const FY = 'fiscalYear'
const FQ = 'fiscalQuarter'
const FM = 'fiscalMonth'
const FW = 'fiscalWeek'

// 4-4-5 quarter pattern: month 0/1 have 4 weeks, month 2 has 5.
const WEEKS_IN_MONTH = [4, 4, 5]
// Cumulative weeks at the start of each fiscal month (53rd week extends month 11).
const CUM_WEEKS = [0, 4, 8, 13, 17, 21, 26, 30, 34, 39, 43, 47]
const MONTH_OF_WEEK_52 = [
  0, 0, 0, 0,
  1, 1, 1, 1,
  2, 2, 2, 2, 2,
  3, 3, 3, 3,
  4, 4, 4, 4,
  5, 5, 5, 5, 5,
  6, 6, 6, 6,
  7, 7, 7, 7,
  8, 8, 8, 8, 8,
  9, 9, 9, 9,
  10, 10, 10, 10,
  11, 11, 11, 11, 11
]

const CONTEXT = '$fiscal445'

const toTimestamp = (value) => {
  if (value instanceof Date) return value.getTime()
  return new Date(value).getTime()
}

// Local (or UTC, when used with the utc plugin) calendar midnight, robust
// against DST offset shifts.
const midnightOf = (ms, utc) => {
  const d = new Date(ms)
  return utc
    ? Date.UTC(d.getUTCFullYear(), d.getUTCMonth(), d.getUTCDate())
    : new Date(d.getFullYear(), d.getMonth(), d.getDate()).getTime()
}

const addDays = (midnightMs, days, utc) => {
  const d = new Date(midnightMs)
  if (utc) {
    d.setUTCDate(d.getUTCDate() + days)
    return d.getTime()
  }
  d.setDate(d.getDate() + days)
  return d.getTime()
}

const diffDays = (msA, msB, utc) => Math.round(
  (midnightOf(msA, utc) - midnightOf(msB, utc)) / MS_A_DAY
)

const timeOfDay = (ms, utc) => ms - midnightOf(ms, utc)

// Build an immutable fiscal context from the caller-supplied table of year
// starts. No leap-week rule is inferred: the table itself is the rule.
// Stored timestamps are kept verbatim; callers provide local midnights for
// local instances (or UTC midnights when combining with the utc plugin).
export const createFiscalContext = (fiscalYearStart, yearStarts) => {
  if (!Array.isArray(yearStarts) || yearStarts.length < 2) {
    throw new Error('fiscal445: a table of at least two consecutive fiscal year starts is required')
  }
  const starts = yearStarts.map(toTimestamp)
  if (starts.some(n => Number.isNaN(n))) {
    throw new Error('fiscal445: fiscal year starts must be valid dates')
  }
  for (let i = 1; i < starts.length; i += 1) {
    if (starts[i] <= starts[i - 1]) {
      throw new Error('fiscal445: fiscal year starts must be strictly ascending')
    }
    // Whole-week gaps stay exact after rounding even across DST transitions.
    const gap = Math.round((starts[i] - starts[i - 1]) / MS_A_DAY)
    if (gap !== 364 && gap !== 371) {
      throw new Error('fiscal445: adjacent fiscal year starts must be 364 or 371 days apart')
    }
  }
  const firstMs = toTimestamp(fiscalYearStart)
  if (Number.isNaN(firstMs)) {
    throw new Error('fiscal445: fiscalYearStart must be a valid date')
  }
  const firstIndex = starts.indexOf(firstMs)
  if (firstIndex < 0) {
    throw new Error('fiscal445: fiscalYearStart must be one of the supplied year starts')
  }
  const firstDate = new Date(starts[firstIndex])
  // UTC-midnight timestamps are exact multiples of a day; a UTC table must
  // derive labels in UTC so negative-offset timezones cannot shift the year.
  const useUtcLabel = starts[firstIndex] % MS_A_DAY === 0
  const anchorYear = useUtcLabel ? firstDate.getUTCFullYear() : firstDate.getFullYear()
  const labels = starts.map((_, i) => anchorYear + (i - firstIndex))
  const labelToIndex = {}
  labels.forEach((label, i) => { labelToIndex[label] = i })
  return {
    __fiscal445Context: true,
    starts,
    labels,
    labelToIndex,
    weekStart: useUtcLabel ? firstDate.getUTCDay() : firstDate.getDay()
  }
}

const isContext = (value) => !!value && value.__fiscal445Context === true

const getContext = (instance) => (instance.$x && instance.$x[CONTEXT]) || null

const requireContext = (instance) => {
  const ctx = getContext(instance)
  if (!ctx) {
    throw new Error('fiscal445: this instance has no fiscal context; pass fiscalYearStart and yearStarts when creating it')
  }
  return ctx
}

// Locate the fiscal year that covers timestamp `ms`.
const locateYear = (ctx, ms, utc) => {
  const day = midnightOf(ms, utc)
  const { starts } = ctx
  const last = starts.length - 1
  if (day < starts[0] || day >= starts[last]) {
    throw new Error('fiscal445: date is outside the supplied fiscal year table')
  }
  let lo = 0
  let hi = last - 1
  while (lo < hi) {
    const mid = Math.floor((lo + hi + 1) / 2)
    if (starts[mid] <= day) lo = mid
    else hi = mid - 1
  }
  return { index: lo, dayOffset: diffDays(day, starts[lo], utc) }
}

const weeksInFiscalYear = (ctx, yearIndex) => Math.round(
  (ctx.starts[yearIndex + 1] - ctx.starts[yearIndex]) / MS_A_WEEK
)

const weeksInFiscalMonth = (ctx, yearIndex, month) => {
  if (month === 11 && weeksInFiscalYear(ctx, yearIndex) === 53) return 6
  return WEEKS_IN_MONTH[month % 3]
}

const structureOf = (ctx, ms, utc) => {
  const { index, dayOffset } = locateYear(ctx, ms, utc)
  const week = Math.floor(dayOffset / 7) // 0-based week within the fiscal year
  const weekday = dayOffset % 7
  const month = MONTH_OF_WEEK_52[Math.min(week, 51)]
  return {
    yearIndex: index,
    year: ctx.labels[index],
    quarter: Math.floor(month / 3) + 1,
    month,
    week,
    weekInMonth: week - CUM_WEEKS[month],
    weekday,
    weeksInYear: weeksInFiscalYear(ctx, index)
  }
}

// Timestamp of a given (year, month, week-in-month, weekday) position,
// clamping the week when the target month has fewer weeks.
const positionToMs = (ctx, yearIndex, month, weekInMonth, weekday, utc) => {
  const clampedWeekInMonth = Math.min(weekInMonth, weeksInFiscalMonth(ctx, yearIndex, month) - 1)
  const clampedWeekday = Math.min(weekday, 6)
  const week = CUM_WEEKS[month] + clampedWeekInMonth
  return addDays(ctx.starts[yearIndex], week * 7 + clampedWeekday, utc)
}

// Two contexts are the same calendar when they describe the same labeled
// year starts, even if they were built independently from equivalent options.
const equalContext = (a, b) => {
  if (a === b) return true
  if (!a || !b || a.__fiscal445Context !== true || b.__fiscal445Context !== true) return false
  return a.starts.length === b.starts.length
    && a.starts.every((ms, i) => ms === b.starts[i])
    && a.labels.every((label, i) => label === b.labels[i])
}

const sameContext = (a, b) => {
  const ca = getContext(a)
  const cb = b && getContext(b)
  return !!ca && equalContext(ca, cb)
}

// Whole fiscal months between two timestamps in the same context, using the
// same clamping rule as add(): the negative direction is computed by swapping
// the arguments and negating, so both directions agree.
const diffMonths = (ctx, aMs, bMs, utc) => {
  const sign = aMs >= bMs ? 1 : -1
  const hi = sign > 0 ? structureOf(ctx, aMs, utc) : structureOf(ctx, bMs, utc)
  const lo = sign > 0 ? structureOf(ctx, bMs, utc) : structureOf(ctx, aMs, utc)
  const monthSpan = (hi.yearIndex - lo.yearIndex) * 12 + (hi.month - lo.month)
  if (monthSpan === 0) return 0
  let anchorYear = lo.yearIndex + Math.floor((lo.month + monthSpan) / 12)
  let anchorMonth = (lo.month + monthSpan) % 12
  if (anchorMonth < 0) { anchorMonth += 12; anchorYear -= 1 }
  const anchorMs = positionToMs(ctx, anchorYear, anchorMonth, lo.weekInMonth, lo.weekday, utc)
  const hiMs = sign > 0 ? aMs : bMs
  let whole = monthSpan
  if (midnightOf(hiMs, utc) < anchorMs) whole -= 1
  return sign * whole
}

export default (o, Dayjs, dayjs) => {
  const proto = Dayjs.prototype

  const attach = (instance, ctx) => {
    instance.$x[CONTEXT] = ctx // eslint-disable-line no-param-reassign
    return instance
  }

  const wrapFiscal = (instance, ms, keepTime) => attach(dayjs(
    ms + (keepTime ? timeOfDay(instance.valueOf(), instance.$u) : 0), {
      locale: instance.$L,
      utc: instance.$u,
      x: instance.$x,
      $offset: instance.$offset
    }
  ), getContext(instance))

  const findOption = (cfg) => {
    if (cfg && cfg.fiscal445) return cfg.fiscal445
    const args = cfg && cfg.args
    if (args) {
      for (let i = 0; i < args.length; i += 1) {
        if (args[i] && typeof args[i] === 'object' && args[i].fiscal445) return args[i].fiscal445
      }
    }
    return null
  }

  const resolveContext = (opt) => (isContext(opt) ? opt : createFiscalContext(opt.fiscalYearStart, opt.yearStarts))

  // Construction: dayjs(date, { fiscal445: { fiscalYearStart, yearStarts } })
  // or a context built with dayjs.fiscal445Context(...).
  const oldParse = proto.parse
  proto.parse = function (cfg) {
    oldParse.call(this, cfg)
    const opt = findOption(cfg)
    if (opt) dayjs.fiscal445Attach(this, opt)
  }

  dayjs.fiscal445Context = (fiscalYearStart, yearStarts) => createFiscalContext(fiscalYearStart, yearStarts)

  dayjs.fiscal445Attach = (instance, opt) => {
    instance.$x = instance.$x || {} // eslint-disable-line no-param-reassign
    instance.$x[CONTEXT] = resolveContext(opt) // eslint-disable-line no-param-reassign
    return instance
  }

  // Build a midnight timestamp from parsed fiscal fields; used by
  // customParseFormat. Throws on out-of-range fields so they never overflow
  // into the next fiscal year.
  dayjs.fiscal445Build = (context, fields, utc) => {
    const ctx = isContext(context) ? context : createFiscalContext(context.fiscalYearStart, context.yearStarts)
    const { year, quarter, month: rawMonth, week: rawWeek, hours, minutes, seconds, milliseconds } = fields
    if (year === undefined) {
      throw new Error('fiscal445: fiscal parsing requires a fiscal year')
    }
    const yearIndex = ctx.labelToIndex[year]
    if (yearIndex === undefined || yearIndex >= ctx.starts.length - 1) {
      throw new Error('fiscal445: fiscal year is outside the supplied table')
    }
    let month = rawMonth
    if (month === undefined && quarter !== undefined) {
      if (quarter < 1 || quarter > 4) throw new Error('fiscal445: fiscal quarter must be between 1 and 4')
      month = ((quarter - 1) * 3) + 1
    }
    const monthIndex = month === undefined ? -1 : month - 1
    if (month !== undefined && (!Number.isInteger(month) || month < 1 || month > 12)) {
      throw new Error('fiscal445: fiscal month must be an integer between 1 and 12')
    }
    let weekOffset // 0-based week within the fiscal year
    if (rawWeek !== undefined) {
      const totalWeeks = weeksInFiscalYear(ctx, yearIndex)
      if (!Number.isInteger(rawWeek) || rawWeek < 1 || rawWeek > totalWeeks) {
        throw new Error(`fiscal445: fiscal week must be an integer between 1 and ${totalWeeks} in this fiscal year`)
      }
      const weekIndex = rawWeek - 1
      const derivedMonth = MONTH_OF_WEEK_52[Math.min(weekIndex, 51)]
      if (monthIndex >= 0 && derivedMonth !== monthIndex) {
        throw new Error('fiscal445: fiscal week does not belong to the supplied fiscal month')
      }
      if (quarter !== undefined && Math.floor(derivedMonth / 3) + 1 !== quarter) {
        throw new Error('fiscal445: fiscal week does not belong to the supplied fiscal quarter')
      }
      weekOffset = weekIndex
    } else if (monthIndex >= 0) {
      weekOffset = CUM_WEEKS[monthIndex] // first week of the supplied month by default
    } else {
      weekOffset = 0 // only a fiscal year (and/or quarter) was supplied
    }
    const base = addDays(ctx.starts[yearIndex], weekOffset * 7, utc)
    return new Date(base + (hours || 0) * C.MILLISECONDS_A_HOUR
      + (minutes || 0) * C.MILLISECONDS_A_MINUTE
      + (seconds || 0) * C.MILLISECONDS_A_SECOND
      + (milliseconds || 0))
  }

  // Make get('fiscalMonth') and friends resolve to the fiscal methods.
  const utils = proto.$utils()
  const oldPretty = utils.p
  const fiscalPretty = {
    fiscalyear: FY,
    fiscalquarter: FQ,
    fiscalmonth: FM,
    fiscalweek: FW
  }
  utils.p = (unit) => {
    const stripped = String(unit || '').toLowerCase().replace(/s$/, '')
    return fiscalPretty[stripped] || oldPretty(unit)
  }

  proto.fiscalYear = function (input) {
    if (this.$utils().u(input)) return structureOf(requireContext(this), this.valueOf(), this.$u).year
    const ctx = requireContext(this)
    const cur = structureOf(ctx, this.valueOf(), this.$u)
    const targetIndex = ctx.labelToIndex[input]
    if (targetIndex === undefined || targetIndex >= ctx.starts.length - 1) {
      throw new Error(`fiscal445: fiscal year ${input} is not in the supplied table`)
    }
    return wrapFiscal(this, positionToMs(ctx, targetIndex, cur.month, cur.weekInMonth, cur.weekday, this.$u), true)
  }

  proto.fiscalQuarter = function (input) {
    if (this.$utils().u(input)) return structureOf(requireContext(this), this.valueOf(), this.$u).quarter
    if (!Number.isInteger(input) || input < 1 || input > 4) {
      throw new Error('fiscal445: fiscal quarter must be an integer between 1 and 4')
    }
    const ctx = requireContext(this)
    const cur = structureOf(ctx, this.valueOf(), this.$u)
    return this.add((input - cur.quarter) * 3, FM)
  }

  // 1-based fiscal month (1..12).
  proto.fiscalMonth = function (input) {
    if (this.$utils().u(input)) return structureOf(requireContext(this), this.valueOf(), this.$u).month + 1
    const ctx = requireContext(this)
    const cur = structureOf(ctx, this.valueOf(), this.$u)
    const targetMonth = input - 1
    if (!Number.isInteger(targetMonth) || targetMonth < 0 || targetMonth > 11) {
      throw new Error('fiscal445: fiscal month must be an integer between 1 and 12')
    }
    return wrapFiscal(this, positionToMs(ctx, cur.yearIndex, targetMonth, cur.weekInMonth, cur.weekday, this.$u), true)
  }

  // 1-based fiscal week within the fiscal year (1..52/53).
  proto.fiscalWeek = function (input) {
    if (this.$utils().u(input)) return structureOf(requireContext(this), this.valueOf(), this.$u).week + 1
    const ctx = requireContext(this)
    const cur = structureOf(ctx, this.valueOf(), this.$u)
    const targetWeek = input - 1
    if (!Number.isInteger(targetWeek) || targetWeek < 0 || targetWeek >= cur.weeksInYear) {
      throw new Error(`fiscal445: fiscal week must be an integer between 1 and ${cur.weeksInYear} in this fiscal year`)
    }
    return wrapFiscal(this, addDays(ctx.starts[cur.yearIndex], targetWeek * 7 + cur.weekday, this.$u), true)
  }

  proto.fiscalWeekday = function () {
    return structureOf(requireContext(this), this.valueOf(), this.$u).weekday
  }

  proto.fiscalWeekInMonth = function () {
    return structureOf(requireContext(this), this.valueOf(), this.$u).weekInMonth + 1
  }

  proto.fiscalWeeksInYear = function () {
    const ctx = requireContext(this)
    return structureOf(ctx, this.valueOf(), this.$u).weeksInYear
  }

  proto.fiscalWeeksInMonth = function () {
    const ctx = requireContext(this)
    const cur = structureOf(ctx, this.valueOf(), this.$u)
    return weeksInFiscalMonth(ctx, cur.yearIndex, cur.month)
  }

  const oldAdd = proto.add
  proto.add = function (number, units) {
    const n = Number(number)
    const unit = this.$utils().p(units)
    const ctx = getContext(this)
    if (!ctx) return oldAdd.bind(this)(number, units)
    const cur = structureOf(ctx, this.valueOf(), this.$u)
    let nextMs
    switch (unit) {
      case FW:
        nextMs = addDays(midnightOf(this.valueOf(), this.$u), n * 7, this.$u)
        break
      case FM: {
        let yearIndex = cur.yearIndex + Math.floor((cur.month + n) / 12)
        let month = (cur.month + n) % 12
        if (month < 0) { month += 12; yearIndex -= 1 }
        if (yearIndex < 0 || yearIndex >= ctx.starts.length - 1) {
          throw new Error('fiscal445: target fiscal year is outside the supplied table')
        }
        nextMs = positionToMs(ctx, yearIndex, month, cur.weekInMonth, cur.weekday, this.$u)
        break
      }
      case FQ:
        return this.add(n * 3, FM)
      case FY: {
        const yearIndex = cur.yearIndex + n
        if (yearIndex < 0 || yearIndex >= ctx.starts.length - 1) {
          throw new Error('fiscal445: target fiscal year is outside the supplied table')
        }
        nextMs = positionToMs(ctx, yearIndex, cur.month, cur.weekInMonth, cur.weekday, this.$u)
        break
      }
      default:
        return oldAdd.bind(this)(number, units)
    }
    return wrapFiscal(this, nextMs, true)
  }

  const oldStartOf = proto.startOf
  proto.startOf = function (units, startOf) {
    const utils = this.$utils()
    const isStartOf = !utils.u(startOf) ? startOf : true
    const unit = utils.p(units)
    const ctx = getContext(this)
    if (!ctx) return oldStartOf.bind(this)(units, startOf)
    const cur = structureOf(ctx, this.valueOf(), this.$u)
    let ms
    switch (unit) {
      case FW:
        ms = addDays(ctx.starts[cur.yearIndex], cur.week * 7, this.$u)
        if (!isStartOf) ms = addDays(ms, 7, this.$u) - 1
        break
      case FM: {
        ms = addDays(ctx.starts[cur.yearIndex], CUM_WEEKS[cur.month] * 7, this.$u)
        if (!isStartOf) {
          ms = addDays(ms, weeksInFiscalMonth(ctx, cur.yearIndex, cur.month) * 7, this.$u) - 1
        }
        break
      }
      case FQ: {
        const qMonth = (cur.quarter - 1) * 3
        ms = addDays(ctx.starts[cur.yearIndex], CUM_WEEKS[qMonth] * 7, this.$u)
        if (!isStartOf) {
          const span = CUM_WEEKS[qMonth + 2]
            + weeksInFiscalMonth(ctx, cur.yearIndex, qMonth + 2) - CUM_WEEKS[qMonth]
          ms = addDays(ms, span * 7, this.$u) - 1
        }
        break
      }
      case FY:
        ms = ctx.starts[cur.yearIndex]
        if (!isStartOf) ms = ctx.starts[cur.yearIndex + 1] - 1
        break
      default:
        return oldStartOf.bind(this)(units, startOf)
    }
    return wrapFiscal(this, ms)
  }

  const oldDiff = proto.diff
  proto.diff = function (input, units, float) {
    const unit = this.$utils().p(units)
    const fiscalUnit = unit === FY || unit === FQ || unit === FM || unit === FW
    if (!fiscalUnit) return oldDiff.bind(this)(input, units, float)
    const ctx = getContext(this)
    if (!ctx) {
      throw new Error('fiscal445: fiscal unit diff requires both instances to carry the same fiscal context')
    }
    const that = dayjs(input)
    if (!sameContext(this, that)) {
      throw new Error('fiscal445: cannot diff fiscal units between instances with different fiscal contexts')
    }
    let result
    switch (unit) {
      case FW:
        result = diffDays(this.valueOf(), that.valueOf(), this.$u) / 7
        break
      case FM:
        result = diffMonths(ctx, this.valueOf(), that.valueOf(), this.$u)
        break
      case FQ:
        result = diffMonths(ctx, this.valueOf(), that.valueOf(), this.$u) / 3
        break
      case FY:
        result = diffMonths(ctx, this.valueOf(), that.valueOf(), this.$u) / 12
        break
      default:
        result = 0
    }
    return float ? result : this.$utils().a(result)
  }

  const oldFormat = proto.format
  const FISCAL_TOKENS = /\[([^\]]+)]|FY|FQ|FMM|FM|FWW|FW/g
  const HAS_FISCAL_TOKENS = /FY|FQ|FMM|FM|FWW|FW/
  proto.format = function (formatStr) {
    const ctx = getContext(this)
    if (!ctx || !formatStr || !HAS_FISCAL_TOKENS.test(formatStr)) {
      return oldFormat.call(this, formatStr)
    }
    const s = structureOf(ctx, this.valueOf(), this.$u)
    const pad = (n) => this.$utils().s(n, 2, '0')
    const replaced = formatStr.replace(FISCAL_TOKENS, (match, escaped) => {
      if (escaped !== undefined) return match
      switch (match) {
        case 'FY': return this.$utils().s(s.year, 4, '0')
        case 'FQ': return String(s.quarter)
        case 'FMM': return pad(s.month + 1)
        case 'FM': return String(s.month + 1)
        case 'FWW': return pad(s.week + 1)
        case 'FW': return String(s.week + 1)
        default: return match
      }
    })
    return oldFormat.call(this, replaced)
  }
}
