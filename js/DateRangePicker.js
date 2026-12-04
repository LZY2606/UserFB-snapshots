import {registerListeners, unregisterListeners} from './lib/event.js';
import {isInRange} from './lib/utils.js';
import {addDays} from './lib/date.js';
import {formatDate, parseDate} from './lib/date-format.js';
import Datepicker from './Datepicker.js';
import {triggerDatepickerEvent} from './events/functions.js';

// filter out the config options inapproprite to pass to Datepicker
function filterOptions(options) {
  const newOpts = Object.assign({}, options);

  delete newOpts.inputs;
  delete newOpts.allowOneSidedRange;
  delete newOpts.rangeSpan;
  delete newOpts.maxNumberOfDates; // to ensure each datepicker handles a single date

  return newOpts;
}

// Difference between 2 dates in calendar days, computed from their local
// year/month/day components so that a day containing a DST transition still
// counts as one day.
function calendarDayDiff(date, baseDate) {
  const dateObj1 = new Date(date);
  const dateObj2 = new Date(baseDate);
  return Math.round((
    Date.UTC(dateObj1.getFullYear(), dateObj1.getMonth(), dateObj1.getDate())
    - Date.UTC(dateObj2.getFullYear(), dateObj2.getMonth(), dateObj2.getDate())
  ) / 86400000);
}

// Whether a beforeShowDay callback's return value means "disabled".
// (false, enabled: false or a standalone `disabled` class name; any other
// return form keeps its original display-only semantics)
function disablesDay(result) {
  if (result === false) {
    return true;
  }
  if (typeof result === 'string') {
    return result.split(/\s+/).includes('disabled');
  }
  if (result && typeof result === 'object') {
    if (result.enabled === false) {
      return true;
    }
    return typeof result.classes === 'string'
      && result.classes.split(/\s+/).includes('disabled');
  }
  return false;
}

// Validate the rangeSpan config option. Throws TypeError on invalid config.
// env: {pickLevel, minDate, maxDate, format} - effective values the option
// is checked against
function validateRangeSpan(rangeSpan, env) {
  if (typeof rangeSpan !== 'object' || rangeSpan === null || Array.isArray(rangeSpan)) {
    throw new TypeError('rangeSpan must be an object with min and max properties');
  }
  const {min, max} = rangeSpan;
  if (!Number.isInteger(min) || !Number.isInteger(max) || min < 0 || max < 0 || min > max) {
    throw new TypeError('rangeSpan.min and rangeSpan.max must be non-negative integers with min <= max');
  }
  if (env.pickLevel !== 0) {
    throw new TypeError('rangeSpan can only be used with pickLevel: 0');
  }
  if (
    env.minDate == null || env.maxDate == null
    || parseDate(env.minDate, env.format) === undefined
    || parseDate(env.maxDate, env.format) === undefined
  ) {
    throw new TypeError('rangeSpan requires finite minDate and maxDate');
  }
  return {min, max};
}

// Whether a value passed to setDates() is an option object instead of a date
function isOptionObject(value) {
  return typeof value === 'object' && value !== null
    && !(value instanceof Date) && !Array.isArray(value);
}

function setupDatepicker(rangepicker, changeDateListener, el, options) {
  registerListeners(rangepicker, [
    [el, 'changeDate', changeDateListener],
  ]);
  new Datepicker(el, options, rangepicker);
}

