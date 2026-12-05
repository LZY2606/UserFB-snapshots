import { Action } from "./action"
import { ActionEvent } from "./action_event"
import { ActionEventOptions, keyboardEventNames } from "./action_descriptor"
import { Context } from "./context"
import { Controller } from "./controller"
import { Scope } from "./scope"
import { isThenable } from "./utils"
export class Binding {
  readonly context: Context
  readonly action: Action
  private awaitingResult = false
  private onceConsumed = false
  private connected = true

  constructor(context: Context, action: Action) {
    this.context = context
    this.action = action
  }

  disconnect() {
    this.connected = false
  }

  get index(): number {
    return this.action.index
  }

  get eventTarget(): EventTarget {
    return this.action.eventTarget
  }

  get eventOptions(): ActionEventOptions {
    return this.action.eventOptions
  }

  get identifier(): string {
    return this.context.identifier
  }

  handleEvent(event: Event) {
    // Only an awaited :once action suppresses repeat triggers: it stays armed
    // until its first invocation succeeds, and is inert afterwards. Plain
    // awaited actions may run concurrently and never block anything.
    if (this.action.once && (this.awaitingResult || this.onceConsumed)) {
      return
    }

    const actionEvent = this.prepareActionEvent(event)
    if (this.willBeInvokedByEvent(event) && this.applyEventModifiers(actionEvent)) {
      this.invokeWithEvent(actionEvent)
    }
  }

  get eventName(): string {
    return this.action.eventName
  }

  get method(): Function {
    const method = (this.controller as any)[this.methodName]
    if (typeof method == "function") {
      return method
    }
    throw new Error(`Action "${this.action}" references undefined method "${this.methodName}"`)
  }

  private applyEventModifiers(event: Event): boolean {
    const { element } = this.action
    const { actionDescriptorFilters } = this.context.application
    const { controller } = this.context

    let passes = true

    for (const [name, value] of Object.entries(this.eventOptions)) {
      if (name in actionDescriptorFilters) {
        const filter = actionDescriptorFilters[name]

        passes = passes && filter({ name, value, event, element, controller })
      } else {
        continue
      }
    }

    return passes
  }

  private prepareActionEvent(event: Event): ActionEvent {
    return Object.assign(event, { params: this.action.params })
  }

  private invokeWithEvent(event: ActionEvent) {
    if (this.action.await) {
      this.invokeWithEventAndAwaitResult(event)
    } else {
      this.invokeWithEventNow(event)
    }
  }

  private invokeWithEventNow(event: ActionEvent) {
    const { target, currentTarget } = event
    try {
      this.method.call(this.controller, event)
      this.context.logDebugActivity(this.methodName, { event, target, currentTarget, action: this.methodName })
    } catch (error: any) {
      this.handleActionError(error, event)
    }
  }

  private invokeWithEventAndAwaitResult(event: ActionEvent) {
    this.awaitingResult = true

    let result: unknown
    try {
      result = this.method.call(this.controller, event)
    } catch (error: any) {
      this.awaitingResult = false
      this.handleActionError(error, event)
      return
    }

    if (isThenable(result)) {
      Promise.resolve(result).then(
        () => {
          this.awaitingResult = false
          this.didInvokeWithEvent(event)
        },
        (error: any) => {
          this.awaitingResult = false
          this.handleActionError(error, event)
        }
      )
    } else {
      this.awaitingResult = false
      this.didInvokeWithEvent(event)
    }
  }

  private didInvokeWithEvent(event: ActionEvent) {
    // A promise may settle after its binding has been disconnected (the
    // element left the DOM, the action attribute changed, or the controller
    // was disconnected and reconnected). In that case it must not consume
    // another binding's :once, so all state stays on this binding.
    if (!this.connected) {
      return
    }

    const { target, currentTarget } = event
    this.context.logDebugActivity(this.methodName, { event, target, currentTarget, action: this.methodName })

    if (this.action.once) {
      this.onceConsumed = true
    }
  }

  private handleActionError(error: any, event: ActionEvent) {
    const { identifier, controller, element, index } = this
    const detail = { identifier, controller, element, index, event }
    this.context.handleError(error, `invoking action "${this.action}"`, detail)
  }

  private willBeInvokedByEvent(event: Event): boolean {
    const eventTarget = event.target

    if (
      (event instanceof KeyboardEvent || keyboardEventNames.includes(event.type)) &&
      this.action.shouldIgnoreKeyboardEvent(event)
    ) {
      return false
    }

    if (event instanceof MouseEvent && this.action.shouldIgnoreMouseEvent(event)) {
      return false
    }

    if (this.element === eventTarget) {
      return true
    } else if (eventTarget instanceof Element && Node.prototype.contains.call(this.element, eventTarget)) {
      return this.scope.containsElement(eventTarget)
    } else {
      return this.scope.containsElement(this.action.element)
    }
  }

  private get controller(): Controller {
    return this.context.controller
  }

  private get methodName(): string {
    return this.action.methodName
  }

  private get element(): Element {
    return this.scope.element
  }

  private get scope(): Scope {
    return this.context.scope
  }
}
