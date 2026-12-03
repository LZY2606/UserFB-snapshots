import { assert } from "@open-wc/testing"
import { FetchMethod, FetchRequest } from "../../http/fetch_request"

let container, target, originalFetch

setup(() => {
  container = document.createElement("div")
  target = document.createElement("a")
  container.append(target)
  document.body.append(container)
  originalFetch = window.fetch
})

teardown(() => {
  window.fetch = originalFetch
  container.remove()
})

const tick = () => new Promise(resolve => setTimeout(resolve, 0))
const htmlResponse = (body, init = {}) =>
  new Response(body, { headers: { "Content-Type": "text/html" }, ...init })

test("two consumers share one underlying GET and each receive their own response", async () => {
  const url = new URL("/shared", document.baseURI)
  const calls = controlledFetch()
  const rootEvents = []
  const consumerEvents = []
  const root = new FetchRequest(delegateFor(rootEvents), FetchMethod.get, url, new URLSearchParams(), target)
  const consumer = new FetchRequest(delegateFor(consumerEvents), FetchMethod.get, url, new URLSearchParams(), target)
  adoptFrom(container, url.pathname, () => root)

  const rootResult = root.perform()
  const consumerResult = consumer.perform()
  await tick()

  assert.lengthOf(calls, 1)
  calls[0].resolve(htmlResponse("Shared"))

  const [rootResponse, consumerResponse] = await Promise.all([rootResult, consumerResult])

  assert.notStrictEqual(rootResponse.response, consumerResponse.response)
  assert.equal(await rootResponse.responseText, "Shared")
  assert.equal(await consumerResponse.responseText, "Shared")
  assert.deepEqual(names(rootEvents), ["success", "finished"])
  assert.deepEqual(names(consumerEvents), ["success", "finished"])
})

test("canceling one consumer ends only its wait while the other consumers continue", async () => {
  const url = new URL("/branch-cancel", document.baseURI)
  const calls = controlledFetch()
  const root = new FetchRequest(delegateFor([]), FetchMethod.get, url, new URLSearchParams(), target)
  const firstEvents = []
  const secondEvents = []
  const first = new FetchRequest(delegateFor(firstEvents), FetchMethod.get, url, new URLSearchParams(), target)
  const second = new FetchRequest(delegateFor(secondEvents), FetchMethod.get, url, new URLSearchParams(), target)
  adoptFrom(container, url.pathname, () => root)

  const rootResult = root.perform()
  const firstResult = first.perform()
  const secondResult = second.perform()
  await tick()

  first.cancel()
  assert.isFalse(root.abortSignal.aborted)
  assert.isFalse(calls[0].options.signal.aborted)

  calls[0].resolve(htmlResponse("Shared"))

  assert.isUndefined(await firstResult)
  const [rootResponse, secondResponse] = await Promise.all([rootResult, secondResult])

  assert.isFalse(root.abortSignal.aborted)
  assert.equal(await secondResponse.responseText, "Shared")
  assert.equal(await rootResponse.responseText, "Shared")
  assert.deepEqual(names(firstEvents), ["finished"])
  assert.deepEqual(names(secondEvents), ["success", "finished"])
})

test("the underlying request is only aborted once the last holder gives up", async () => {
  const url = new URL("/last-holder", document.baseURI)
  const calls = controlledFetch()
  const root = new FetchRequest(delegateFor([]), FetchMethod.get, url, new URLSearchParams(), target)
  const first = new FetchRequest(delegateFor([]), FetchMethod.get, url, new URLSearchParams(), target)
  const second = new FetchRequest(delegateFor([]), FetchMethod.get, url, new URLSearchParams(), target)
  adoptFrom(container, url.pathname, () => root)

  root.perform()
  first.perform()
  second.perform()
  await tick()

  root.cancel()
  assert.isFalse(calls[0].options.signal.aborted)
  first.cancel()
  assert.isFalse(calls[0].options.signal.aborted)
  second.cancel()
  assert.isTrue(calls[0].options.signal.aborted)

  calls[0].resolve(htmlResponse("Never read"))
})

