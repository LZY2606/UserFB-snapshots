## flatpickr - javascript datetime picker
[![Actions Status](https://github.com/flatpickr/flatpickr/workflows/GitHub%20Actions/badge.svg)](https://github.com/flatpickr/flatpickr/actions)

[![Coverage](https://coveralls.io/repos/github/chmln/flatpickr/badge.svg?branch=master)](https://coveralls.io/github/chmln/flatpickr)
[![npm version](https://badge.fury.io/js/flatpickr.svg)](https://www.npmjs.com/package/flatpickr)
[![CDNJS](https://img.shields.io/cdnjs/v/flatpickr.svg)](https://cdnjs.com/libraries/flatpickr)
[![License](https://img.shields.io/badge/license-MIT-blue.svg?style=plastic)](https://raw.githubusercontent.com/flatpickr/flatpickr/master/LICENSE.md)


![blue](https://cloud.githubusercontent.com/assets/11352152/14549371/3cbb65da-028d-11e6-976d-a6f63f32061f.PNG)
![green](https://cloud.githubusercontent.com/assets/11352152/14549373/3cbe975a-028d-11e6-9192-43975f0146da.PNG)
![confetti](https://cloud.githubusercontent.com/assets/11352152/14549440/de9bf55e-028d-11e6-9271-46782a99efea.PNG)
![red](https://cloud.githubusercontent.com/assets/11352152/14549374/3cc01102-028d-11e6-9ff4-0cf208a310c4.PNG)
![default](https://cloud.githubusercontent.com/assets/11352152/14549370/3cadb750-028d-11e6-818d-c6a1bc6349fc.PNG)
![dark](https://cloud.githubusercontent.com/assets/11352152/14549372/3cbc8514-028d-11e6-8daf-ec1ba01c9d7e.PNG)


## Motivation
Almost every large SPA or project involves date and time input. Browser's native implementations of those are inconsistent and limited in functionality. Most other libraries require you to pull in heavy dependencies like jQuery, Bootstrap, and moment.js. I wanted something that was good-looking out of the box, dependency-free, powerful, and extensible.

Feature overview:

- Dependency-free (no bloated bundles)
- Simple, polished UX
- Date + time input
- Range selections
- Ability to select multiple dates
- Can be used as just a time picker
- Display dates in a human-friendly format
- Easily disable specific dates, date ranges, or any date using arbitrary logic
- Week numbers
- 51 locales
- 8 colorful themes (incl. dark and material)
- Numerous plugins
- Libraries available for React, Angular, Vue, Ember, and more

![](https://user-images.githubusercontent.com/11352152/36033089-f37dc1d0-0d7d-11e8-8ec4-c7a56d1ff92e.png)

flatpickr provides more functionality at a fraction of the size of other libraries.

## Compatibility
IE9 and up, Edge, iOS Safari 6+, Chrome 8+, Firefox 6+

## Install & Use

Demos and documentation: https://flatpickr.js.org

See also:
* [angular2+-flatpickr addon](https://github.com/mezoistvan/ng2-flatpickr)
* [angularJS-flatpickr addon](https://www.npmjs.com/package/angular-flatpickr)
* [ember-flatpickr addon](https://www.npmjs.com/package/ember-flatpickr)
* [Preact Component](https://github.com/molnarmark/preact-flatpickr)
* [React Component](https://github.com/coderhaoxin/react-flatpickr)
* [Stimulus.js Controller](https://github.com/adrienpoly/stimulus-flatpickr)
* [Svelte Component](https://github.com/jacobmischka/svelte-flatpickr)
* [vue-flatpickr component](https://github.com/ankurk91/vue-flatpickr-component)
* [lit-flatpickr component](https://github.com/Matsuuu/lit-flatpickr)

## Supporting flatpickr

flatpickr will never change its license, pester users for donations, or engage in other user-hostile behavior.

Nevertheless, if you enjoyed working with this library or if its made your life easier, you can buy me a cup of coffee :)

<a href='https://ko-fi.com/A3381DJ9' target='_blank'><img height='36' style='border:0px;height:36px;' src='https://az743702.vo.msecnd.net/cdn/kofi4.png?v=0' border='0' alt='Buy Me a Coffee at ko-fi.com' /></a>

## Zone tables (`zoneTable`)

By default flatpickr renders and parses dates in the browser host timezone. Pass an optional
`zoneTable` to edit a fixed region's **civil time** instead. The table is fully local and
deterministic — it never uses the network or the host's named timezone database.

```ts
const transitionAt = Date.UTC(2026, 2, 29, 1, 0, 0); // 2026-03-29T01:00:00.000Z

fp = flatpickr("#datetime", {
  enableTime: true,
  time_24hr: true,
  dateFormat: "Y-m-d H:i",
  zoneTable: {
    name: "Demo/Forward (+01 -> +02)",
    initialOffsetMinutes: 60, // offset before the first transition
    transitions: [
      { atUtc: transitionAt, offsetMinutes: 120 }, // effective from atUtc (inclusive)
    ],
  },
});
```

Contract:

- `atUtc` values are strictly increasing UTC epoch milliseconds; `offsetMinutes` applies from
  that instant onward. Before the first transition `initialOffsetMinutes` is used; after the last
  transition the last offset continues. With `transitions: []` the initial offset applies everywhere.
- The calendar, day labels, aria labels and time box show the region's civil time, while
  `selectedDates` (and `Z`-formatted / ISO values) hold the **true UTC instants**.
- A forward jump that skips a civil time makes submission fail with a readable `ZoneError`
  (`code: "FLATPICKR_ZONE_GAP"`); the previous value is restored and no `change` event fires.
- A backward jump that repeats a civil time opens an explicit two-option chooser, each option
  labeled with its UTC offset and ISO instant. The first candidate is never selected by default;
  no `change` fires until the user picks one, and Cancel/Escape/outside-click restores the
  previous value.
- Mouse clicks, keyboard navigation/Enter, the time spinners, `allowInput` text entry and
  `setDate` all go through the same civil-time resolution path. A `setDate` string ending in `Z`
  (or a `GMT` suffix), a `Date` or a timestamp is a determined instant and bypasses civil
  resolution. Range endpoints are ordered by UTC milliseconds and may keep both occurrences of
  the same displayed civil time across a transition.

Types are exported as `flatpickr.Options.ZoneTable`, `ZoneTransition`, `ZoneCandidate`,
`ZoneCivilParts` and `ZoneResolution` (and as named type exports from `src/index.ts`).

A local interactive page covering the `+60 → +120`, `+120 → +60` and no-transition tables is
`zone-demo.html` (build first with `npm run build`, or run `npm start` and open
`http://127.0.0.1:8000/zone-demo.html`). The behavior is covered by
`__tests__/src/zoneTable.spec.ts` (`npm test`); `task_support/zone_verify.cjs` additionally
checks the built bundle and the demo page under `TZ=UTC|America/New_York|Asia/Shanghai`.

