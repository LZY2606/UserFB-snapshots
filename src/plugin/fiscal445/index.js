// Opt-in fiscal 4-4-5 calendar plugin for Day.js.
//
// Usage (the year table is per context and is never a process global):
//
//   import dayjs from 'dayjs'
//   import customParseFormat from 'dayjs/plugin/customParseFormat'
//   import fiscal445 from 'dayjs/plugin/fiscal445'
//
//   dayjs.extend(customParseFormat)
//   dayjs.extend(fiscal445)
//
//   const retail = dayjs.fiscal445.createContext({
//     years: [2024, 2025, 2026, 2027, 2028, 2029], // labels aligned with starts
//     starts: ['2024-09-30', '2025-09-29', '2026-10-05', '2027-10-04', '2028-10-02', '2029-10-01']
//   })
//
//   retail.dayjs('2026-09-28').fiscalWeek()      // 53 (the extra week of a 371-day year)
//   dayjs('2026-09-28', 'FY/FQ/FM/FW', retail)  // context supplied per call
//   d.add(1, 'fiscalMonth').startOf('fiscalQuarter')
//   a.diff(b, 'fiscalMonth')                     // integer, clamp-aware
//
// The plugin adds fiscalYear/fiscalQuarter/fiscalMonth/fiscalWeek reads and
// setters, startOf/endOf support, add and integer diff. Fiscal context survives
// clone(), locale() and ordinary calendar arithmetic; fiscal diff between
// instances of two different contexts is rejected. Plain Gregorian units are
// untouched.

import * as C from '../../constant'
import U from '../../utils'
import {
  Fiscal445Context,
  isFiscalContext,
  normalizeFiscalUnit,
  resolveFiscalContext,
  contextFromSpec,
  partsFromDayIndex
} from './context'

export {
  Fiscal445Context,
  isFiscalContext,
  normalizeFiscalUnit,
  resolveFiscalContext
} from './context'

const FISCAL_METHOD = {
  year: 'fiscalYear',
  quarter: 'fiscalQuarter',
  month: 'fiscalMonth',
  week: 'fiscalWeek'
}

// Fiscal format markers shared with customParseFormat's tokenizer/parser.
// Longest variants must stay first in the regex alternation.
const FISCAL_FORMAT_RE = /\[([^\]]+)]|FYYYY|FYY|FY|FQQ|FQ|FMM|FM|FWW|FW|fyyyy|fyy|fy|fqq|fq|fmm|fm|fww|fw/g
const FISCAL_TOKEN_DETECT_RE = /F(?:YYYY|YY|Y|QQ|Q|MM|M|WW|W)|f(?:yyyy|yy|y|qq|q|mm|m|ww|w)/

const pad = (value, length) => U.s(value, length, '0')

const renderFiscalToken = (token, loc) => {
  switch (token) {
    case 'FY':
    case 'fy':
      return String(loc.fiscalYear)
    case 'FYY':
    case 'fyy':
      return pad(String(loc.fiscalYear).slice(-2), 2)
    case 'FYYYY':
    case 'fyyyy':
      return pad(loc.fiscalYear, 4)
    case 'FQ':
    case 'fq':
      return String(loc.quarter)
    case 'FQQ':
    case 'fqq':
      return pad(loc.quarter, 2)
    case 'FM':
    case 'fm':
      return String(loc.month)
    case 'FMM':
    case 'fmm':
      return pad(loc.month, 2)
    case 'FW':
    case 'fw':
      return String(loc.weekOfYear)
    case 'FWW':
    case 'fww':
      return pad(loc.weekOfYear, 2)
    default:
      return token
  }
}

const getContext = (instance) => resolveFiscalContext(instance)

const attachContext = (instance, ctx) => {
  instance.$fiscal = ctx
  instance.$x = instance.$x || {}
  instance.$x.fiscal445 = ctx
  return instance
}