function onChangeDate(rangepicker, ev) {
  // to prevent both datepickers trigger the other side's update each other
  // (in range-span mode, all selection changes are committed atomically by
  // the rangepicker itself, so there is nothing to normalize here)
  if (rangepicker._updating || rangepicker.rangeSpan) {
    return;
  }
  rangepicker._updating = true;

  const target = ev.target;
  if (target.datepicker === undefined) {
    return;
  }

  const datepickers = rangepicker.datepickers;
  const [datepicker0, datepicker1] = datepickers;
  const setDateOptions = {render: false};
  const changedSide = rangepicker.inputs.indexOf(target);
  const otherSide = changedSide === 0 ? 1 : 0;
  const changedDate = datepickers[changedSide].dates[0];
  const otherDate = datepickers[otherSide].dates[0];

  if (changedDate !== undefined && otherDate !== undefined) {
    // if the start of the range > the end, swap them
    if (changedSide === 0 && changedDate > otherDate) {
      datepicker0.setDate(otherDate, setDateOptions);
      datepicker1.setDate(changedDate, setDateOptions);
    } else if (changedSide === 1 && changedDate < otherDate) {
      datepicker0.setDate(changedDate, setDateOptions);
      datepicker1.setDate(otherDate, setDateOptions);
    }
  } else if (!rangepicker.allowOneSidedRange) {
    // to prevent the range from becoming one-sided, copy changed side's
    // selection (no matter if it's empty) to the other side
    if (changedDate !== undefined || otherDate !== undefined) {
      setDateOptions.clear = true;
      datepickers[otherSide].setDate(datepickers[changedSide].dates, setDateOptions);
    }
  }
  datepickers.forEach((datepicker) => {
    datepicker.picker.update().render();
  });
  delete rangepicker._updating;
}

/**
 * Class representing a date range picker
 */
export default class DateRangePicker  {
  /**
   * Create a date range picker
   * @param  {Element} element - element to bind a date range picker
   * @param  {Object} [options] - config options
   */
  constructor(element, options = {}) {
    let inputs = Array.isArray(options.inputs)
      ? options.inputs
      : Array.from(element.querySelectorAll('input'));
    if (inputs.length < 2) {
      return;
    }

    // Validate the rangeSpan option before creating the datepickers so that
    // an invalid configuration leaves no half-initialized instance behind
    let rangeSpan;
    if (options.rangeSpan != null) {
      rangeSpan = validateRangeSpan(options.rangeSpan, {
        pickLevel: options.pickLevel === undefined ? 0 : options.pickLevel,
        minDate: options.minDate,
        maxDate: options.maxDate,
        format: options.format || 'mm/dd/yyyy',
      });
    }

    element.rangepicker = this;
    this.element = element;
    this.inputs = inputs = inputs.slice(0, 2);
    Object.freeze(inputs);
    this.allowOneSidedRange = !!options.allowOneSidedRange;
    if (rangeSpan) {
      this.rangeSpan = rangeSpan;
    }

    const changeDateListener = onChangeDate.bind(null, this);
    const cleanOptions = filterOptions(options);
    // in order for initial date setup to work right when pcicLvel > 0,
    // let Datepicker constructor add the instance to the rangepicker
    const datepickers = this.datepickers = [];
    inputs.forEach((input) => {
      setupDatepicker(this, changeDateListener, input, cleanOptions);
    });
    Object.freeze(datepickers);
    Object.defineProperty(this, 'dates', {
      get() {
        return datepickers.map(datepicker => datepicker.dates[0]);
      },
    });
    if (this.rangeSpan) {
      // keep initial dates only when they form a valid range as a whole
      const [rangeStart, rangeEnd] = this.dates;
      if (
        (rangeStart !== undefined || rangeEnd !== undefined)
        && !this._isValidRange(rangeStart, rangeEnd)
      ) {
        this._syncDatepickers(undefined, undefined);
      }
    } else if (datepickers[0].dates.length > 0) {
      // normalize the range if initial dates are given
      onChangeDate(this, {target: inputs[0]});
    } else if (datepickers[1].dates.length > 0) {
      onChangeDate(this, {target: inputs[1]});
    }
  }

