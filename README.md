# [<img src="https://github.com/pqina/filepond-github-assets/blob/master/logo.svg" height="44" alt="FilePond"/>](https://filepond.com)

[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](https://github.com/pqina/filepond/blob/v/LICENSE)
[![npm version](https://badge.fury.io/js/filepond.svg?v5)](https://www.npmjs.com/package/filepond)
![npm](https://img.shields.io/npm/dt/filepond)
[![Discord](https://img.shields.io/discord/1422126182924554291?label=discord)](https://discord.gg/KTyymsrTrX)

A JavaScript library that can upload anything you throw at it, optimizes images for faster uploads, and offers a great, accessible, silky smooth user experience.

## Installing FilePond

Install the `filepond` package by running the following command in our terminal:

```
npm install filepond
```

## Quick Start

Wrap an `<input type="file">` with the `<file-pond>` custom element and then register the custom element using the `defineFilePond` function.

[Getting started](https://filepond.com/docs/start-here/getting-started)

```html
<form action="/upload" method="POST">
    <label for="my-file">Files</label>
    <file-pond>
        <input id="my-file" type="file" name="files" required />
    </file-pond>

    <button type="submit">Upload</button>
</form>

<script type="module">
    import { defineFilePond } from 'filepond';
    import { locale } from 'filepond/locales/en-gb.js';

    const elements = defineFilePond({
        locale,
    });
</script>
```

## Integrating FilePond With a Framework

When integrating with a framework like React, Svelte, Vue, or Angular we can use the `<file-pond>` custom element as if it were a Component.

[Framework integration](https://filepond.com/docs/start-here/framework-integration)

```tsx
import { useState } from 'react';

// FilePond imports
import { defineFilePond, type FilePondEntrySource, type FilePondElement } from 'filepond';
import { locale } from 'filepond/locales/en-gb.js';

// Optionally import React <file-pond> component types
import 'filepond/types/react';

// Define <file-pond> element and sets English locale
defineFilePond({
    locale,
});

export default function App() {
    // two-way data binding
    const [entries, setEntries] = useState<FilePondEntrySource[]>([
        new File(['hello'], 'world.txt', {
            type: 'text/plain',
        }),
    ]);

    // handle form submit
    function handleSubmit(e: React.SyntheticEvent<HTMLFormElement>) {
        e.preventDefault();

        console.log('submit', e);
    }

    return (
        <form onSubmit={handleSubmit} method="POST">
            <label htmlFor="my-files">Documents</label>
            <file-pond
                onentrieschange={({ detail: currentEntries }) => {
                    setEntries(currentEntries);
                }}
                entries={entries}
            >
                <input id="my-files" name="my-files" type="file" required multiple />
            </file-pond>

            <button type="submit">Sumbit</button>
        </form>
    );
}
```

## Waiting for stores before form submit

By default `<file-pond>` pushes the current form value (the server id returned by a store
extension such as `FormPostStore`, or the raw `File` when nothing is stored yet) to the native
form associated value immediately, and the browser submits the form as usual.

For pages where files are saved asynchronously and the server-returned string id is the only
valid form value, opt into **wait-for-submit** mode with the `wait-for-submit` attribute (or the
`waitForSubmit` property / `defineFilePond({ waitForSubmit: true })` option):

```html
<form action="/submit" method="POST">
    <file-pond name="documents" wait-for-submit>
        <!-- FormPostStore uploads each file and resolves to the server id -->
    </file-pond>
    <button type="submit">Submit</button>
</form>

<script type="module">
    import { defineFilePond } from 'filepond';
    import { FormPostStore } from 'filepond/extensions';

    defineFilePond({
        extensions: [[FormPostStore, { url: '/api/files', name: 'entry' }]],
        waitForSubmit: true,
    });
</script>
```

When the submit button is clicked the control:

1. Cancels the native submit and remembers the original `submitter`.
2. Snapshots the file set currently present in every wait-enabled control of the form (by entry
   id). Files added after the snapshot are not added to the wait.
3. Starts/waits for storage of the snapshot items. A shared per-form coordinator makes sure
   multiple `<file-pond>` controls in one form trigger exactly one resumed submission.
4. Resumes the native submission once with `form.requestSubmit(originalSubmitter)` after every
   snapshot item is stored (or removed / cleanly reverted).

If an item is removed while waiting, its late store success can never write back into the form
value (the gate resolves items against the live entry tree by id). A failed undo/release keeps
the real server id in the form value and blocks the submit; a store/validation failure or a
control disconnect ends the wait so the user can retry. Repeated submit clicks while a cycle is
running are swallowed and never cause a second submission.

A scripted, no-server demonstration with a controllable fake `XMLHttpRequest` (two controls,
removed-item late success, failed undo and retry) lives in `task_support/gate-scenarios/` and can
be run with:

```
node task_support/run-gate-scenarios.mjs
```

The browser-level coverage (real custom element, `ElementInternals` FormData and native submit) is
`test/ui/file-pond-wait-submit.test.js`, run as part of `npm test`.

## License

[MIT](LICENSE.md)
