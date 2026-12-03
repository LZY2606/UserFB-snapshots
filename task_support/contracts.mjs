// Fiscal 4-4-5 regression contracts.
// Runs entirely on fixed dates (no system clock) and builds two independent
// enterprise calendars to prove per-instance contexts never pollute each other.
const dayjsMod = await import('../src/index.js')
const cpfMod = await import('../src/plugin/customParseFormat/index.js')
const fiscalMod = await import('../src/plugin/fiscal445/index.js')

const { default: dayjs } = dayjsMod
const { default: customParseFormat } = cpfMod
const { default: fiscal445, createFiscalContext } = fiscalMod

dayjs.extend(customParseFormat)
dayjs.extend(fiscal445)

const DAY = 24 * 60 * 60 * 1000

const midnight = (y, m, d) => new Date(y, m - 1, d).getTime()

// Local calendar-day arithmetic: a fiscal week is always exactly 7 local days,
// even when a DST transition makes a fixed-millis week an hour shorter/longer.
const plusDays = (ms, days) => {
  const d = new Date(ms)
  d.setDate(d.getDate() + days)
  return new Date(d.getFullYear(), d.getMonth(), d.getDate()).getTime()
}

const buildStarts = (first, gaps) => {
  const starts = [first]
  gaps.forEach(g => starts.push(plusDays(starts[starts.length - 1], g)))
  return starts
}

// Calendar A: Sunday-anchored retail calendar, 53-week fiscal years 2025 & 2028.
const startsA = buildStarts(midnight(2023, 1, 1), [364, 364, 371, 364, 364, 371])
const optA = { fiscalYearStart: startsA[0], yearStarts: startsA }
// Calendar B: Monday-anchored manufacturer calendar, different leap placement.
const startsB = buildStarts(midnight(2023, 1, 2), [364, 371, 364, 364, 371, 364])
const optB = { fiscalYearStart: startsB[0], yearStarts: startsB }

// Independent reference geometry for asserting plugin output.
const CUM = [0, 4, 8, 13, 17, 21, 26, 30, 34, 39, 43, 47]
const MONTH_OF_WEEK = [
  0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 2,
  3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 5,
  6, 6, 6, 6, 7, 7, 7, 7, 8, 8, 8, 8, 8,
  9, 9, 9, 9, 10, 10, 10, 10, 11, 11, 11, 11, 11
]
const reference = (starts, ms) => {
  const day = new Date(ms)
  const m0 = new Date(day.getFullYear(), day.getMonth(), day.getDate()).getTime()
  let i = 0
  while (i < starts.length - 1 && starts[i + 1] <= m0) i += 1
  const offset = dayDistance(m0, starts[i])
  const week = Math.floor(offset / 7)
  const month = MONTH_OF_WEEK[Math.min(week, 51)]
  const yearLabel = new Date(starts[0]).getFullYear() + i
  return {
    yearIndex: i,
    year: yearLabel,
    week: week + 1,
    month: month + 1,
    quarter: Math.floor(month / 3) + 1,
    weekday: offset % 7,
    weekInMonth: week - CUM[month] + 1,
    weeksInYear: dayDistance(starts[i + 1], starts[i]) / 7
  }
}

