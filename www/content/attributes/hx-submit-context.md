+++
title = "hx-submit-context"
description = """\
  The hx-submit-context attribute in htmx opts a form in to an independent submit context for asynchronous \
  confirmation flows, so each pending confirmation resumes with the button and input values captured at trigger \
  time."""
+++

The `hx-submit-context` attribute opts an element in to an *independent submit context* for the
[`htmx:confirm`](@/events.md#htmx:confirm) flow.  It is useful when a form can be submitted by more than one
button (for example "Save Draft" and "Publish", each with their own `formaction`, `formmethod` and
`name`/`value`) and the page takes over `htmx:confirm` to show its own asynchronous confirmation dialog.

Without this attribute, htmx resolves the submitting button and the input values when the request is
*resumed*.  If the user clicks two buttons in a row and confirms them out of order, both requests resolve
against the most recently clicked button (`lastButtonClicked`).  With `hx-submit-context="true"`, htmx
instead captures a submit context at *trigger* time:

* the verb and path, resolved from the triggering submitter's `formmethod`/`formaction`
* the input values, including the triggering submitter's `name`/`value` and the values of buttons
  associated with the form via the [`form`](https://developer.mozilla.org/docs/Web/HTML/Element/button#form)
  attribute
* the result of native validation

The captured `issueRequest` callback on the `htmx:confirm` event detail then resumes with that snapshot:

* plain string values are copied, so editing inputs, removing the submitter or submitting the form again
  while a confirmation is pending does not affect it
* `File` objects are kept as object references and are not serialized
* native validation runs before `htmx:confirm` is fired, so an invalid submission is halted with
  `htmx:validation:halted` and leaves no resumable request behind
* each `issueRequest` can only issue its request once; calling it again is a no-op, and never calling it
  (cancelling the confirmation) sends nothing

Here is an example of a page-owned confirmation dialog over a form with two submit buttons:

```html
<form hx-post="/entries" hx-submit-context="true">
  <input type="text" name="title">
  <button type="submit" name="action" value="save" formaction="/entries/draft">Save Draft</button>
  <button type="submit" name="action" value="publish" formaction="/entries/publish">Publish</button>
</form>
```

```javascript
htmx.on('htmx:confirm', (evt) => {
  evt.preventDefault()
  showConfirmDialog('Really submit?').then((confirmed) => {
    if (confirmed) {
      // resumes with the button and values captured when the user clicked
      evt.detail.issueRequest(true)
    }
  })
})
```

## Notes

* `hx-submit-context` is inherited and can be placed on a parent element
* elements that do not set `hx-submit-context="true"` keep the original behavior: the submitter and values
  are resolved when the request is issued
