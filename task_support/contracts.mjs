// Fiscal 4-4-5 plugin regression contracts.
//
// Runner: node --import ./task_support/loader.mjs ./task_support/run-contracts.mjs
//
// This suite drives TWO coexisting enterprise calendars built from explicit
// start-date tables (no system clock, no process-global year table) and checks
// the numeric fiscal coordinates, 52/53-week transitions, clamp-aware month
// arithmetic and symmetric integer diffs, context propagation through
// clone/locale/ordinary operations, cross-context rejection, and the
// customParseFormat fiscal marker parse/format behaviour.

import dayjs from '../src/index.js'
import customParseFormat from '../src/plugin/customParseFormat/index.js'
import fiscal445, { isFiscalContext } from '../src/plugin/fiscal445/index.js'

dayjs.extend(customParseFormat)
dayjs.extend(fiscal445)

// Enterprise A ("Acme"): fiscal weeks start on Monday. FY2025 is a 371-day
// (53-week) year: the gap from 2025-09-29 to 2026-10-05 is 371 days.
const A_YEARS = [2023, 2024, 2025, 2026, 2027, 2028, 2029]
const A_STARTS = [
  '2023-10-02', // Mon
  '2024-09-30', // Mon (gap 364)
  '2025-09-29', // Mon (gap 364)
  '2026-10-05', // Mon (gap 371 -> FY2025 has week 53)
  '2027-10-04', // Mon (gap 364)
  '2028-10-02', // Mon (gap 364)
  '2029-10-01' // Mon (gap 364, trailing boundary)
]

// Enterprise B ("Globex"): fiscal weeks start on Sunday, and its 53-week
// years are FY2024 and FY2027 - a different leap-week placement from A.
const B_YEARS = [2024, 2025, 2026, 2027, 2028, 2029, 2030]
const B_STARTS = [
  '2024-01-07', // Sun
  '2025-01-12', // Sun (gap 371 -> FY2024 has week 53)
  '2026-01-11', // Sun (gap 364)
  '2027-01-10', // Sun (gap 364)
  '2028-01-16', // Sun (gap 371 -> FY2027 has week 53)
  '2029-01-14', // Sun (gap 364)
  '2030-01-13' // Sun (gap 364, trailing boundary)
]

const calA = dayjs.fiscal445.createContext({ years: A_YEARS, starts: A_STARTS })
const calB = dayjs.fiscal445.createContext({ years: B_YEARS, starts: B_STARTS })

const A = (value) => dayjs(value, 'YYYY-MM-DD', calA)
const B = (value) => dayjs(value, 'YYYY-MM-DD', calB)