// Find a context (or a raw table spec to build one from) on a construction
// config / arguments bag. Never installs anything globally.
const contextForConstruction = (cfg, args, dayjsFactory) => {
  const existing = resolveFiscalContext(null, cfg, args)
  if (existing) return existing
  if (cfg && typeof cfg === 'object' && !Array.isArray(cfg)) {
    const specContext = contextFromSpec(cfg)
    if (specContext) return specContext
  }
  if (args && typeof args.length === 'number') {
    for (let i = 0; i < args.length; i += 1) {
      const arg = args[i]
      if (arg && typeof arg === 'object' && !isFiscalContext(arg) && !Array.isArray(arg)) {
        const specContext = contextFromSpec(arg)
        if (specContext) return specContext
      }
    }
  }
  return null
}

export default (option, Dayjs, dayjsFactory) => {
  const proto = Dayjs.prototype

  // ---- Per-context factory on the dayjs function -------------------------
  const createContext = (options, meta) => {
    let spec = options
    if (Array.isArray(options) && meta) {
      spec = { starts: options, years: meta }
    }
    return new Fiscal445Context(spec)
  }
  dayjsFactory.fiscal445 = createContext
  dayjsFactory.fiscal445.createContext = createContext
  dayjsFactory.fiscal445.create = createContext
  dayjsFactory.fiscal445.context = createContext
  dayjsFactory.fiscal445.Context = Fiscal445Context
  dayjsFactory.fiscal445.isContext = isFiscalContext

  // Explicit accessor for the per-instance fiscal context (also carried in $x).
  proto.fiscalContext = function fiscalContext() {
    return getContext(this)
  }

  // ---- Keep the context attached through every construction --------------
  // The core wrapper builds new instances with `x: instance.$x`, so the
  // context also rides along in $x; this hook covers config/argument-supplied
  // contexts and direct `dayjs(date, context)` constructions.
  const oldParse = proto.parse
  proto.parse = function fiscalParse(cfg) {
    let ctx = getContext(this)
    if (!ctx) ctx = contextForConstruction(cfg, cfg && cfg.args, dayjsFactory)
    if (ctx) attachContext(this, ctx)
    oldParse.call(this, cfg)
    if (ctx) attachContext(this, ctx)
  }

  // ---- Reads (and getter/setter style writes) ----------------------------
  const fiscalAccessor = (unit) => function fiscalAccessor(input) {
    const ctx = getContext(this)
    if (!ctx) {
      throw new Error('fiscal445: this Day.js instance has no fiscal context; build one with dayjs.fiscal445({ starts })')
    }
    const loc = ctx.locate(this)
    if (U.u(input)) {
      if (unit === 'year') return loc.fiscalYear
      if (unit === 'quarter') return loc.quarter
      if (unit === 'month') return loc.month
      return loc.weekOfYear
    }
    const target = Number(input)
    if (!Number.isInteger(target)) {
      throw new Error(`fiscal445: ${FISCAL_METHOD[unit]} expects an integer`)
    }
    if (unit === 'year') {
      const targetYear = ctx.yearByLabel(target)
      return this.add(targetYear.index - loc.yi, 'fiscalYear')
    }
    if (unit === 'quarter') {
      if (target < 1 || target > 4) throw new Error('fiscal445: fiscalQuarter must be 1..4')
      return this.add(target - loc.quarter, 'fiscalQuarter')
    }
    if (unit === 'month') {
      if (target < 1 || target > 12) throw new Error('fiscal445: fiscalMonth must be 1..12')
      return this.add(target - loc.month, 'fiscalMonth')
    }
    const maxWeek = loc.y.weeks || 52
    if (target < 1 || target > maxWeek) {
      throw new Error(`fiscal445: fiscalWeek must be 1..${maxWeek} for fiscal year ${loc.fiscalYear}`)
    }
    return this.add(target - loc.weekOfYear, 'fiscalWeek')
  }

  proto.fiscalYear = fiscalAccessor('year')
  proto.fiscalQuarter = fiscalAccessor('quarter')
  proto.fiscalMonth = fiscalAccessor('month')
  proto.fiscalWeek = fiscalAccessor('week')
  // Lowercase aliases so core `get('fiscalYear')` style dispatch also resolves.
  proto.fiscalyear = proto.fiscalYear
  proto.fiscalquarter = proto.fiscalQuarter
  proto.fiscalmonth = proto.fiscalMonth
  proto.fiscalweek = proto.fiscalWeek

  const oldGet = proto.get
  proto.get = function getWithFiscal(unit) {
    const fiscalUnit = normalizeFiscalUnit(unit)
    if (fiscalUnit) return this[FISCAL_METHOD[fiscalUnit]]()
    return oldGet.call(this, unit)
  }

  const oldSet = proto.set
  proto.set = function setWithFiscal(unit, value) {
    const fiscalUnit = normalizeFiscalUnit(unit)
    if (fiscalUnit) return this[FISCAL_METHOD[fiscalUnit]](value)
    return oldSet.call(this, unit, value)
  }

  // ---- add ----------------------------------------------------------------
  const oldAdd = proto.add
  proto.add = function addFiscal(number, units) {
    const fiscalUnit = normalizeFiscalUnit(units)
    if (!fiscalUnit) return oldAdd.call(this, number, units)
    const ctx = getContext(this)
    if (!ctx) {
      throw new Error('fiscal445: cannot add fiscal units to an instance without a fiscal context')
    }
    const loc = ctx.locate(this)
    const targetDayIndex = ctx.shiftUnitDayIndex(loc, fiscalUnit, number)
    const parts = partsFromDayIndex(targetDayIndex)
    // Preserve wall-clock time, as core add does for date units.
    const targetDate = new Date(
      parts.y, parts.m, parts.d,
      this.$H, this.$m, this.$s, this.$ms
    )
    return U.w(targetDate, this)
  }

  // ---- startOf / endOf ----------------------------------------------------
  const oldStartOf = proto.startOf
  proto.startOf = function startOfFiscal(units, startOf) {
    const fiscalUnit = normalizeFiscalUnit(units)
    if (!fiscalUnit) return oldStartOf.call(this, units, startOf)
    const ctx = getContext(this)
    if (!ctx) {
      throw new Error('fiscal445: cannot use startOf with a fiscal unit without a fiscal context')
    }
    const isStart = U.u(startOf) ? true : !!startOf
    const dayIndex = ctx.boundaryDayIndex(this, fiscalUnit, isStart)
    const parts = partsFromDayIndex(dayIndex)
    const boundaryDate = isStart
      ? new Date(parts.y, parts.m, parts.d, 0, 0, 0, 0)
      : new Date(parts.y, parts.m, parts.d, 23, 59, 59, 999)
    return U.w(boundaryDate, this)
  }

  // ---- integer diff, with cross-context rejection ------------------------
  const oldDiff = proto.diff
  proto.diff = function diffFiscal(input, units, float) {
    const fiscalUnit = normalizeFiscalUnit(units)
    if (!fiscalUnit) return oldDiff.call(this, input, units, float)

    const ctxA = getContext(this)
    if (!ctxA) {
      throw new Error('fiscal445: this instance has no fiscal context; fiscal unit diff requires a fiscal calendar')
    }
    const other = dayjsFactory(input)
    const ctxB = getContext(other)
    if (!ctxB) {
      throw new Error('fiscal445: the other instance has no fiscal context; pass a fiscal-context instance for fiscal diff')
    }
    if (ctxA !== ctxB) {
      throw new Error('fiscal445: refusing fiscal-unit diff between instances of different fiscal contexts; the two enterprise calendars are distinct')
    }
    return ctxA.diff(this, other, fiscalUnit, float)
  }

  // ---- formatting of fiscal markers --------------------------------------
  const oldFormat = proto.format
  proto.format = function formatFiscal(formatStr) {
    const format = formatStr || C.FORMAT_DEFAULT
    if (!this.isValid() || !FISCAL_TOKEN_DETECT_RE.test(format)) {
      return oldFormat.call(this, formatStr)
    }
    const ctx = getContext(this)
    if (!ctx) return oldFormat.call(this, formatStr)
    const loc = ctx.locate(this)
    const withFiscalValues = format.replace(FISCAL_FORMAT_RE, (match, bracketed) => {
      if (bracketed !== undefined) return match // [literal] blocks stay literal
      return renderFiscalToken(match, loc)
    })
    return oldFormat.call(this, withFiscalValues)
  }
}
