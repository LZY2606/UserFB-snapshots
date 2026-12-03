import { FetchResponse } from "./fetch_response"
import { expandURL } from "../core/url"
import { dispatch } from "../util"
import { fetch } from "./fetch"

export function fetchMethodFromString(method) {
  switch (method.toLowerCase()) {
    case "get":
      return FetchMethod.get
    case "post":
      return FetchMethod.post
    case "put":
      return FetchMethod.put
    case "patch":
      return FetchMethod.patch
    case "delete":
      return FetchMethod.delete
  }
}

export const FetchMethod = {
  get: "get",
  post: "post",
  put: "put",
  patch: "patch",
  delete: "delete"
}

export function fetchEnctypeFromString(encoding) {
  switch (encoding.toLowerCase()) {
    case FetchEnctype.multipart:
      return FetchEnctype.multipart
    case FetchEnctype.plain:
      return FetchEnctype.plain
    default:
      return FetchEnctype.urlEncoded
  }
}

export const FetchEnctype = {
  urlEncoded: "application/x-www-form-urlencoded",
  multipart: "multipart/form-data",
  plain: "text/plain"
}

// Coordinates the consumers of one underlying network request. The request that
// initiated the fetch and every request that adopted it each hold a lease, so a
// single GET can be shared by prefetch and navigation without duplicating the
// download. The underlying request is only aborted once every holder has given
// up, and every holder receives its own readable Response so consuming one body
// can never exhaust the bodies of the remaining consumers.
class SharedFetchLease {
  #holders = new Set()
  #spareBody = null

  // networkController drives the underlying fetch and is only aborted once the
  // last holder gives up. It is absent for a request whose response was supplied
  // directly rather than fetched here.
  constructor(rootResponse, networkController = null) {
    this.rootResponse = rootResponse
    this.networkController = networkController
  }

  get holderCount() {
    return this.#holders.size
  }

  addHolder(request) {
    this.#holders.add(request)
    return () => this.#release(request)
  }

  #release(request) {
    if (!this.#holders.delete(request)) return

    // The last holder leaving ends the underlying transfer; until then each
    // holder's own abortSignal is the only thing that stops its wait.
    if (this.#holders.size === 0) this.networkController?.abort()
  }

  // Resolves to a Response whose body is private to the requesting holder.
  // Response bodies can only be consumed once, so the shared body is split with
  // ReadableStream.tee() before anyone can read it; status, headers and the
  // redirect metadata are copied onto each Response.
  responseFor(request) {
    return this.rootResponse.then((response) => this.#branchResponse(request, response))
  }

  #branchResponse(request, response) {
    if (this.#holders.has(request) && !request.abortSignal.aborted && response.body) {
      if (this.#spareBody === null) this.#spareBody = response.body

      try {
        const [holderBody, remainingBody] = this.#spareBody.tee()
        this.#spareBody = remainingBody

        return copyResponse(response, holderBody)
      } catch {
        // The shared body was already locked or consumed outside the lease, so
        // there is nothing left to branch and the original response is all that
        // remains for this holder.
      }
    }

    return response
  }
}

function copyResponse(response, body) {
  const copy = new Response(body, {
    status: response.status,
    statusText: response.statusText,
    headers: response.headers
  })

  Object.defineProperty(copy, "redirected", { value: response.redirected })
  Object.defineProperty(copy, "url", { value: response.url })

  return copy
}

export class FetchRequest {
  abortController = new AbortController()
  #networkController = null
  #resolveRequestPromise = (_value) => {}
  #adoptedRequest = null
  #lease = null
  #releaseLease = null

  constructor(delegate, method, location, requestBody = new URLSearchParams(), target = null, enctype = FetchEnctype.urlEncoded) {
    const [url, body] = buildResourceAndBody(expandURL(location), method, requestBody, enctype)

    this.delegate = delegate
    this.url = url
    this.target = target
    this.fetchOptions = {
      credentials: "same-origin",
      redirect: "follow",
      method: method.toUpperCase(),
      headers: { ...this.defaultHeaders },
      body: body,
      signal: this.abortSignal,
      referrer: this.delegate.referrer?.href
    }
    this.enctype = enctype
  }

  get method() {
    return this.fetchOptions.method
  }

  set method(value) {
    const fetchBody = this.isSafe ? this.url.searchParams : this.fetchOptions.body || new FormData()
    const fetchMethod = fetchMethodFromString(value) || FetchMethod.get

    this.url.search = ""

    const [url, body] = buildResourceAndBody(this.url, fetchMethod, fetchBody, this.enctype)

    this.url = url
    this.fetchOptions.body = body
    this.fetchOptions.method = fetchMethod.toUpperCase()
  }

  get headers() {
    return this.fetchOptions.headers
  }

  set headers(value) {
    this.fetchOptions.headers = value
  }

  get body() {
    if (this.isSafe) {
      return this.url.searchParams
    } else {
      return this.fetchOptions.body
    }
  }

  set body(value) {
    this.fetchOptions.body = value
  }

  get location() {
    return this.url
  }

  get params() {
    return this.url.searchParams
  }

  get entries() {
    return this.body ? Array.from(this.body.entries()) : []
  }

  // A shared request stays alive while another consumer holds its lease. Only
  // the last holder aborts the underlying fetch; requests without adopters keep
  // their original, immediate cancellation behavior.
  cancel() {
    this.abortController.abort()
    this.#surrenderLease()
  }

  #surrenderLease() {
    const release = this.#releaseLease
    this.#releaseLease = null
    this.#lease = null
    this.#adoptedRequest = null
    release?.()
  }

  async perform() {
    const { fetchOptions } = this
    this.delegate.prepareRequest(this)
    const event = await this.#allowRequestToBeIntercepted(fetchOptions)
    try {
      this.delegate.requestStarted(this)

      if (event.detail.fetchRequest) {
        const adoptedRequest = event.detail.fetchRequest
        this.#adopt(adoptedRequest)
        if (this.abortSignal.aborted) {
          this.response = adoptedRequest.response
          this.#surrenderLease()
        } else {
          this.response = this.#lease.responseFor(this)
        }
      } else {
        this.#surrenderLease()
        this.#networkController = new AbortController()
        if (this.abortSignal.aborted) this.#networkController.abort()
        const networkOptions = { ...fetchOptions, signal: this.#networkController.signal }
        const responsePromise = fetch(this.url.href, networkOptions)
        this.#lease = new SharedFetchLease(responsePromise, this.#networkController)
        this.#releaseLease = this.#lease.addHolder(this)
        this.response = this.#lease.responseFor(this)
      }

      const response = await this.response
      if (this.abortSignal.aborted) return
      return await this.receive(response)
    } catch (error) {
      if (error.name !== "AbortError") {
        if (this.#willDelegateErrorHandling(error)) {
          this.delegate.requestErrored(this, error)
        }
      }
    } finally {
      this.delegate.requestFinished(this)
    }
  }

  #adopt(request) {
    if (request === this) {
      throw new TypeError("A FetchRequest cannot adopt itself")
    }

    for (let holder = request; holder; holder = holder.#adoptedRequest) {
      if (holder === this) {
        throw new TypeError("A FetchRequest cannot adopt a request that forms a cycle")
      }
    }

    const lease = request.#lease ?? this.#leaseFromChain(request) ?? this.#materializeLease(request)

    if (!lease || lease.holderCount === 0) {
      throw new TypeError("The adopted FetchRequest is no longer available")
    }

    this.#surrenderLease()
    this.#adoptedRequest = request
    this.#lease = lease
    this.#releaseLease = lease.addHolder(this)
  }

  #leaseFromChain(request) {
    const seen = new Set()

    for (let current = request; current && !seen.has(current); current = current.#adoptedRequest) {
      seen.add(current)
      if (current.#lease) return current.#lease
    }
  }

  // A request whose response was supplied directly (for example, a prefetch
  // created before it was ever performed) still becomes the root of a lease so
  // adopters can share its download without reaching the network again.
  #materializeLease(request) {
    if (!request.response) return

    const lease = new SharedFetchLease(request.response)
    request.#lease = lease
    request.#releaseLease = lease.addHolder(request)

    return lease
  }

