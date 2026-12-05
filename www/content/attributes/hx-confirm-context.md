+++
title = "hx-confirm-context"
description = """\
  The hx-confirm-context attribute opts a form (or other request element) into an independent
  submission context for the asynchronous htmx:confirm flow. Each activation freezes its
  triggering submit button and a snapshot of the form values at trigger time, so confirming
  queued dialogs out of order restores the correct button and values."""
+++

The `hx-confirm-context` attribute makes htmx capture an **independent submission context** for
every activation that enters the asynchronous [`htmx:confirm`](@/attributes/hx-confirm.md) flow.

It is an explicit opt-in: forms without the attribute (and with the default
`htmx.config.confirmContext = false`) keep htmx's historical timing, where request parameters
and the last clicked button are resolved when the request is actually issued.

## Why it is needed

A form can contain several submit buttons that differ in `formaction`, `formmethod` and
`name`/`value` — for example a **Save draft** button and a **Publish** button. When the page
takes over `htmx:confirm` and shows its own confirmation dialog, two activations can be waiting
at the same time:

1. The user clicks **Save draft**; htmx records the button and fires `htmx:confirm`.
2. The user clicks **Publish**; the shared `lastButtonClicked` state now points at Publish.
3. The user confirms the **Publish** dialog first, then the **Save draft** dialog.

Without a context, resuming the Save activation re-reads the shared last button and the live
form values, so it can borrow Publish's `formaction`/`name`/`value` and any edits made while the
dialogs were open. With `hx-confirm-context`, each activation owns a frozen context and restores
exactly what triggered it.

## What is captured

At trigger time — before `htmx:confirm` is dispatched — htmx snapshots, for that activation only:

* the triggering button's `formaction`, `formmethod`, `name` and `value`, copied as plain strings;
* a `FormData` snapshot of the request parameters. Ordinary string values are copied by value, so
  later edits to text inputs do not affect the snapshot;
* `File`/`Blob` entries keep the **original object reference** — file contents are never serialized
  or copied into strings;
* the result of native validation (the form's `novalidate` and the button's `formnovalidate`
  rules are honored).

If native validation fails, `htmx:validation:halted` is fired, no `htmx:confirm` event is sent to
the page and no resumable context is left behind — so an invalid submission can never become a
request later.

## Enabling it

Put the attribute on the form (or on any element htmx resolves the request for); it is inherited
by ancestors like other `hx-*` attributes:

```html
<form hx-post="/documents" hx-confirm-context="true">
  <input name="title" value="Draft">
  <button name="action" value="save-draft"
          formaction="/documents/save-draft" formmethod="post">Save draft</button>
  <button name="action" value="publish"
          formaction="/documents/publish" formmethod="post">Publish</button>
</form>
```

A bare attribute or the values `true`, `1`, `on`, `yes` enable it; `false`, `0`, `off` and `no`
disable it for that subtree. The global default can be changed with:

```js
htmx.config.confirmContext = true
```

An explicit `hx-confirm-context="false"` on an element overrides a global `true`.

## The htmx:confirm event detail

When the context is active, the [`htmx:confirm`](@/events.md#htmx:confirm) event detail carries:

* `context` (and the alias `submissionContext`): the frozen context with `id`, `verb`, `path`,
  `formData` (the snapshot), `errors` and `button` (the plain-string button descriptor);
* `issueRequest(skipConfirmation)`: the resumption callback bound to **this** context. Calling the
  same callback more than once (for example a double-click on the custom confirm button) issues
  the request at most once;
* the usual `question`, `target`, `elt`, `path`, `verb`, `triggeringEvent` and `etc` properties.

The page-owned confirmation layer only needs to call `evt.detail.issueRequest(true)` when its
dialog is confirmed, and simply never call it when the dialog is cancelled — in which case no
request is sent.

See the [two-button out-of-order confirmation example](@/examples/confirm-context.md) for a
complete vanilla JavaScript modal queue.

## Notes

* `hx-confirm-context` only changes value/button resolution for activations that go through the
  confirm path; requests without a pending confirmation keep the existing behavior.
* The snapshot is taken when the activation is triggered, so values are not affected by edits,
  removal of the trigger button, or additional submissions made while a confirmation is open;
  each new submit creates its own context.
* File inputs are preserved by reference; use `hx-encoding="multipart/form-data"` (or
  `enctype="multipart/form-data"`) as usual when uploading files.