test("every holder reads the full body independently and keeps the response metadata", async () => {
  const url = new URL("/streaming", document.baseURI)
  const calls = controlledFetch()
  let bodyController
  const body = new ReadableStream({
    start(controller) {
      bodyController = controller
    }
  })
  const sharedResponse = new Response(body, {
    status: 207,
    statusText: "Multi-Status",
    headers: { "Content-Type": "text/html", "X-Trace": "shared" }
  })
  Object.defineProperty(sharedResponse, "redirected", { value: true })
  Object.defineProperty(sharedResponse, "url", { value: new URL("/redirected", document.baseURI).href })

  const root = new FetchRequest(delegateFor([]), FetchMethod.get, url, new URLSearchParams(), target)
  const first = new FetchRequest(delegateFor([]), FetchMethod.get, url, new URLSearchParams(), target)
  const second = new FetchRequest(delegateFor([]), FetchMethod.get, url, new URLSearchParams(), target)
  adoptFrom(container, url.pathname, () => root)

  const results = Promise.all([root.perform(), first.perform(), second.perform()])
  await tick()
  calls[0].resolve(sharedResponse)
  const responses = await results

  bodyController.enqueue(new TextEncoder().encode("Hello "))
  bodyController.enqueue(new TextEncoder().encode("World"))
  bodyController.close()

  const bodies = await Promise.all(responses.map(response => response.responseHTML))
  assert.deepEqual(bodies, ["Hello World", "Hello World", "Hello World"])
  for (const response of responses) {
    assert.equal(response.statusCode, 207)
    assert.equal(response.header("X-Trace"), "shared")
    assert.isTrue(response.redirected)
    assert.equal(response.location.pathname, "/redirected")
  }
})

test("a response completed by the source request still supplies a full body to a later consumer", async () => {
  const url = new URL("/completed", document.baseURI)
  const calls = controlledFetch()
  const root = new FetchRequest(delegateFor([]), FetchMethod.get, url, new URLSearchParams(), target)
  adoptFrom(container, url.pathname, () => root)

  const rootResult = root.perform()
  await tick()
  calls[0].resolve(htmlResponse("Cached"))
  const rootResponse = await rootResult
  assert.equal(await rootResponse.responseText, "Cached")

  const lateEvents = []
  const late = new FetchRequest(delegateFor(lateEvents), FetchMethod.get, url, new URLSearchParams(), target)
  const lateResponse = await late.perform()

  assert.lengthOf(calls, 1)
  assert.equal(await lateResponse.responseText, "Cached")
  assert.deepEqual(names(lateEvents), ["success", "finished"])
})

test("a network failure runs each consumer's own error and requestFinished callbacks", async () => {
  const url = new URL("/network-error", document.baseURI)
  const calls = controlledFetch()
  const rootEvents = []
  const firstEvents = []
  const secondEvents = []
  const root = new FetchRequest(delegateFor(rootEvents), FetchMethod.get, url, new URLSearchParams(), target)
  const first = new FetchRequest(delegateFor(firstEvents), FetchMethod.get, url, new URLSearchParams(), target)
  const second = new FetchRequest(delegateFor(secondEvents), FetchMethod.get, url, new URLSearchParams(), target)
  adoptFrom(container, url.pathname, () => root)

  const results = Promise.all([root.perform(), first.perform(), second.perform()])
  await tick()
  const error = new TypeError("Network failed")
  calls[0].reject(error)
  await results

  for (const events of [rootEvents, firstEvents, secondEvents]) {
    assert.deepEqual(names(events), ["error", "finished"])
    assert.strictEqual(events[0].error, error)
    assert.lengthOf(events.filter(event => event.type === "success"), 0)
  }
})

test("a canceled consumer never runs its success callback when the response arrives late", async () => {
  const url = new URL("/late", document.baseURI)
  const calls = controlledFetch()
  const rootEvents = []
  const consumerEvents = []
  const root = new FetchRequest(delegateFor(rootEvents), FetchMethod.get, url, new URLSearchParams(), target)
  const consumer = new FetchRequest(delegateFor(consumerEvents), FetchMethod.get, url, new URLSearchParams(), target)
  adoptFrom(container, url.pathname, () => root)

  const rootResult = root.perform()
  const consumerResult = consumer.perform()
  await tick()
  consumer.cancel()
  calls[0].resolve(htmlResponse("Late"))

  assert.isUndefined(await consumerResult)
  await rootResult
  assert.deepEqual(names(consumerEvents), ["finished"])
  assert.deepEqual(names(rootEvents), ["success", "finished"])
})