  async receive(response) {
    const fetchResponse = new FetchResponse(response)
    const event = dispatch("turbo:before-fetch-response", {
      cancelable: true,
      detail: { fetchResponse },
      target: this.target
    })
    let responseHandling
    if (event.defaultPrevented) {
      responseHandling = this.delegate.requestPreventedHandlingResponse(this, fetchResponse)
    } else if (fetchResponse.succeeded) {
      responseHandling = this.delegate.requestSucceededWithResponse(this, fetchResponse)
    } else {
      responseHandling = this.delegate.requestFailedWithResponse(this, fetchResponse)
    }
    Promise.resolve(responseHandling).catch((error) => {
      if (error?.name !== "AbortError") throw error
    })
    return fetchResponse
  }

  get defaultHeaders() {
    return {
      Accept: "text/html, application/xhtml+xml"
    }
  }

  get isSafe() {
    return isSafe(this.method)
  }

  get abortSignal() {
    return this.abortController.signal
  }

  // The signal actually passed to fetch(). It equals abortSignal for an
  // unshared request, but a shared request keeps its transfer alive until the
  // last lease holder gives up, so it can outlive this request's own abort.
  get networkSignal() {
    return this.#networkController?.signal ?? this.abortSignal
  }

  acceptResponseType(mimeType) {
    this.headers["Accept"] = [mimeType, this.headers["Accept"]].join(", ")
  }

  async #allowRequestToBeIntercepted(fetchOptions) {
    const requestInterception = new Promise((resolve) => (this.#resolveRequestPromise = resolve))
    const event = dispatch("turbo:before-fetch-request", {
      cancelable: true,
      detail: {
        fetchOptions,
        url: this.url,
        resume: this.#resolveRequestPromise
      },
      target: this.target
    })
    this.url = event.detail.url
    if (event.defaultPrevented) await requestInterception

    return event
  }

  #willDelegateErrorHandling(error) {
    const event = dispatch("turbo:fetch-request-error", {
      target: this.target,
      cancelable: true,
      detail: { request: this, error: error }
    })

    return !event.defaultPrevented
  }
}

export function isSafe(fetchMethod) {
  return fetchMethodFromString(fetchMethod) == FetchMethod.get
}

function buildResourceAndBody(resource, method, requestBody, enctype) {
  const searchParams =
    Array.from(requestBody).length > 0
      ? new URLSearchParams(entriesExcludingFiles(requestBody))
      : new URLSearchParams(resource.searchParams)

  if (isSafe(method)) {
    return [mergeIntoURLSearchParams(resource, searchParams), null]
  } else if (enctype == FetchEnctype.urlEncoded) {
    return [resource, searchParams]
  } else {
    return [resource, requestBody]
  }
}

function entriesExcludingFiles(requestBody) {
  const entries = []

  for (const [name, value] of requestBody) {
    if (value instanceof File) continue
    else entries.push([name, value])
  }

  return entries
}

function mergeIntoURLSearchParams(url, requestBody) {
  const searchParams = new URLSearchParams(entriesExcludingFiles(requestBody))

  url.search = searchParams.toString()

  return url
}
