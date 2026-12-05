import type { Controller } from "./controller"

export type ActionDescriptorFilters = Record<string, ActionDescriptorFilter>
export type ActionDescriptorFilter = (options: ActionDescriptorFilterOptions) => boolean
type ActionDescriptorFilterOptions = {
  name: string
  value: boolean
  event: Event
  element: Element
  controller: Controller<Element>
}

export const defaultActionDescriptorFilters: ActionDescriptorFilters = {
  stop({ event, value }) {
    if (value) event.stopPropagation()

    return true
  },

  prevent({ event, value }) {
    if (value) event.preventDefault()

    return true
  },

  self({ event, value, element }) {
    if (value) {
      return element === event.target
    } else {
      return true
    }
  },
}

export interface ActionEventOptions extends AddEventListenerOptions {
  await?: boolean
}

export interface ActionDescriptor {
  eventTarget: EventTarget
  eventOptions: ActionEventOptions
  eventName: string
  identifier: string
  methodName: string
  keyFilter: string
  await: boolean
  once: boolean
}

export const keyboardEventNames = ["keydown", "keyup", "keypress"]

// capture nos.:                  1      1    2   2     3   3      4               4      5   5    6      6     7  7
const descriptorPattern = /^(?:(?:([^.]+?)\+)?(.+?)(?:\.(.+?))?(?:@(window|document))?->)?(.+?)(?:#([^:]+?))(?::(.+))?$/

export function parseActionDescriptorString(descriptorString: string): Partial<ActionDescriptor> {
  const source = descriptorString.trim()
  const matches = source.match(descriptorPattern) || []
  let eventName = matches[2]
  let keyFilter = matches[3]

  if (keyFilter && !keyboardEventNames.includes(eventName)) {
    eventName += `.${keyFilter}`
    keyFilter = ""
  }

  const eventOptions: ActionEventOptions = matches[7] ? parseEventOptions(matches[7]) : {}
  const waitForResult = !!eventOptions.await
  delete eventOptions.await

  // When an awaited action is also :once, consumption has to wait for the
  // returned promise to settle, so the binding tracks it instead of the
  // browser's native { once: true } handling.
  const consumeOnSuccess = waitForResult && !!eventOptions.once
  if (consumeOnSuccess) delete eventOptions.once

  return {
    eventTarget: parseEventTarget(matches[4]),
    eventName,
    eventOptions,
    identifier: matches[5],
    methodName: matches[6],
    keyFilter: matches[1] || keyFilter,
    await: waitForResult,
    once: consumeOnSuccess,
  }
}

function parseEventTarget(eventTargetName: string): EventTarget | undefined {
  if (eventTargetName == "window") {
    return window
  } else if (eventTargetName == "document") {
    return document
  }
}

function parseEventOptions(eventOptions: string): ActionEventOptions {
  return eventOptions
    .split(":")
    .reduce((options, token) => Object.assign(options, { [token.replace(/^!/, "")]: !/^!/.test(token) }), {})
}

export function stringifyEventTarget(eventTarget: EventTarget) {
  if (eventTarget == window) {
    return "window"
  } else if (eventTarget == document) {
    return "document"
  }
}
