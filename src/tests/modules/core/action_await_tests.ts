import { Application } from "../../../core/application"
import { Controller } from "../../../core/controller"
import { parseActionDescriptorString } from "../../../core/action_descriptor"
import { ControllerTestCase } from "../../cases/controller_test_case"

interface PendingPromise {
  resolve(): void
  reject(error: any): void
}

class AwaitController extends Controller {
  calls: string[] = []
  pending: PendingPromise[] = []

  sync(_event: Event) {
    this.calls.push("sync")
  }

  wait(_event: Event) {
    this.calls.push("wait")
    return this.createPendingPromise()
  }

  other(_event: Event) {
    this.calls.push("other")
  }

  outer(_event: Event) {
    this.calls.push("outer")
  }

  fail(_event: Event) {
    this.calls.push("fail")
    throw new Error("synchronous failure")
  }

  private createPendingPromise(): Promise<void> {
    let resolve!: () => void
    let reject!: (error: any) => void
    const promise = new Promise<void>((resolvePromise, rejectPromise) => {
      resolve = resolvePromise
      reject = rejectPromise
    })
    this.pending.push({ resolve, reject })
    return promise
  }
}

class RecordingApplication extends Application {
  errors: Array<{ error: Error; message: string; detail: any }> = []

  handleError(error: Error, message: string, detail: any) {
    this.errors.push({ error, message, detail })
  }
}

export default class ActionAwaitTests extends ControllerTestCase(AwaitController) {
  identifier = "async"
  fixtureHTML = `
    <div data-controller="async">
      <button></button>
    </div>
  `

  setupApplication() {
    this.application = new RecordingApplication(this.fixtureElement, this.schema)
    super.setupApplication()
  }

  async "test :await and :once are parsed as action modifiers, not event listener options"() {
    const descriptor = parseActionDescriptorString("click->async#wait:await:once")
    this.assert.deepEqual(descriptor.eventOptions, {})
    this.assert.equal(descriptor.await, true)
    this.assert.equal(descriptor.once, true)

    const passiveDescriptor = parseActionDescriptorString("scroll->async#wait:await:!passive")
    this.assert.deepEqual(passiveDescriptor.eventOptions, { passive: false })
    this.assert.equal(passiveDescriptor.await, true)
    this.assert.equal(passiveDescriptor.once, false)

    const onceDescriptor = parseActionDescriptorString("click->async#other:once")
    this.assert.deepEqual(onceDescriptor.eventOptions, { once: true })
    this.assert.equal(onceDescriptor.await, false)
    this.assert.equal(onceDescriptor.once, false)
  }

  async "test awaited action consumes a once binding only after its promise resolves"() {
    await this.setAction(this.buttonElement, "click->async#wait:await:once")

    await this.triggerEvent(this.buttonElement, "click")
    this.assert.equal(this.controller.calls.length, 1)
    this.assert.equal(this.controller.pending.length, 1)

    await this.triggerEvent(this.buttonElement, "click")
    this.assert.equal(this.controller.calls.length, 1)
    this.assert.equal(this.controller.pending.length, 1)

    this.controller.pending[0].resolve()
    await this.nextFrame

    await this.triggerEvent(this.buttonElement, "click")
    this.assert.equal(this.controller.calls.length, 1)
    this.assert.equal(this.controller.pending.length, 1)
  }

  async "test awaited once action retries after a rejected promise"() {
    await this.setAction(this.buttonElement, "click->async#wait:await:once")

    const event = await this.triggerEvent(this.buttonElement, "click")
    this.assert.equal(this.controller.calls.length, 1)
    this.assert.equal(this.controller.pending.length, 1)

    await this.triggerEvent(this.buttonElement, "click")
    this.assert.equal(this.controller.calls.length, 1)
    this.assert.equal(this.controller.pending.length, 1)

    const error = new Error("rejected")
    this.controller.pending[0].reject(error)
    await this.nextFrame

    this.assert.equal(this.errors.length, 1)
    this.assert.equal(this.errors[0].error, error)
    this.assert.equal(this.errors[0].message, 'Error invoking action "click->async#wait"')
    this.assert.equal(this.errors[0].detail.identifier, "async")
    this.assert.equal(this.errors[0].detail.controller, this.controller)
    this.assert.equal(this.errors[0].detail.element, this.element)
    this.assert.equal(this.errors[0].detail.index, 0)
    this.assert.equal(this.errors[0].detail.event, event)

    await this.triggerEvent(this.buttonElement, "click")
    this.assert.equal(this.controller.calls.length, 2)
    this.assert.equal(this.controller.pending.length, 2)

    await this.triggerEvent(this.buttonElement, "click")
    this.assert.equal(this.controller.calls.length, 2)
    this.assert.equal(this.controller.pending.length, 2)

    this.controller.pending[1].resolve()
    await this.nextFrame

    await this.triggerEvent(this.buttonElement, "click")
    this.assert.equal(this.controller.calls.length, 2)
    this.assert.equal(this.controller.pending.length, 2)
  }

