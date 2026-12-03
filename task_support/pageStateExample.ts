import { createMachine } from '../packages/core/src/index.ts';

/**
 * Page-state deferral example.
 *
 * A checkout page (`checkout`) owns a `defer: ['SAVE', 'OPEN']` declaration.
 * While the payment modal is open, the page's form transitions are not in the
 * active branch, so `SAVE` / `OPEN` events are stashed against the *current
 * entry* of the checkout page instead of being reported as unhandled. The
 * records stay in the page's bucket even when the modal closes and the form
 * becomes active again (the owning state is the page, not the modal).
 *
 * When the order is submitted and the checkout page truly exits to the
 * confirmation page, the records are appended to the actor mailbox in arrival
 * order and delivered to the confirmation page — a single actor owns the
 * whole flow; no application-side collector actor is involved.
 *
 * Drive it manually (no timers):
 *
 * ```ts
 * const trace: string[] = [];
 * const actor = createActor(createPageFlowMachine((line) => trace.push(line))).start();
 * actor.send({ type: 'OPEN_PAYMENT_MODAL' });
 * actor.send({ type: 'SAVE', draft: 'order-1' });   // stashed
 * actor.send({ type: 'OPEN', destination: 'receipt' }); // stashed
 * actor.send({ type: 'SUBMIT_ORDER' });             // exits checkout -> release
 * // trace ends with confirmation:save ... then confirmation:open ...
 * ```
 */
export type PageFlowEvent =
  | { type: 'SAVE'; draft?: string }
  | { type: 'OPEN'; destination?: string }
  | { type: 'OPEN_PAYMENT_MODAL' }
  | { type: 'CLOSE_PAYMENT_MODAL' }
  | { type: 'SUBMIT_ORDER' }
  | { type: 'EDIT_AGAIN' };

export type PageFlowTrace = (line: string) => void;

export function createPageFlowMachine(trace: PageFlowTrace = () => {}) {
  return createMachine({
    id: 'pageFlow',
    initial: 'checkout',
    context: { orderCount: 0 },
    states: {
      checkout: {
        // The page state owns deferred SAVE/OPEN for this entry incarnation.
        defer: ['SAVE', 'OPEN'],
        initial: 'form',
        entry: () => trace('enter:checkout'),
        exit: () => trace('exit:checkout'),
        states: {
          form: {
            entry: () => trace('enter:checkout.form'),
            on: {
              OPEN_PAYMENT_MODAL: { target: 'paymentModal' },
              SAVE: (args) => {
                trace(`checkout.form:save(${(args.event as { draft?: string }).draft ?? ''})`);
                return {};
              },
              OPEN: (args) => {
                trace(
                  `checkout.form:open(${(args.event as { destination?: string }).destination ?? ''})`
                );
                return {};
              }
            }
          },
          paymentModal: {
            entry: () => trace('enter:checkout.paymentModal'),
            exit: () => trace('exit:checkout.paymentModal'),
            on: {
              CLOSE_PAYMENT_MODAL: { target: 'form' },
              SUBMIT_ORDER: { target: '#pageFlow.confirmation' }
            }
          }
        },
        // Also reachable from the form without opening the modal.
        on: {
          SUBMIT_ORDER: { target: 'confirmation' }
        }
      },
      confirmation: {
        entry: () => trace('enter:confirmation'),
        on: {
          SAVE: (args) => {
            trace(`confirmation:save(${(args.event as { draft?: string }).draft ?? ''})`);
            return {};
          },
          OPEN: (args) => {
            trace(
              `confirmation:open(${(args.event as { destination?: string }).destination ?? ''})`
            );
            return {};
          },
          EDIT_AGAIN: { target: 'checkout' }
        }
      }
    }
  });
}