  /**
   * Set new values to the config options
   * @param {Object} options - config options to update
   */
  setOptions(options) {
    this.allowOneSidedRange = !!options.allowOneSidedRange;

    // validate a new rangeSpan value against the effective config before
    // applying anything, so that an invalid config changes nothing
    let newRangeSpan;
    if ('rangeSpan' in options) {
      if (options.rangeSpan == null) {
        newRangeSpan = null; // remove the range-span mode
      } else {
        const config = this.datepickers[0].config;
        const rawOptions = this.datepickers[0]._options;
        newRangeSpan = validateRangeSpan(options.rangeSpan, {
          pickLevel: 'pickLevel' in options ? options.pickLevel : config.pickLevel,
          minDate: 'minDate' in options ? options.minDate : rawOptions.minDate,
          maxDate: 'maxDate' in options ? options.maxDate : rawOptions.maxDate,
          format: 'format' in options ? options.format : config.format,
        });
      }
    }

    const cleanOptions = filterOptions(options);
    this.datepickers.forEach((datepicker) => {
      datepicker.setOptions(cleanOptions);
    });

    if (newRangeSpan !== undefined) {
      if (newRangeSpan === null) {
        delete this.rangeSpan;
      } else {
        this.rangeSpan = newRangeSpan;
      }
    }

    if (this.rangeSpan) {
      // re-solve the current selection against the new rules: keep the start
      // date and repair the end date to the nearest feasible one; clear both
      // when the start date has no feasible range
      this._resolveSelection();
      // move the focus of each calendar to a reachable day
      this.datepickers.forEach((datepicker, side) => {
        this._moveFocusToReachableDay(datepicker, side);
      });
    }
  }

  /**
   * Destroy the DateRangePicker instance
   * @return {DateRangePicker} - the instance destroyed
   */
  destroy() {
    this.datepickers.forEach((datepicker) => {
      datepicker.destroy();
    });
    unregisterListeners(this);
    delete this.element.rangepicker;
  }

  /**
   * Get the start and end dates of the date range
   *
   * The method returns Date objects by default. If format string is passed,
   * it returns date strings formatted in given format.
   * The result array always contains 2 items (start date/end date) and
   * undefined is used for unselected side. (e.g. If none is selected,
   * the result will be [undefined, undefined]. If only the end date is set
   * when allowOneSidedRange config option is true, [undefined, endDate] will
   * be returned.)
   *
   * @param  {String} [format] - Format string to stringify the dates
   * @return {Array} - Start and end dates
   */
  getDates(format = undefined) {
    const callback = format
      ? date => formatDate(date, format, this.datepickers[0].config.locale)
      : date => new Date(date);

    return this.dates.map(date => date === undefined ? date : callback(date));
  }

  /**
   * Set the start and end dates of the date range
   *
   * The method calls datepicker.setDate() internally using each of the
   * arguments in start→end order.
   *
   * When a clear: true option object is passed instead of a date, the method
   * clears the date.
   *
   * If an invalid date, the same date as the current one or an option object
   * without clear: true is passed, the method considers that argument as an
   * "ineffective" argument because calling datepicker.setDate() with those
   * values makes no changes to the date selection.
   *
   * When the allowOneSidedRange config option is false, passing {clear: true}
   * to clear the range works only when it is done to the last effective
   * argument (in other words, passed to rangeEnd or to rangeStart along with
   * ineffective rangeEnd). This is because when the date range is changed,
   * it gets normalized based on the last change at the end of the changing
   * process.
   *
   * When the rangeSpan config option is used, the given dates are treated as
   * a complete range instead: if they form a valid range, they replace the
   * current one together; otherwise the current range is kept as it is,
   * without repairing either side individually.
   *
   * @param {Date|Number|String|Object} rangeStart - Start date of the range
   * or {clear: true} to clear the date
   * @param {Date|Number|String|Object} rangeEnd - End date of the range
   * or {clear: true} to clear the date
   */
  setDates(rangeStart, rangeEnd) {
    if (this.rangeSpan) {
      if (isOptionObject(rangeStart) || isOptionObject(rangeEnd)) {
        // an explicit clear on either side clears both sides
        if (
          (isOptionObject(rangeStart) && rangeStart.clear === true)
          || (isOptionObject(rangeEnd) && rangeEnd.clear === true)
        ) {
          this._applyRange(undefined, undefined);
        }
        return;
      }
      const {format, locale} = this.datepickers[0].config;
      const start = parseDate(rangeStart, format, locale);
      const end = parseDate(rangeEnd, format, locale);
      if (start !== undefined && end !== undefined && this._isValidRange(start, end)) {
        this._applyRange(start, end);
      }
      return;
    }

    const {
      datepickers: [datepicker0, datepicker1],
      inputs: [input0, input1],
      dates: [origDate0, origDate1],
    } = this;

    // If range normalization runs on every change, we can't set a new range
    // that starts after the end of the current range correctly because the
    // normalization process swaps start↔︎end right after setting the new start
    // date. To prevent this, the normalization process needs to run once after
    // both of the new dates are set.
    this._updating = true;
    datepicker0.setDate(rangeStart);
    datepicker1.setDate(rangeEnd);
    delete this._updating;

    if (datepicker1.dates[0] !== origDate1) {
      onChangeDate(this, {target: input1});
    } else if (datepicker0.dates[0] !== origDate0) {
      onChangeDate(this, {target: input0});
    }
  }