  async "test a replaced action is not consumed by the previous promise"() {
    await this.setAction(this.buttonElement, "click->async#wait:await:once")
    await this.triggerEvent(this.buttonElement, "click")
    this.assert.equal(this.controller.calls.length, 1)

    await this.setAction(this.buttonElement, "click->async#other:await:once")
    this.controller.pending[0].resolve()
    await this.nextFrame

    await this.triggerEvent(this.buttonElement, "click")
    this.assert.deepEqual(this.controller.calls, ["wait", "other"])

    await this.triggerEvent(this.buttonElement, "click")
    this.assert.deepEqual(this.controller.calls, ["wait", "other"])
  }

  async "test a promise resolving after reconnect does not consume the new binding"() {
    await this.setAction(this.buttonElement, "click->async#wait:await:once")
    const controller = this.controller
    const element = this.element

    await this.triggerEvent(this.buttonElement, "click")
    this.assert.equal(controller.calls.length, 1)
    this.assert.equal(controller.pending.length, 1)

    await this.disconnectControllerElement(element)
    controller.pending[0].resolve()
    await this.nextFrame
    this.assert.equal(controller.calls.length, 1)

    await this.connectControllerElement(element)
    this.assert.equal(this.controller, controller)

    await this.triggerEvent(this.buttonElement, "click")
    this.assert.equal(controller.calls.length, 2)
    this.assert.equal(controller.pending.length, 2)

    await this.triggerEvent(this.buttonElement, "click")
    this.assert.equal(controller.calls.length, 2)
    this.assert.equal(controller.pending.length, 2)

    controller.pending[1].resolve()
    await this.nextFrame

    await this.triggerEvent(this.buttonElement, "click")
    this.assert.equal(controller.calls.length, 2)
    this.assert.equal(controller.pending.length, 2)
  }

  async "test two actions sharing an event listener do not block each other while awaiting"() {
    await this.setAction(this.buttonElement, "click->async#wait:await:once click->async#other")
    this.assert.equal(this.application.dispatcher.eventListeners.length, 1)

    await this.triggerEvent(this.buttonElement, "click")
    this.assert.deepEqual(this.controller.calls, ["wait", "other"])

    await this.triggerEvent(this.buttonElement, "click")
    this.assert.deepEqual(this.controller.calls, ["wait", "other", "other"])
    this.assert.equal(this.controller.pending.length, 1)

    this.controller.pending[0].resolve()
    await this.nextFrame

    await this.triggerEvent(this.buttonElement, "click")
    this.assert.deepEqual(this.controller.calls, ["wait", "other", "other", "other"])
    this.assert.equal(this.controller.pending.length, 1)
  }

  async "test awaited action without once allows repeat triggers"() {
    await this.setAction(this.buttonElement, "click->async#wait:await")

    await this.triggerEvent(this.buttonElement, "click")
    await this.triggerEvent(this.buttonElement, "click")

    this.assert.deepEqual(this.controller.calls, ["wait", "wait"])
    this.assert.equal(this.controller.pending.length, 2)
  }

  async "test awaiting a result does not block native event propagation"() {
    await this.renderFixture(`
      <div data-controller="async" data-action="click->async#outer">
        <button></button>
      </div>
    `)
    const controller = this.controller
    const button = this.findElement("button")
    await this.setAction(button, "click->async#wait:await")

    await this.triggerEvent(button, "click")

    this.assert.deepEqual(controller.calls, ["wait", "outer"])
  }

  async "test synchronous methods with await still run immediately"() {
    await this.setAction(this.buttonElement, "click->async#sync:await:once")

    await this.triggerEvent(this.buttonElement, "click")
    this.assert.deepEqual(this.controller.calls, ["sync"])

    await this.triggerEvent(this.buttonElement, "click")
    this.assert.deepEqual(this.controller.calls, ["sync"])
  }

  async "test synchronous errors from an awaited action are handled and allow retry"() {
    await this.setAction(this.buttonElement, "click->async#fail:await:once")

    await this.triggerEvent(this.buttonElement, "click")
    this.assert.equal(this.controller.calls.length, 1)
    this.assert.equal(this.errors.length, 1)
    this.assert.equal(this.errors[0].message, 'Error invoking action "click->async#fail"')

    await this.triggerEvent(this.buttonElement, "click")
    this.assert.equal(this.controller.calls.length, 2)
    this.assert.equal(this.errors.length, 2)
  }

  get errors() {
    return (this.application as RecordingApplication).errors
  }

  get element() {
    return this.findElement("div")
  }

  get buttonElement() {
    return this.findElement("button")
  }

  async setAction(element: Element, value: string) {
    element.setAttribute("data-action", value)
    await this.nextFrame
  }

  async disconnectControllerElement(element: Element) {
    this.fixtureElement.removeChild(element)
    await this.nextFrame
  }

  async connectControllerElement(element: Element) {
    this.fixtureElement.appendChild(element)
    await this.nextFrame
  }
}
