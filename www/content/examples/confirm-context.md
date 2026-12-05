+++
title = "Independent Confirmation Contexts"
template = "demo.html"
+++

When one form has several submit buttons — each with its own `formaction`, `formmethod` and
`name`/`value` — and the page replaces `window.confirm` with its own asynchronous confirmation
dialog, two submissions can be waiting for confirmation at the same time. If the user confirms
them out of order, htmx's default timing re-reads the shared `lastButtonClicked` and the live form
values when each resume runs, so the earlier activation can borrow the later button.

Adding [`hx-confirm-context="true"`](/attributes/hx-confirm-context) to the form opts into an
independent snapshot per activation. Each [`htmx:confirm`](/events/#htmx:confirm) detail carries
its own `context` and an `issueRequest` callback bound to that snapshot; confirming the queued
dialogs in any order restores the correct button and values.

## The form with two distinct buttons

```html
<form id="document-form" hx-post="/api/document" hx-target="#result" hx-confirm-context="true">
  <label for="title">Title (edit it while a dialog is open — the snapshot is unaffected)</label>
  <input id="title" name="title" type="text" value="Draft title">

  <button id="save-draft" type="submit"
          name="action" value="save-draft"
          formaction="/api/save-draft" formmethod="post">
    Save draft
  </button>

  <button id="publish" type="submit"
          name="action" value="publish"
          formaction="/api/publish" formmethod="post">
    Publish
  </button>
</form>

<div id="result"></div>
<div id="confirm-queue"></div>
```

## A vanilla JavaScript confirmation queue

The page owns the confirmation layer. Every `htmx:confirm` event is prevented (so htmx does not
send immediately) and parked in a queue; the queue renders one Confirm/Cancel pair per activation.
Confirming calls that detail's `issueRequest(true)`; cancelling simply discards the detail and no
request is sent. The callback is idempotent, so a double click on Confirm cannot send twice.

```html
<script>
  const queueEl = document.getElementById('confirm-queue')
  const pending = []

  document.addEventListener('htmx:confirm', function (evt) {
    const detail = evt.detail
    if (detail.elt.id !== 'document-form') return

    // Take over the confirmation flow; the page shows its own modal/queue.
    evt.preventDefault()

    pending.push({ detail, resolved: false })
    renderQueue()
  })

  function renderQueue() {
    queueEl.innerHTML = ''

    pending.forEach(function (item, index) {
      const ctx = item.detail.context // frozen { id, path, verb, formData, button, ... }

      const row = document.createElement('div')
      row.textContent = '#' + (index + 1) + ' ' + ctx.id +
        ' -> ' + ctx.path + ' (' + ctx.button.name + '=' + ctx.button.value +
        ', title=' + ctx.formData.get('title') + ')'

      const confirmBtn = document.createElement('button')
      confirmBtn.textContent = 'Confirm'
      confirmBtn.addEventListener('click', function () {
        if (item.resolved) return
        item.resolved = true
        // Bound to THIS activation's snapshot; safe to call twice.
        item.detail.issueRequest(true)
        item.detail.issueRequest(true)
      })

      const cancelBtn = document.createElement('button')
      cancelBtn.textContent = 'Cancel'
      cancelBtn.addEventListener('click', function () {
        if (item.resolved) return
        item.resolved = true
        // Never call issueRequest: cancellation sends no request.
        pending.splice(pending.indexOf(item), 1)
        renderQueue()
      })

      row.appendChild(confirmBtn)
      row.appendChild(cancelBtn)
      queueEl.appendChild(row)
    })
  }
</script>
```

Now click **Save draft**, then **Publish**, and confirm the **Publish** queue item first: the
request goes to `/api/publish` with `action=publish` and the title as it was when Publish was
triggered. Confirming the Save item afterwards goes to `/api/save-draft` with `action=save-draft`
and the Save-time title — even if the title field was edited or the Save button was removed while
the dialogs were open. `File` inputs keep their original `File` objects in the snapshot rather
than being serialized.

Without `hx-confirm-context` (or with `htmx.config.confirmContext = false`), htmx keeps its
original value timing, so existing forms are completely unaffected.