export default async ({ assert, check }) => {
  // ---------- context validation ----------
  assert.throws(() => createFiscalContext(startsA[0], [startsA[0], startsA[0] + 300 * DAY]),
    /364 or 371 days/)
  assert.throws(() => createFiscalContext(startsA[0], [startsA[1], startsA[0]]),
    /ascending/)
  assert.throws(() => createFiscalContext(startsA[0], [startsA[0]]),
    /at least two/)
  assert.throws(() => createFiscalContext(midnight(2023, 2, 1), startsA),
    /must be one of the supplied/)
  assert.throws(() => createFiscalContext(startsA[0], startsA.map(s => new Date(s).toISOString().slice(0, 10)).concat(['not-a-date'])),
    /valid dates/)
  assert.doesNotThrow(() => createFiscalContext(startsA[0], startsA))
  // String ISO dates are accepted too.
  const isoStarts = startsA.map(ms => new Date(ms).toISOString().slice(0, 10))
  assert.ok(dayjs.fiscal445Context(isoStarts[0], isoStarts))

  const ctxA = dayjs.fiscal445Context(optA.fiscalYearStart, optA.yearStarts)
  const ctxB = dayjs.fiscal445Context(optB.fiscalYearStart, optB.yearStarts)
  assert.notEqual(ctxA, ctxB, 'the two enterprise calendars get distinct contexts')

  const fiscal = (date, opt = optA) => dayjs(date, { fiscal445: opt })

  // ---------- getters against the independent reference ----------
  const probeDates = [
    midnight(2023, 1, 1), midnight(2023, 6, 15), midnight(2024, 11, 30),
    midnight(2025, 6, 7), midnight(2026, 1, 31), midnight(2027, 9, 19),
    midnight(2028, 12, 30)
  ]
  probeDates.forEach((ms) => {
    const d = fiscal(ms)
    const r = reference(startsA, ms)
    assert.equal(d.fiscalYear(), r.year, `fiscalYear ${ms}`)
    assert.equal(d.fiscalQuarter(), r.quarter, `fiscalQuarter ${ms}`)
    assert.equal(d.fiscalMonth(), r.month, `fiscalMonth ${ms}`)
    assert.equal(d.fiscalWeek(), r.week, `fiscalWeek ${ms}`)
    assert.equal(d.fiscalWeekday(), r.weekday, `fiscalWeekday ${ms}`)
    assert.equal(d.fiscalWeekInMonth(), r.weekInMonth, `fiscalWeekInMonth ${ms}`)
    assert.equal(d.fiscalWeeksInYear(), r.weeksInYear, `fiscalWeeksInYear ${ms}`)
    assert.equal(d.get('fiscalMonth'), r.month, 'generic get() routes to fiscal units')
    assert.equal(d.get('fiscalYears'), r.year, 'plural unit names are normalized')
  })

  // Year-start readings.
  const first = fiscal(startsA[0])
  assert.equal(first.fiscalYear(), 2023)
  assert.equal(first.fiscalQuarter(), 1)
  assert.equal(first.fiscalMonth(), 1)
  assert.equal(first.fiscalWeek(), 1)
  assert.equal(first.fiscalWeekday(), 0)

  // ---------- 52/53 week year switch ----------
  // FY2024 is a 52-week year; FY2025 carries the 53rd week (gap table above).
  const fy2025Start = startsA[2]
  const fy2026Start = startsA[3]
  assert.equal(dayDistance(fy2026Start, fy2025Start) / 7, 53)
  const week53 = fiscal(plusDays(fy2026Start, -1)) // last day of the 53-week year
  assert.equal(week53.fiscalYear(), 2025)
  assert.equal(week53.fiscalWeek(), 53)
  assert.equal(week53.fiscalMonth(), 12, 'the extra week belongs to the last fiscal month')
  assert.equal(week53.fiscalWeeksInYear(), 53)
  assert.equal(week53.fiscalWeeksInMonth(), 6, 'last fiscal month of a 53-week year has 6 weeks')
  const switchDay = fiscal(fy2026Start)
  assert.equal(switchDay.fiscalYear(), 2026)
  assert.equal(switchDay.fiscalWeek(), 1)
  assert.equal(switchDay.fiscalMonth(), 1)
  assert.equal(switchDay.fiscalWeeksInYear(), 52)

  const fy2025StartIns = fiscal(fy2025Start)
  assert.equal(fy2025StartIns.fiscalWeeksInMonth(), 4)
  assert.equal(fiscal(plusDays(fy2025Start, 4 * 7)).fiscalMonth(), 2)
  assert.equal(fiscal(plusDays(fy2025Start, 8 * 7)).fiscalMonth(), 3)
  assert.equal(fiscal(plusDays(fy2025Start, 13 * 7)).fiscalMonth(), 4)

  // 4-4-5 month lengths inside every quarter of a normal 52-week year.
  const fy2024Start = startsA[1]
  for (let q = 0; q < 4; q += 1) {
    const qStart = fiscal(plusDays(fy2024Start, CUM[q * 3] * 7))
    assert.equal(qStart.fiscalWeeksInMonth(), 4)
    assert.equal(qStart.add(1, 'fiscalMonth').fiscalWeeksInMonth(), 4)
    assert.equal(qStart.add(2, 'fiscalMonth').fiscalWeeksInMonth(), 5)
    assert.equal(qStart.fiscalQuarter(), q + 1)
  }

  // ---------- startOf / endOf ----------
  const sample = fiscal(midnight(2025, 8, 13) + 15 * 3600 * 1000)
  const ws = sample.startOf('fiscalWeek')
  assert.equal(ws.valueOf(), midnightOf(sample.startOf('fiscalWeek')))
  assert.equal(ws.day(), 0, 'fiscal week starts on the anchor weekday')
  assert.equal(ws.hour(), 0)
  const we = sample.endOf('fiscalWeek')
  assert.equal(dayDistance(we.valueOf() + 1, ws.valueOf()), 7, 'a fiscal week spans seven calendar days')
  assert.equal(we.hour(), 23)
  assert.equal(we.millisecond(), 999)

  const ms = sample.startOf('fiscalMonth')
  assert.equal(dayDistance(ms.valueOf(), fy2025Start), CUM[sample.fiscalMonth() - 1] * 7)
  const me = sample.endOf('fiscalMonth')
  assert.equal(dayDistance(me.valueOf() + 1, ms.valueOf()), sample.fiscalWeeksInMonth() * 7)

  const ys = sample.startOf('fiscalYear')
  assert.equal(ys.valueOf(), fy2025Start)
  const ye = sample.endOf('fiscalYear')
  assert.equal(ye.valueOf(), fy2026Start - 1)

  const qs = sample.startOf('fiscalQuarter')
  const qe = sample.endOf('fiscalQuarter')
  assert.equal(dayDistance(qe.valueOf() + 1, qs.valueOf()), 13 * 7, 'regular quarters span 13 weeks')
  // Q4 of the 53-week year absorbs the extra week.
  const q4of53 = week53.startOf('fiscalQuarter')
  assert.equal(dayDistance(week53.endOf('fiscalQuarter').valueOf() + 1, q4of53.valueOf()), 14 * 7)

  // ---------- add: week / month clamping / quarter / year ----------
  assert.equal(dayDistance(sample.add(3, 'fiscalWeek').valueOf(), sample.valueOf()), 21)
  assert.equal(dayDistance(sample.add(-2, 'fiscalWeek').valueOf(), sample.valueOf()), -14)

  // Month arithmetic keeps the in-month week and weekday position.
  const m1w4d3 = fiscal(plusDays(fy2025Start, (CUM[0] + 3) * 7 + 3)) // month1, week4, Wed
  const inMonth2 = m1w4d3.add(1, 'fiscalMonth')
  assert.equal(inMonth2.fiscalMonth(), 2)
  assert.equal(inMonth2.fiscalWeekInMonth(), 4)
  assert.equal(inMonth2.fiscalWeekday(), 3)
  const inMonth3 = inMonth2.add(1, 'fiscalMonth') // 5-week month
  assert.equal(inMonth3.fiscalMonth(), 3)
  assert.equal(inMonth3.fiscalWeekInMonth(), 4)
  assert.equal(inMonth3.fiscalWeekday(), 3)
  const backAgain = inMonth3.add(-2, 'fiscalMonth')
  assert.equal(backAgain.fiscalMonth(), 1)
  assert.equal(backAgain.fiscalWeekInMonth(), 4, '4-week month still holds the same position')
  assert.equal(backAgain.fiscalWeekday(), 3)
  assert.equal(backAgain.valueOf(), m1w4d3.valueOf())

  // 5th week of a 5-week month clamps to the last week when entering a 4-week month.
  const w5 = fiscal(plusDays(fy2025Start, (CUM[2] + 4) * 7 + 2)) // month3, week5, Tue
  assert.equal(w5.fiscalWeekInMonth(), 5)
  const clamped = w5.add(1, 'fiscalMonth')
  assert.equal(clamped.fiscalMonth(), 4)
  assert.equal(clamped.fiscalWeekInMonth(), 4, 'clamped to last week of the 4-week month')
  assert.equal(clamped.fiscalWeekday(), 2, 'weekday position is preserved')
  const reEnter = clamped.add(-1, 'fiscalMonth')
  assert.equal(reEnter.fiscalMonth(), 3)
  assert.equal(reEnter.fiscalWeekInMonth(), 4, 'clamped position is the new stable position')
  assert.equal(reEnter.valueOf(), clamped.add(-1, 'fiscalMonth').valueOf())

  // Quarter and year arithmetic and crossing the 53-week year.
  assert.equal(m1w4d3.add(2, 'fiscalQuarter').fiscalQuarter(), 3)
  assert.equal(m1w4d3.add(5, 'fiscalQuarter').fiscalMonth(), m1w4d3.add(15, 'fiscalMonth').fiscalMonth())
  const nextYear = m1w4d3.add(1, 'fiscalYear')
  assert.equal(nextYear.fiscalYear(), 2026)
  assert.equal(nextYear.fiscalMonth(), m1w4d3.fiscalMonth())
  assert.equal(nextYear.fiscalWeekInMonth(), m1w4d3.fiscalWeekInMonth())
  assert.equal(nextYear.fiscalWeekday(), m1w4d3.fiscalWeekday())
  const prevYear = m1w4d3.add(-1, 'fiscalYear')
  assert.equal(prevYear.fiscalYear(), 2024)
  assert.equal(prevYear.fiscalWeekInMonth(), m1w4d3.fiscalWeekInMonth())
  // Time of day survives fiscal arithmetic.
  assert.equal(m1w4d3.hour(), 0)
  const timed = fiscal(midnight(2025, 3, 5) + 13 * 3600 * 1000 + 27 * 60 * 1000)
  assert.equal(timed.add(4, 'fiscalMonth').hour(), 13)
  assert.equal(timed.add(4, 'fiscalMonth').minute(), 27)

  // Setter forms.
  assert.equal(sample.fiscalMonth(1).fiscalMonth(), 1)
  assert.equal(sample.fiscalWeek(1).fiscalWeek(), 1)
  assert.equal(sample.fiscalQuarter(4).fiscalQuarter(), 4)
  assert.equal(sample.fiscalYear(2027).fiscalYear(), 2027)
  assert.throws(() => sample.fiscalMonth(13), /between 1 and 12/)
  assert.throws(() => sample.fiscalMonth(0), /between 1 and 12/)
  assert.throws(() => sample.fiscalQuarter(5), /between 1 and 4/)
  assert.throws(() => fy2025StartIns.fiscalWeek(54), /between 1 and 53/)
  assert.throws(() => fiscal(startsA[1]).fiscalWeek(53), /between 1 and 52/)

  // ---------- integer diff, including negative-direction symmetry ----------
  const anchor = fiscal(plusDays(fy2025Start, (CUM[0] + 1) * 7 + 1))
  const later = anchor.add(7, 'fiscalMonth').add(2, 'fiscalWeek')
  const expectedWeeks = (CUM[7] - CUM[0]) + 2 // month 1 -> month 8, plus two weeks
  assert.equal(later.diff(anchor, 'fiscalWeek'), expectedWeeks)
  assert.equal(anchor.diff(later, 'fiscalWeek'), -expectedWeeks)
  const monthForward = later.diff(anchor, 'fiscalMonth')
  const monthBackward = anchor.diff(later, 'fiscalMonth')
  check(Number.isInteger(monthForward), 'fiscal month diff is an integer by default')
  assert.equal(monthForward, -monthBackward, 'negative direction mirrors the positive direction')
  assert.ok(monthForward >= 7 && monthForward <= 8)
  // Exact whole-month pair: identical week/weekday position seven months apart.
  const exact = anchor.add(7, 'fiscalMonth')
  assert.equal(exact.diff(anchor, 'fiscalMonth'), 7)
  assert.equal(anchor.diff(exact, 'fiscalMonth'), -7)
  assert.equal(exact.diff(anchor, 'fiscalQuarter'), 2) // 7 months truncates to 2
  assert.equal(exact.diff(anchor, 'fiscalYear', true), 7 / 12)
  assert.equal(exact.diff(anchor, 'fiscalYear'), 0)
  // Same-month dates never report a whole month apart.
  assert.equal(anchor.diff(anchor.endOf('fiscalMonth'), 'fiscalMonth'), 0)

  // Cross-context and missing-context diffs are rejected explicitly.
  const bInstance = fiscal(midnight(2025, 8, 13), optB)
  assert.throws(() => sample.diff(bInstance, 'fiscalMonth'), /different fiscal contexts/)
  assert.throws(() => sample.diff(dayjs(midnight(2025, 8, 13)), 'fiscalWeek'), /fiscal context/)
  assert.throws(() => dayjs(midnight(2025, 8, 13)).diff(sample, 'fiscalMonth'), /fiscal context/)

  // ---------- context survives clone, locale and Gregorian operations ----------
  const cloned = sample.clone()
  assert.equal(cloned.fiscalMonth(), sample.fiscalMonth())
  assert.equal(cloned.valueOf(), sample.valueOf())
  const relocated = sample.locale({ name: 'fiscal-test-locale' })
  assert.equal(relocated.$L, 'fiscal-test-locale')
  assert.equal(relocated.fiscalWeek(), sample.fiscalWeek())
  const shifted = sample.add(400, 'day').startOf('day').endOf('month').add(2, 'month')
  assert.equal(shifted.fiscalYear(), reference(startsA, shifted.valueOf()).year)
  assert.equal(shifted.fiscalWeek(), reference(startsA, shifted.valueOf()).week)
  // Wrapping another fiscal dayjs instance keeps its context.
  assert.equal(dayjs(sample).fiscalWeek(), sample.fiscalWeek())

  // ---------- two calendars coexist without pollution ----------
  const sharedDate = midnight(2025, 8, 13)
  const onA = fiscal(sharedDate, optA)
  const onB = fiscal(sharedDate, optB)
  assert.equal(onA.fiscalWeek(), reference(startsA, sharedDate).week)
  assert.equal(onB.fiscalWeek(), reference(startsB, sharedDate).week)
  assert.notEqual(onA.fiscalWeek(), onB.fiscalWeek(), 'Monday vs Sunday anchors give different week numbers')
  assert.equal(onA.fiscalWeekday(), (onB.fiscalWeekday() + 1) % 7)
  assert.throws(() => onA.diff(onB, 'fiscalYear'), /different fiscal contexts/)
  // Equivalent tables built independently describe the same calendar, so their
  // instances may still diff; genuinely different tables are still rejected.
  const optA2 = { fiscalYearStart: startsA[0], yearStarts: startsA.slice() }
  const onA2 = fiscal(sharedDate, optA2)
  assert.doesNotThrow(() => onA.diff(onA2, 'fiscalMonth'))
  assert.equal(onA.diff(onA2, 'fiscalMonth'), 0)
  const shiftedStarts = startsA.map(ms => plusDays(ms, 14))
  const optC = { fiscalYearStart: shiftedStarts[0], yearStarts: shiftedStarts }
  assert.throws(() => onA.diff(fiscal(sharedDate, optC), 'fiscalMonth'), /different fiscal contexts/)
  // No process-global default table exists.
  assert.equal(dayjs(midnight(2025, 8, 13)).$x.$fiscal445, undefined)
  assert.throws(() => dayjs(midnight(2025, 8, 13)).fiscalMonth(), /no fiscal context/)

  // ---------- Gregorian behavior is untouched ----------
  const greg = dayjs('2026-12-01', 'YYYY-MM-DD', true)
  assert.equal(greg.isValid(), true)
  assert.equal(greg.add(1, 'month').format('YYYY-MM-DD'), '2027-01-01')
  assert.equal(greg.startOf('month').date(), 1)
  assert.equal(dayjs('2026-02-31', 'YYYY-MM-DD', true).isValid(), false)
  assert.equal(greg.year(), 2026)
  assert.equal(greg.month(), 11)
  assert.equal(greg.diff(dayjs('2025-12-01'), 'month'), 12)
  // A fiscal instance still answers Gregorian units the normal way.
  assert.equal(sample.year(), new Date(sample.valueOf()).getFullYear())
  assert.equal(sample.month(), new Date(sample.valueOf()).getMonth())
  assert.equal(sample.add(1, 'month').month(), (new Date(sample.valueOf()).getMonth() + 1) % 12)

  // ---------- customParseFormat fiscal tokens ----------
  const fmt = 'FY-FMM-FWW'
  probeDates.forEach((ms) => {
    const d = fiscal(ms)
    const text = d.format(fmt)
    const reparsed = dayjs(text, fmt, true, { fiscal445: optA })
    assert.equal(reparsed.isValid(), true, `strict parse accepts ${text}`)
    assert.equal(reparsed.valueOf(), d.startOf('fiscalWeek').valueOf(), `round trip ${text}`)
    assert.equal(reparsed.fiscalYear(), d.fiscalYear())
    assert.equal(reparsed.fiscalWeek(), d.fiscalWeek())
  })

  // Non-padded tokens and quarter token.
  const qText = '2025/2'
  const qParsed = dayjs(qText, 'FY/FQ', true, { fiscal445: optA })
  assert.equal(qParsed.isValid(), true)
  assert.equal(qParsed.fiscalYear(), 2025)
  assert.equal(qParsed.fiscalQuarter(), 2)
  assert.equal(qParsed.fiscalMonth(), 4)
  assert.equal(qParsed.fiscalWeek(), CUM[3] + 1)
  assert.equal(qParsed.format('FY/FQ'), qText)

  // Year alone resolves to the first day of the fiscal year; year+week derives
  // the month instead of forcing month 1.
  const yearOnly = dayjs('2025', 'FY', true, { fiscal445: optA })
  assert.equal(yearOnly.isValid(), true)
  assert.equal(yearOnly.valueOf(), fy2025Start)
  const yearWeek = dayjs('2025-15', 'FY-FWW', true, { fiscal445: optA })
  assert.equal(yearWeek.isValid(), true)
  assert.equal(yearWeek.fiscalWeek(), 15)
  assert.equal(yearWeek.fiscalMonth(), 4, 'week 15 belongs to fiscal month 4')
  assert.equal(yearWeek.fiscalQuarter(), 2)
  const quarterWeek = dayjs('2025-2-15', 'FY-FQ-FWW', true, { fiscal445: optA })
  assert.equal(quarterWeek.isValid(), true)
  assert.equal(quarterWeek.fiscalMonth(), 4)
  assert.equal(dayjs('2025-1-15', 'FY-FQ-FWW', true, { fiscal445: optA }).isValid(), false,
    'week 15 is not inside fiscal quarter 1')

  // Time tokens alongside fiscal tokens keep the hour inside the fiscal week.
  const withTime = dayjs('2025-03-13 09', 'FY-FMM-FWW HH', true, { fiscal445: optA })
  assert.equal(withTime.isValid(), true)
  assert.equal(withTime.hour(), 9)
  assert.equal(withTime.format('FY-FMM-FWW HH'), '2025-03-13 09')

  // Week 53 parses inside the 53-week year and never overflows into the next one.
  const w53Parsed = dayjs('2025-12-53', 'FY-FMM-FWW', true, { fiscal445: optA })
  assert.equal(w53Parsed.isValid(), true)
  assert.equal(w53Parsed.fiscalYear(), 2025)
  assert.equal(w53Parsed.fiscalWeek(), 53)
  assert.equal(w53Parsed.fiscalMonth(), 12)
  assert.equal(dayDistance(w53Parsed.valueOf(), fy2026Start), -7)
  // The same week number in a 52-week year is rejected, not rolled forward.
  assert.equal(dayjs('2024-12-53', 'FY-FMM-FWW', true, { fiscal445: optA }).isValid(), false)
  // Illegal months and mismatched week/month pairs are rejected, not normalized.
  assert.equal(dayjs('2025-13-01', 'FY-FMM-FWW', true, { fiscal445: optA }).isValid(), false)
  assert.equal(dayjs('2025-00-01', 'FY-FMM-FWW', true, { fiscal445: optA }).isValid(), false)
  assert.equal(dayjs('2025-01-05', 'FY-FMM-FWW', true, { fiscal445: optA }).isValid(), false,
    'week 5 belongs to fiscal month 2, not month 1')
  assert.equal(dayjs('2025-01-01', 'FY-FMM-FWW', true).isValid(), false)
  assert.equal(dayjs('2025-2025-01', 'YYYY-FY-FMM', true, { fiscal445: optA }).isValid(), false)

  // Parsing against calendar B does not leak into calendar A parsing or instances.
  const bParsed = dayjs('2025-04-15', 'FY-FMM-FWW', true, { fiscal445: optB })
  const aParsed = dayjs('2025-04-15', 'FY-FMM-FWW', true, { fiscal445: optA })
  assert.notEqual(bParsed.valueOf(), aParsed.valueOf())
  assert.throws(() => aParsed.diff(bParsed, 'fiscalMonth'), /different fiscal contexts/)
  assert.equal(aParsed.fiscalWeek(), reference(startsA, aParsed.valueOf()).week)
  assert.equal(bParsed.fiscalWeek(), reference(startsB, bParsed.valueOf()).week)

  // A context object can be built once and handed to multiple instances.
  const fromCtx2 = dayjs(midnight(2025, 6, 1), { fiscal445: ctxA })
  const fromCtx1 = dayjs(fromCtx2.format('FY-FMM-FWW'), 'FY-FMM-FWW', true, { fiscal445: ctxA })
  assert.equal(fromCtx1.fiscalWeek(), fromCtx2.fiscalWeek())
  assert.equal(fromCtx1.valueOf(), fromCtx2.startOf('fiscalWeek').valueOf())

  // ---------- utc plugin combination ----------
  const { default: utcPlugin } = await import('../src/plugin/utc/index.js')
  dayjs.extend(utcPlugin)
  const utcStarts = [Date.UTC(2023, 0, 1)]
  ;[364, 364, 371, 364].forEach(g => {
    const d = new Date(utcStarts[utcStarts.length - 1])
    d.setUTCDate(d.getUTCDate() + g)
    utcStarts.push(d.getTime())
  })
  const utcOpt = { fiscalYearStart: utcStarts[0], yearStarts: utcStarts }
  const uIns = dayjs.utc('2025-08-13', { fiscal445: utcOpt })
  assert.equal(uIns.isUTC(), true)
  assert.equal(uIns.fiscalYear(), 2025)
  const uRef = reference(utcStarts, uIns.valueOf())
  assert.equal(uIns.fiscalWeek(), uRef.week)
  assert.equal(uIns.fiscalMonth(), uRef.month)
  const uStart = uIns.startOf('fiscalWeek')
  assert.equal(uStart.isUTC(), true)
  assert.equal(uStart.valueOf() % DAY, 0)
  assert.equal(uStart.hour(), 0)
  const uAdd = uIns.add(1, 'fiscalMonth')
  assert.equal(uAdd.isUTC(), true)
  assert.equal(uAdd.fiscalWeekInMonth(), uIns.fiscalWeekInMonth())
  const uParsed = dayjs.utc('2025-03-13', 'FY-FMM-FWW', true, { fiscal445: utcOpt })
  assert.equal(uParsed.isValid(), true)
  assert.equal(uParsed.isUTC(), true)
  assert.equal(uParsed.valueOf() % DAY, 0)
  assert.equal(uParsed.format('FY-FMM-FWW'), '2025-03-13')
  assert.equal(uAdd.diff(uIns, 'fiscalMonth'), 1, 'same-mode UTC fiscal diff works')

  // Out-of-table dates fail loudly instead of inventing years.
  assert.throws(() => fiscal(startsA[startsA.length - 1]).fiscalYear(), /outside the supplied fiscal year table/)
  assert.throws(() => anchor.add(10, 'fiscalYear'), /outside the supplied table/)
}

function midnightOf(ms) {
  const d = new Date(ms)
  return new Date(d.getFullYear(), d.getMonth(), d.getDate()).getTime()
}

// Calendar-day distance, immune to DST offset shifts (a week is always 7 days).
function dayDistance(msA, msB) {
  return Math.round((midnightOf(msA) - midnightOf(msB)) / DAY)
}