  //*** range-span mode internals ***//

  // Whether the given dates form a valid range as a whole
  _isValidRange(start, end) {
    if (start === undefined || end === undefined || start > end) {
      return false;
    }
    const span = calendarDayDiff(end, start);
    return span >= this.rangeSpan.min && span <= this.rangeSpan.max
      && this._isDayAvailable(0, start)
      && this._isDayAvailable(1, end);
  }

  // Whether a day is selectable on one side of the range, determined by its
  // minDate/maxDate, datesDisabled, daysOfWeekDisabled and beforeShowDay
  _isDayAvailable(side, timeValue) {
    // the other side's datepicker may not exist yet while the first one is
    // under construction; both sides share the same config, so fall back to
    // the first one
    const datepicker = this.datepickers[side] || this.datepickers[0];
    if (!datepicker) {
      return true;
    }
    const config = datepicker.config;
    if (!isInRange(timeValue, config.minDate, config.maxDate)) {
      return false;
    }
    if (config.checkDisabled(timeValue, 0)) {
      return false;
    }
    if (config.daysOfWeekDisabled.includes(new Date(timeValue).getDay())) {
      return false;
    }
    const {beforeShowDay} = config;
    return typeof beforeShowDay !== 'function'
      || !disablesDay(beforeShowDay(new Date(timeValue)));
  }

  // Whether a day can be reached/selected on one side of the range: the day
  // is available and at least one feasible counterpart exists on the other
  // side. Used for both day-cell disabling and keyboard navigation.
  isDayReachable(side, timeValue) {
    return this._isDayAvailable(side, timeValue)
      && this._findCounterpart(side, timeValue) !== undefined;
  }

  // Find the counterpart date on the other side for a candidate date.
  // The current date of the other side is kept when it is feasible; otherwise
  // the available date closest in calendar days to it is used (the earlier
  // one when tied). When there is no current date, the earliest feasible day
  // is used. Returns undefined when no feasible counterpart exists.
  _findCounterpart(side, candidate) {
    const {min, max} = this.rangeSpan;
    const otherSide = 1 - side;
    const windowStart = addDays(candidate, side === 0 ? min : -max);
    const windowEnd = addDays(candidate, side === 0 ? max : -min);
    // the other side's datepicker may not exist yet while the first one is
    // under construction
    const otherDatepicker = this.datepickers[otherSide];
    const preferred = otherDatepicker ? otherDatepicker.dates[0] : undefined;

    let best;
    let bestDistance = Infinity;
    for (let day = windowStart; day <= windowEnd; day = addDays(day, 1)) {
      if (!this._isDayAvailable(otherSide, day)) {
        continue;
      }
      if (preferred === undefined) {
        return day;
      }
      const distance = Math.abs(calendarDayDiff(day, preferred));
      if (distance < bestDistance || (distance === bestDistance && (best === undefined || day < best))) {
        best = day;
        bestDistance = distance;
      }
    }
    return best;
  }