test("a request cannot adopt itself", async () => {
  const url = new URL("/self-adoption", document.baseURI)
  const calls = controlledFetch()
  const events = []
  const request = new FetchRequest(delegateFor(events), FetchMethod.get, url, new URLSearchParams(), target)
  container.addEventListener("turbo:before-fetch-request", event => {
    if (event.detail.url.pathname === url.pathname) event.detail.fetchRequest = request
  })

  await request.perform()

  assert.lengthOf(calls, 0)
  assert.equal(events[0].type, "error")
  assert.match(events[0].error.message, /itself/)
  assert.deepEqual(names(events), ["error", "finished"])
})

test("an adoption chain that would form a cycle is rejected", async () => {
  const url = new URL("/cycle", document.baseURI)
  const calls = controlledFetch()
  const root = new FetchRequest(delegateFor([]), FetchMethod.get, url, new URLSearchParams(), target)
  const middle = new FetchRequest(delegateFor([]), FetchMethod.get, url, new URLSearchParams(), target)
  let cycleAttempt = false
  container.addEventListener("turbo:before-fetch-request", event => {
    if (event.detail.fetchOptions === middle.fetchOptions) event.detail.fetchRequest = root
    if (cycleAttempt && event.detail.fetchOptions === root.fetchOptions) event.detail.fetchRequest = middle
  })

  const rootResult = root.perform()
  const middleResult = middle.perform()
  await tick()
  assert.lengthOf(calls, 1)
  calls[0].resolve(htmlResponse("Shared"))
  await middleResult

  // Re-running the root while supplying the middle request would close the loop
  // root -> middle -> root, so it must be rejected without another fetch.
  const cyclicEvents = []
  root.delegate = delegateFor(cyclicEvents)
  cycleAttempt = true
  await root.perform()

  assert.lengthOf(calls, 1)
  assert.equal(cyclicEvents[0].type, "error")
  assert.match(cyclicEvents[0].error.message, /cycle/)
  assert.deepEqual(names(cyclicEvents), ["error", "finished"])
  await rootResult
})

test("an already canceled adopter gives up immediately without aborting the shared request", async () => {
  const url = new URL("/pre-canceled", document.baseURI)
  const calls = controlledFetch()
  const root = new FetchRequest(delegateFor([]), FetchMethod.get, url, new URLSearchParams(), target)
  const consumerEvents = []
  const consumer = new FetchRequest(delegateFor(consumerEvents), FetchMethod.get, url, new URLSearchParams(), target)
  adoptFrom(container, url.pathname, () => root)

  const rootResult = root.perform()
  consumer.cancel()
  const consumerResult = consumer.perform()
  await tick()
  calls[0].resolve(htmlResponse("Shared"))

  assert.isUndefined(await consumerResult)
  await rootResult
  assert.isFalse(root.abortSignal.aborted)
  assert.isFalse(calls[0].options.signal.aborted)
  assert.deepEqual(names(consumerEvents), ["finished"])
})

test("an ordinary unshared request keeps its immediate cancellation behavior", async () => {
  const url = new URL("/ordinary", document.baseURI)
  const calls = controlledFetch()
  const request = new FetchRequest(delegateFor([]), FetchMethod.get, url, new URLSearchParams(), target)

  const result = request.perform()
  await tick()
  calls[0].resolve(htmlResponse("Ordinary"))
  const response = await result
  request.cancel()

  assert.isTrue(calls[0].options.signal.aborted)
  assert.equal(await response.responseText, "Ordinary")
})

function controlledFetch() {
  const calls = []
  window.fetch = (href, options) => {
    let resolve, reject
    const promise = new Promise((resolvePromise, rejectPromise) => {
      resolve = resolvePromise
      reject = rejectPromise
    })
    calls.push({ href, options, resolve, reject })
    return promise
  }
  return calls
}

function adoptFrom(element, pathname, provider) {
  element.addEventListener("turbo:before-fetch-request", event => {
    if (event.detail.url.pathname === pathname && !event.detail.fetchRequest) {
      const adopted = provider(event)
      if (adopted && adopted.fetchOptions !== event.detail.fetchOptions) {
        event.detail.fetchRequest = adopted
      }
    }
  })
}

function delegateFor(events) {
  return {
    prepareRequest() {},
    requestStarted() {},
    requestSucceededWithResponse(request, response) {
      events.push({ type: "success", request, response })
    },
    requestFailedWithResponse(request, response) {
      events.push({ type: "failure", request, response })
    },
    requestPreventedHandlingResponse() {},
    requestErrored(request, error) {
      events.push({ type: "error", request, error })
    },
    requestFinished(request) {
      events.push({ type: "finished", request })
    }
  }
}

function names(events) {
  return events.map(event => event.type)
}
