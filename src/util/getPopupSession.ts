import { sessionRegistry, type SessionComponent } from "~/components/popup-session";

/**
 * Returns the `PopupSession` the component instance belongs to,
 * or `null` when the component works without a session.
 */
const getPopupSession = (instance: SessionComponent) =>
  sessionRegistry.get(instance) || null;

export default getPopupSession;