  // Commit a candidate date entered on one side of the range (click on a day
  // cell, update() from the input field, setDate() or the Enter key).
  // newDates is the result of Datepicker's input processing: undefined for
  // invalid input, [] for an explicit clear, or [timeValue] for a candidate.
  // When the candidate is disabled or has no feasible counterpart, both
  // sides' dates, the input text, the range highlight and the events are
  // left untouched.
  _setSideDate(side, newDates, options = {}) {
    const datepicker = this.datepickers[side];
    if (!newDates) {
      // invalid input: keep the current selection as it is
      if (options.revert) {
        datepicker.refresh('input');
      }
      return;
    }
    if (newDates.length === 0) {
      // an explicit clear on either side clears both sides
      this._applyRange(undefined, undefined);
      return;
    }
    const candidate = newDates[0];
    if (candidate === datepicker.dates[0]) {
      // no change: only normalize the input text like Datepicker.setDate()
      datepicker.refresh('input');
      return;
    }
    if (!this._isDayAvailable(side, candidate)) {
      return;
    }
    const counterpart = this._findCounterpart(side, candidate);
    if (counterpart === undefined) {
      return;
    }
    const changed = side === 0
      ? this._applyRange(candidate, counterpart)
      : this._applyRange(counterpart, candidate);
    if (changed && options.autohide) {
      datepicker.hide();
    }
  }

  // Replace the current range with a new one atomically: both datepickers'
  // dates, the input fields and the calendars are made consistent first,
  // then a changeDate event is fired on each changed input, start side
  // first. Returns whether the selection actually changed.
  _applyRange(newStart, newEnd) {
    const [datepicker0, datepicker1] = this.datepickers;
    const startChanged = datepicker0.dates[0] !== newStart;
    const endChanged = datepicker1.dates[0] !== newEnd;
    if (!startChanged && !endChanged) {
      return false;
    }
    this._updating = true;
    this._syncDatepickers(newStart, newEnd);
    if (startChanged) {
      triggerDatepickerEvent(datepicker0, 'changeDate');
    }
    if (endChanged) {
      triggerDatepickerEvent(datepicker1, 'changeDate');
    }
    delete this._updating;
    return true;
  }

  // Make both datepickers' dates, input fields and calendars reflect the
  // given range without firing any event
  _syncDatepickers(newStart, newEnd) {
    this.datepickers.forEach((datepicker, index) => {
      const date = index === 0 ? newStart : newEnd;
      datepicker.dates = date === undefined ? [] : [date];
      const {config, inputField, picker} = datepicker;
      if (inputField) {
        inputField.value = date === undefined
          ? ''
          : formatDate(date, config.format, config.locale);
      }
      picker.update().render();
    });
  }

  // Re-solve the current selection after the disable rules or the span were
  // changed: keep the start date and repair the end date to the nearest
  // feasible one; clear both when the start date has no feasible range
  _resolveSelection() {
    const [rangeStart] = this.dates;
    if (rangeStart === undefined) {
      if (this.dates[1] !== undefined) {
        this._applyRange(undefined, undefined);
      }
      return;
    }
    if (this._isDayAvailable(0, rangeStart)) {
      const counterpart = this._findCounterpart(0, rangeStart);
      if (counterpart !== undefined) {
        this._applyRange(rangeStart, counterpart);
        return;
      }
    }
    this._applyRange(undefined, undefined);
  }

  // Move a calendar's focused date to the reachable day closest to the
  // current one (the earlier one when tied). When no reachable day exists,
  // the focus is left as it is; the commit path prevents the Enter key from
  // producing a selection in that case.
  _moveFocusToReachableDay(datepicker, side) {
    const {picker} = datepicker;
    const viewDate = picker.viewDate;
    if (this.isDayReachable(side, viewDate)) {
      return;
    }
    const {minDate, maxDate} = datepicker.config;
    for (let offset = 1; ; offset++) {
      const earlier = addDays(viewDate, -offset);
      const later = addDays(viewDate, offset);
      const earlierInRange = isInRange(earlier, minDate, maxDate);
      const laterInRange = isInRange(later, minDate, maxDate);
      if (!earlierInRange && !laterInRange) {
        return;
      }
      if (earlierInRange && this.isDayReachable(side, earlier)) {
        picker.changeFocus(earlier).render();
        return;
      }
      if (laterInRange && this.isDayReachable(side, later)) {
        picker.changeFocus(later).render();
        return;
      }
    }
  }
}