export default async function contracts({ assert, check }) {
  const eq = (actual, expected, message) => assert.equal(actual, expected, message)
  const ok = (value, message) => assert.ok(value, message)
  const throws = (fn, matcher, message) => assert.throws(fn, matcher, message)

  // -------------------------------------------------------------------------
  // 1. Context construction and the 364/371-day validation rule
  // -------------------------------------------------------------------------
  ok(typeof dayjs.fiscal445 === 'function', 'fiscal445 factory is exposed on dayjs')
  ok(typeof dayjs.fiscal445.createContext === 'function', 'createContext is available')
  ok(isFiscalContext(calA) && isFiscalContext(calB), 'both calendars are fiscal contexts')
  check(calA !== calB && calA.id !== calB.id, 'the two enterprise contexts are distinct objects')

  throws(
    () => dayjs.fiscal445({ starts: ['2024-01-01', '2024-02-01'] }),
    /364 or 371/,
    'a 31-day gap is rejected at context construction'
  )
  throws(
    () => dayjs.fiscal445({ starts: ['2023-01-01', '2024-01-01'] }),
    /364 or 371/,
    'a 365-day gap is rejected'
  )
  throws(
    () => dayjs.fiscal445({ starts: ['2024-01-01', '2025-01-01'] }),
    /364 or 371/,
    'a 366-day (leap-year) gap is rejected'
  )
  throws(
    () => dayjs.fiscal445({ starts: ['2025-01-01', '2024-01-01'] }),
    /364 or 371/,
    'descending starts are rejected'
  )
  throws(
    () => dayjs.fiscal445({ starts: ['not-a-date', '2025-01-01'] }),
    /invalid fiscalYearStart/,
    'an unparsable start date is rejected'
  )
  throws(() => dayjs.fiscal445({}), /required/, 'an empty options object is rejected')
  throws(() => dayjs.fiscal445([]), /required/, 'an empty table is rejected')
  throws(
    () => dayjs.fiscal445({ years: [2024, 2024], starts: ['2023-01-02', '2024-01-01'] }),
    /duplicate fiscal year label/,
    'duplicate fiscal year labels are rejected'
  )

  // Exactly 364 and exactly 371 gaps are accepted; the 371 table yields week 53.
  const cal364 = dayjs.fiscal445({ starts: ['2023-01-02', '2024-01-01'] })
  eq(dayjs('2024-01-01', 'YYYY-MM-DD', cal364).fiscalWeek(), 1, 'a 364-day table starts week 1 at the boundary')
  const cal371 = dayjs.fiscal445({ years: [2024], starts: ['2024-01-07', '2025-01-12'] })
  eq(dayjs('2025-01-05', 'YYYY-MM-DD', cal371).fiscalWeek(), 53, 'a 371-day table contains week 53')
  eq(dayjs('2025-01-05', 'YYYY-MM-DD', cal371).fiscalMonth(), 12, 'the extra week belongs to the last fiscal month')

  // The table is never stored as a process-global default.
  eq(dayjs.fiscal445.starts, undefined, 'no global fiscal start table is attached to dayjs')
  eq(dayjs('2026-09-28').$fiscal, undefined, 'a plain instance carries no fiscal context')
  dayjs.extend(fiscal445) // idempotent opt-in
  ok(dayjs('2026-09-28', 'YYYY-MM-DD', calA).fiscalYear() === 2025, 're-extending the plugin is a no-op')

  // -------------------------------------------------------------------------
  // 2. Calendar A: 52/53-week year transition and unit reads
  // -------------------------------------------------------------------------
  eq(A('2024-09-30').format('FY/FQ/FM/FW'), '2024/1/1/1', 'A: FY2024 opening day is 2024/1/1/1')
  eq(A('2025-09-29').format('FY/FQ/FM/FW'), '2025/1/1/1', 'A: FY2025 opening day is 2025/1/1/1')
  eq(A('2025-09-28').format('FY/FQ/FM/FW'), '2024/4/12/52', 'A: last day of the 52-week FY2024 is week 52 month 12')

  eq(A('2026-09-21').format('FY/FQ/FM/FW'), '2025/4/12/52', 'A: Monday of week 52 in the 53-week FY2025')
  eq(A('2026-09-27').format('FY/FQ/FM/FW'), '2025/4/12/52', 'A: Sunday closing week 52')
  eq(A('2026-09-28').format('FY/FQ/FM/FW'), '2025/4/12/53', 'A: 2026-09-28 is the extra week 53')
  eq(A('2026-09-30').format('FY/FQ/FM/FW'), '2025/4/12/53', 'A: Wednesday inside week 53')
  eq(A('2026-10-04').format('FY/FQ/FM/FW'), '2025/4/12/53', 'A: 2026-10-04 closes week 53 / FY2025')
  eq(A('2026-10-05').format('FY/FQ/FM/FW'), '2026/1/1/1', 'A: 2026-10-05 switches to FY2026 week 1')

  eq(A('2026-09-28').fiscalYear(), 2025, 'A fiscalYear read')
  eq(A('2026-09-28').fiscalQuarter(), 4, 'A fiscalQuarter read')
  eq(A('2026-09-28').fiscalMonth(), 12, 'A fiscalMonth read (extra week stays in month 12)')
  eq(A('2026-09-28').fiscalWeek(), 53, 'A fiscalWeek read is 53')

  // startOf / endOf for every fiscal unit around the 53-week boundary.
  eq(A('2026-09-28').startOf('fiscalYear').format('YYYY-MM-DD HH:mm:ss.SSS'), '2025-09-29 00:00:00.000', 'A startOf fiscalYear')
  eq(A('2026-09-28').endOf('fiscalYear').format('YYYY-MM-DD HH:mm:ss.SSS'), '2026-10-04 23:59:59.999', 'A endOf fiscalYear (371-day year)')
  eq(A('2026-09-28').startOf('fiscalQuarter').format('YYYY-MM-DD'), '2026-06-29', 'A startOf fiscalQuarter Q4 = month 10 start')
  eq(A('2026-09-28').endOf('fiscalQuarter').format('YYYY-MM-DD'), '2026-10-04', 'A endOf fiscalQuarter absorbs week 53')
  eq(A('2026-09-28').startOf('fiscalMonth').format('YYYY-MM-DD'), '2026-08-24', 'A startOf fiscalMonth 12')
  eq(A('2026-09-28').endOf('fiscalMonth').format('YYYY-MM-DD'), '2026-10-04', 'A endOf fiscalMonth 12 is the week-53 end')
  eq(A('2026-09-30').startOf('fiscalWeek').format('YYYY-MM-DD'), '2026-09-28', 'A startOf fiscalWeek is the Monday anchor')
  eq(A('2026-09-30').endOf('fiscalWeek').format('YYYY-MM-DD'), '2026-10-04', 'A endOf fiscalWeek is Sunday')

  // A normal 52-week quarter/month boundary for contrast.
  eq(A('2024-12-28').startOf('fiscalMonth').format('YYYY-MM-DD'), '2024-11-25', 'A: 4-4-5 month 3 starts 2024-11-25 (5 weeks)')
  eq(A('2024-12-28').endOf('fiscalMonth').format('YYYY-MM-DD'), '2024-12-29', 'A: month 3 (5 weeks) ends 2024-12-29')
  eq(A('2024-12-28').startOf('fiscalWeek').format('YYYY-MM-DD'), '2024-12-23', 'A: week 13 starts 2024-12-23')
  eq(A('2024-12-28').endOf('fiscalWeek').format('YYYY-MM-DD'), '2024-12-29', 'A: week 13 ends 2024-12-29')
  eq(A('2024-09-30').endOf('fiscalYear').format('YYYY-MM-DD'), '2025-09-28', 'A: FY2024 (364 days) ends the day before the next start')
  eq(A('2026-10-05').endOf('fiscalYear').format('YYYY-MM-DD'), '2027-10-03', 'A: FY2026 (364 days) ends 2027-10-03')

  // -------------------------------------------------------------------------
  // 3. Calendar B: Sunday-anchored weeks and its own 53-week placements
  // -------------------------------------------------------------------------
  eq(B('2024-01-07').format('FY/FQ/FM/FW'), '2024/1/1/1', 'B: FY2024 opening Sunday')
  eq(B('2024-01-07').endOf('fiscalYear').format('YYYY-MM-DD'), '2025-01-11', 'B: FY2024 is a 371-day year ending 2025-01-11')
  eq(B('2025-01-05').format('FY/FQ/FM/FW'), '2024/4/12/53', 'B: the extra week of FY2024 starts 2025-01-05')
  eq(B('2025-01-08').format('FY/FQ/FM/FW'), '2024/4/12/53', 'B: 2025-01-08 is inside B week 53')
  eq(B('2025-01-11').format('FY/FQ/FM/FW'), '2024/4/12/53', 'B: 2025-01-11 is the last day of B week 53')
  eq(B('2025-01-12').format('FY/FQ/FM/FW'), '2025/1/1/1', 'B: 2025-01-12 switches to B FY2025 week 1')
  eq(B('2025-01-05').startOf('fiscalMonth').format('YYYY-MM-DD'), '2024-12-01', 'B: month 12 starts 2024-12-01')
  eq(B('2025-01-05').endOf('fiscalQuarter').format('YYYY-MM-DD'), '2025-01-11', 'B: Q4 ends with the 53rd week')

  eq(B('2027-01-09').format('FY/FQ/FM/FW'), '2026/4/12/52', 'B: FY2026 is a 52-week year ending 2027-01-09')
  eq(B('2027-01-10').format('FY/FQ/FM/FW'), '2027/1/1/1', 'B: FY2027 opens 2027-01-10')
  eq(B('2028-01-09').format('FY/FQ/FM/FW'), '2027/4/12/53', 'B: FY2027 (371 days) has week 53 starting 2028-01-09')
  eq(B('2028-01-15').format('FY/FQ/FM/FW'), '2027/4/12/53', 'B: B week 53 ends 2028-01-15')
  eq(B('2028-01-16').format('FY/FQ/FM/FW'), '2028/1/1/1', 'B: 2028-01-16 switches to B FY2028 week 1')
  eq(B('2028-01-09').startOf('fiscalWeek').format('YYYY-MM-DD'), '2028-01-09', 'B week start is Sunday')
  eq(B('2028-01-09').endOf('fiscalWeek').format('YYYY-MM-DD'), '2028-01-15', 'B week end is Saturday')

  // -------------------------------------------------------------------------
  // 4. Two enterprise calendars coexist without polluting each other
  // -------------------------------------------------------------------------
  const contrast = [
    [calA, '2025-01-08', '2024/2/4/15'],
    [calB, '2025-01-08', '2024/4/12/53'],
    [calA, '2026-09-28', '2025/4/12/53'],
    [calB, '2026-09-28', '2026/3/9/38'],
    [calA, '2024-11-18', '2024/1/2/8'],
    [calB, '2024-11-18', '2024/4/11/46']
  ]
  contrast.forEach(([ctx, value, expected]) => {
    const d = dayjs(value, 'YYYY-MM-DD', ctx)
    eq(d.format('FY/FQ/FM/FW'), expected, `same Gregorian date ${value} in ${ctx.id} gives ${expected}`)
    eq(d.$fiscal, ctx, 'each instance keeps its own context reference')
  })

  const aJan8 = A('2025-01-08')
  const bJan8 = B('2025-01-08')
  ;['fiscalYear', 'fiscalQuarter', 'fiscalMonth', 'fiscalWeek'].forEach((unit) => {
    throws(
      () => aJan8.diff(bJan8, unit),
      /different fiscal contexts/,
      `fiscal ${unit} diff across calA/calB is rejected`
    )
    throws(
      () => bJan8.diff(aJan8, unit),
      /different fiscal contexts/,
      `reverse fiscal ${unit} diff across calB/calA is rejected`
    )
  })
  throws(
    () => A('2026-09-28').diff('2026-09-28', 'fiscalMonth'),
    /no fiscal context/,
    'fiscal diff against a contextless date is rejected'
  )

  // A separately constructed context with the same table data is still a
  // different context and must not be diffable against calA instances.
  const calATwin = dayjs.fiscal445.createContext({ years: [2024, 2025], starts: ['2024-09-30', '2025-09-29'] })
  throws(
    () => A('2024-10-01').diff(dayjs('2024-10-01', 'YYYY-MM-DD', calATwin), 'fiscalMonth'),
    /different fiscal contexts/,
    'equal tables in distinct contexts are still distinct contexts'
  )

  // -------------------------------------------------------------------------
  // 5. Month arithmetic: preserve week-in-month + weekday, clamp short months
  // -------------------------------------------------------------------------
  // 2024-11-23 is Saturday in the 4th (last) week of the 4-week month 2.
  const m2Sat = A('2024-11-23')
  eq(m2Sat.fiscalMonth(), 2, 'source is fiscal month 2')
  eq(m2Sat.day(), 6, 'source weekday is Saturday')
  eq(m2Sat.diff(m2Sat.startOf('fiscalMonth'), 'day'), 26, 'source sits at day offset 26 = 4th week, same Saturday')
  eq(m2Sat.startOf('fiscalMonth').format('YYYY-MM-DD'), '2024-10-28', 'month 2 starts 2024-10-28')

  // +1 month lands in the 5-week month 3 at the SAME 4th week / Saturday
  // (no clamp needed because week 4 exists there).
  const intoFiveWeek = m2Sat.add(1, 'fiscalMonth')
  eq(intoFiveWeek.format('YYYY-MM-DD'), '2024-12-21', '4-week month week-4 Saturday + 1 month = 2024-12-21')
  eq(intoFiveWeek.fiscalMonth(), 3, 'target is fiscal month 3')
  eq(intoFiveWeek.day(), 6, 'weekday (Saturday) preserved')
  eq(intoFiveWeek.diff(intoFiveWeek.startOf('fiscalMonth'), 'day'), 26, 'week-in-month position preserved (4th week)')

  // 4-week-month <-> 5-week-month round trip is exact for shared positions.
  eq(intoFiveWeek.add(-1, 'fiscalMonth').format('YYYY-MM-DD'), '2024-11-23', '4w -> 5w -> 4w round trip returns the original date')
  eq(m2Sat.add(1, 'fiscalMonth').add(-1, 'fiscalMonth').valueOf(), m2Sat.valueOf(), 'round trip preserves the instant')

  // Clamp case: 2024-12-28 is Saturday of the 5th week of the 5-week month 3.
  const fifthWeekSat = A('2024-12-28')
  eq(fifthWeekSat.diff(fifthWeekSat.startOf('fiscalMonth'), 'day'), 33, 'source is offset 33 = 5th week Saturday')
  const clamped = fifthWeekSat.add(1, 'fiscalMonth')
  eq(clamped.format('YYYY-MM-DD'), '2025-01-25', '5th-week date into a 4-week month clamps to the last week same weekday')
  eq(clamped.fiscalMonth(), 4, 'clamped target is fiscal month 4')
  eq(clamped.day(), 6, 'clamp keeps Saturday')
  eq(clamped.diff(clamped.startOf('fiscalMonth'), 'day'), 26, 'clamped position is the 4th (last) week of month 4')
  eq(clamped.startOf('fiscalMonth').format('YYYY-MM-DD'), '2024-12-30', 'month 4 starts 2024-12-30')

  // The clamp rule drives integer diff and negative direction matches positive.
  eq(clamped.diff(fifthWeekSat, 'fiscalMonth'), 1, 'clamped projection is one fiscal month after the 5th-week source')
  eq(fifthWeekSat.diff(clamped, 'fiscalMonth'), -1, 'negative fiscal month diff is the exact opposite')

  // Exact month-boundary distances are symmetric in both directions.
  const m1Start = A('2024-09-30')
  const m4Start = A('2024-12-30')
  eq(m4Start.diff(m1Start, 'fiscalMonth'), 3, 'three fiscal months forward (boundary anchors)')
  eq(m1Start.diff(m4Start, 'fiscalMonth'), -3, 'three fiscal months backward matches')
  eq(m1Start.add(3, 'fiscalMonth').format('YYYY-MM-DD'), '2024-12-30', 'add +3 fiscalMonth reaches month 4 start')
  eq(m4Start.add(-3, 'fiscalMonth').format('YYYY-MM-DD'), '2024-09-30', 'add -3 fiscalMonth returns to month 1 start')

  // Sub-month position truncation is symmetric too.
  const dec30 = A('2024-12-30')
  eq(dec30.diff(fifthWeekSat, 'fiscalMonth'), 0, '2 days across a clamped anchor count as 0 complete months')
  eq(fifthWeekSat.diff(dec30, 'fiscalMonth'), 0, 'reverse direction is also 0')

  // Symmetry sweep over fixed pairs for month and week integer diffs.
  const symmetryPairs = [
    ['2024-11-23', '2024-12-28'],
    ['2025-01-08', '2024-12-28'],
    ['2026-09-28', '2026-09-21'],
    ['2026-10-05', '2026-09-28'],
    ['2024-12-30', '2025-01-25']
  ]
  symmetryPairs.forEach(([later, earlier]) => {
    const a = A(later)
    const b = A(earlier)
    // `===` treats +0 and -0 as equal; the integer diff itself is canonical +0.
    check(
      a.diff(b, 'fiscalMonth') === -b.diff(a, 'fiscalMonth'),
      `fiscalMonth diff symmetry ${later} vs ${earlier}`
    )
    check(
      a.diff(b, 'fiscalWeek') === -b.diff(a, 'fiscalWeek'),
      `fiscalWeek diff symmetry ${later} vs ${earlier}`
    )
    ok(Number.isInteger(a.diff(b, 'fiscalMonth')), 'fiscalMonth diff is an integer')
    ok(Number.isInteger(a.diff(b, 'fiscalQuarter')), 'fiscalQuarter diff is an integer')
    ok(Number.isInteger(a.diff(b, 'fiscalYear')), 'fiscalYear diff is an integer')
  })

  // -------------------------------------------------------------------------
  // 6. add / diff / startOf for fiscalYear, fiscalQuarter, fiscalWeek
  // -------------------------------------------------------------------------
  eq(A('2024-12-30').add(1, 'fiscalQuarter').format('YYYY-MM-DD'), '2025-03-31', 'add 1 fiscalQuarter: Q2 month 4 -> Q3 month 7 start')
  eq(A('2025-03-31').add(-1, 'fiscalQuarter').format('YYYY-MM-DD'), '2024-12-30', 'subtract 1 fiscalQuarter returns')
  eq(m4Start.diff(m1Start, 'fiscalQuarter'), 1, 'fiscalQuarter diff forward')
  eq(m1Start.diff(m4Start, 'fiscalQuarter'), -1, 'fiscalQuarter diff backward')

  eq(A('2026-09-21').add(1, 'fiscalYear').format('YYYY-MM-DD'), '2027-09-27', 'add 1 fiscalYear keeps month/week position with 53->52 clamp')
  eq(A('2026-09-21').add(1, 'fiscalYear').add(-1, 'fiscalYear').format('YYYY-MM-DD'), '2026-09-21', 'non-clamped fiscalYear round trip')
  eq(A('2026-09-28').add(1, 'fiscalYear').format('YYYY-MM-DD'), '2027-09-27', 'week-53 position clamps to week 52 in the next 52-week year')
  eq(A('2026-10-05').diff(m1Start, 'fiscalYear'), 2, 'fiscalYear diff across FY2024 -> FY2026 is 2')
  eq(m1Start.diff(A('2026-10-05'), 'fiscalYear'), -2, 'negative fiscalYear diff matches')

  eq(A('2026-09-28').add(1, 'fiscalWeek').format('YYYY-MM-DD'), '2026-10-05', 'add 1 fiscalWeek crosses the 53 -> 1 boundary')
  eq(A('2026-10-05').add(-1, 'fiscalWeek').format('YYYY-MM-DD'), '2026-09-28', 'subtract 1 fiscalWeek crosses back')
  eq(A('2024-10-07').diff(m1Start, 'fiscalWeek'), 1, 'fiscalWeek diff one week')
  eq(m1Start.diff(A('2024-10-07'), 'fiscalWeek'), -1, 'negative fiscalWeek diff')
  eq(A('2024-10-03').diff(m1Start, 'fiscalWeek'), 0, 'three days inside one fiscal week is 0 complete weeks')

  eq(A('2024-09-30').add(12, 'fiscalMonth').format('YYYY-MM-DD'), '2025-09-29', 'add 12 fiscalMonths advances one fiscal year')

  // get/set routing through the core API.
  eq(A('2026-09-28').get('fiscalWeek'), 53, "core get('fiscalWeek') routes to the plugin")
  eq(A('2024-11-23').set('fiscalMonth', 3).format('YYYY-MM-DD'), '2024-12-21', "core set('fiscalMonth', 3) uses clamp-aware add")

  // -------------------------------------------------------------------------
  // 7. Context survives clone, locale and ordinary calendar operations
  // -------------------------------------------------------------------------
  const x = A('2026-09-28')
  const cloned = x.clone()
  eq(cloned.$fiscal, calA, 'clone() keeps the fiscal context')
  eq(cloned.format('FY-FQ-FM-FW'), '2025-4-12-53', 'cloned instance keeps fiscal values')
  eq(dayjs(x).$fiscal, calA, 'dayjs(instance) clones and keeps context')
  eq(x.add(2, 'fiscalWeek').clone().$fiscal, calA, 'clone of a fiscal-derived instance keeps context')

  const contractLocale = {
    name: 'fiscal-contract-locale',
    weekdays: ['Sunday', 'Monday', 'Tuesday', 'Wednesday', 'Thursday', 'Friday', 'Saturday'],
    months: ['January', 'February', 'March', 'April', 'May', 'June', 'July', 'August', 'September', 'October', 'November', 'December']
  }
  const localized = x.locale(contractLocale)
  eq(localized.$L, 'fiscal-contract-locale', 'locale switch applies')
  eq(localized.$fiscal, calA, 'locale() keeps the fiscal context')
  eq(localized.fiscalWeek(), 53, 'fiscal reads unchanged after locale switch')
  eq(x.$L, 'en', 'locale() is immutable: original keeps its locale')
  eq(x.locale('en').$fiscal, calA, 'switching back to en keeps context')

  eq(x.add(1, 'month').$fiscal, calA, 'Gregorian add(month) keeps context')
  eq(x.add(1, 'month').format('YYYY-MM-DD'), '2026-10-28', 'Gregorian month arithmetic is unchanged')
  eq(x.add(5, 'day').format('YYYY-MM-DD'), '2026-10-03', 'Gregorian add(day) works')
  eq(x.subtract(1, 'year').format('YYYY-MM-DD'), '2025-09-28', 'Gregorian subtract(year) works and stays in the table')
  eq(x.startOf('month').$fiscal, calA, "Gregorian startOf('month') keeps context")
  eq(x.startOf('month').format('YYYY-MM-DD'), '2026-09-01', "Gregorian startOf('month') is the ordinary calendar month start")
  eq(x.endOf('month').format('YYYY-MM-DD'), '2026-09-30', "Gregorian endOf('month') is unchanged")
  eq(x.startOf('year').format('YYYY-MM-DD'), '2026-01-01', "Gregorian startOf('year') is unchanged")

  // Original Gregorian units remain exactly the core behaviour.
  eq(x.year(), 2026, 'Gregorian year() unchanged')
  eq(x.month(), 8, 'Gregorian month() is 0-based September')
  eq(x.date(), 28, 'Gregorian date() unchanged')
  eq(x.day(), 1, 'Gregorian day() is Monday')
  eq(dayjs('2026-12-01', 'YYYY-MM-DD', true).add(1, 'month').format('YYYY-MM-DD'), '2027-01-01', 'core month add regression')
  eq(dayjs('2026-02-31', 'YYYY-MM-DD', true).isValid(), false, 'core strict invalid date regression')
  eq(dayjs('2026-01-01').diff(dayjs('2025-01-01'), 'year'), 1, 'core Gregorian year diff untouched')

  // -------------------------------------------------------------------------
  // 8. customParseFormat fiscal markers: formatting and strict parsing
  // -------------------------------------------------------------------------
  eq(A('2026-09-28').format('FY-FQ-FM-FW'), '2025-4-12-53', 'format FY-FQ-FM-FW')
  eq(A('2026-09-28').format('FYYYY/FQQ/FMM/FWW'), '2025/04/12/53', 'format padded fiscal markers')
  eq(A('2024-11-23').format('FY/FQ/FM/FW'), '2024/1/2/8', 'format short markers for month 2 week 8')
  eq(B('2025-01-08').format('FY-FQ-FM-FW'), '2024-4-12-53', 'B format uses B coordinates')
  eq(B('2028-01-09').format('FY-FQ-FM-FW'), '2027-4-12-53', 'B second 53-week year formats correctly')
  eq(A('2026-09-28').format('fy/fq/fm/fw'), '2025/4/12/53', 'lowercase fiscal markers format')
  eq(A('2026-09-28').format('[FY]-FY'), 'FY-2025', 'bracketed fiscal marker stays literal')
  eq(A('2026-09-28').format('YYYY-MM-DD FY/FQ/FM/FW'), '2026-09-28 2025/4/12/53', 'fiscal markers compose with core tokens')

  const parseRoundTrips = [
    ['2025-4-12-53', 'FY-FQ-FM-FW', calA, '2026-09-28'],
    ['2025/04/12/53', 'FYYYY/FQQ/FMM/FWW', calA, '2026-09-28'],
    ['2025-4-12-53', 'fy-fq-fm-fw', calA, '2026-09-28'],
    ['2024/1/2/8', 'FY/FQ/FM/FW', calA, '2024-11-18'],
    ['2024-4-12-53', 'FY-FQ-FM-FW', calB, '2025-01-05'],
    ['2027-4-12-53', 'FY-FQ-FM-FW', calB, '2028-01-09'],
    ['2025-12', 'FY-FM', calA, '2026-08-24'],
    ['2025', 'FY', calA, '2025-09-29']
  ]
  parseRoundTrips.forEach(([text, format, ctx, expectedDate]) => {
    const strict = dayjs(text, format, ctx, true)
    ok(strict.isValid(), `strict parse valid: ${text} with ${format}`)
    eq(strict.format(format), text, `strict format round trip: ${text}`)
    eq(strict.format('YYYY-MM-DD'), expectedDate, `parsed Gregorian date: ${text} -> ${expectedDate}`)
    const loose = dayjs(text, format, ctx)
    ok(loose.isValid(), `non-strict parse valid: ${text}`)
    eq(loose.format('YYYY-MM-DD'), expectedDate, `non-strict parsed date: ${text}`)
  })

  // Mixed Gregorian + fiscal format on a week-start date round-trips strictly.
  const mixedFormat = 'YYYY-MM-DD|FY-FQ-FM-FW'
  const mixedText = '2026-09-28|2025-4-12-53'
  const mixedParsed = dayjs(mixedText, mixedFormat, calA, true)
  ok(mixedParsed.isValid(), 'mixed Gregorian/fiscal format parses')
  eq(mixedParsed.format(mixedFormat), mixedText, 'mixed format strict round trip')

  // Illegal values must be rejected and never overflow into the next fiscal year.
  const illegalParses = [
    ['2025-4-13-49', 'FY-FQ-FM-FW', calA, 'month 13'],
    ['2025-4-12-54', 'FY-FQ-FM-FW', calA, 'week 54 in a 53-week year'],
    ['2024-4-12-53', 'FY-FQ-FM-FW', calA, 'week 53 in the 52-week FY2024 (must not spill to FY2025)'],
    ['2026-4-12-53', 'FY-FQ-FM-FW', calA, 'week 53 in the 52-week FY2026'],
    ['2024-5-1-1', 'FY-FQ-FM-FW', calB, 'quarter 5'],
    ['2025-4-12-53', 'FY-FQ-FM-FW', calB, 'week 53 in B 52-week FY2025'],
    ['2024-13-1', 'FY-FM-FW', calB, 'month 13 with FY-FM-FW']
  ]
  illegalParses.forEach(([text, format, ctx, label]) => {
    eq(dayjs(text, format, ctx, true).isValid(), false, `strict reject: ${label}`)
    eq(dayjs(text, format, ctx).isValid(), false, `non-strict reject: ${label}`)
  })
  // The classic overflow trap: 2024/12/53 in calendar A must NOT parse as
  // FY2025 week 1 (which would be 2025-09-29 in this table).
  const overflowTrap = dayjs('2024-4-12-53', 'FY-FQ-FM-FW', calA)
  eq(overflowTrap.isValid(), false, 'illegal week 53 does not overflow into the next fiscal year')

  // Fiscal markers without a context cannot be resolved.
  eq(dayjs('2025-4-12-53', 'FY-FQ-FM-FW').isValid(), false, 'fiscal markers require a context')

  // -------------------------------------------------------------------------
  // 9. Fixed-clock sanity: every value above comes from the explicit tables,
  //    and the two contexts remain usable after all interleaved operations.
  // -------------------------------------------------------------------------
  eq(A('2026-09-28').fiscalWeek(), 53, 'calA still coherent after the suite')
  eq(B('2028-01-09').fiscalWeek(), 53, 'calB still coherent after the suite')
  check(calA.years.length === A_STARTS.length && calB.years.length === B_STARTS.length, 'both year tables remain intact')

  console.log('FISCAL445_CONTRACTS_OK calA=' + calA.id + ' calB=' + calB.id)
}
