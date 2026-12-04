/* Manual PopupSession demo: edit dialog -> confirm modal / dropdown as one
 * logical popup tree, with the whole layer relocatable into a second
 * same-origin document (the iframe). No online services are used. */
import { Modal, Dropdown, PopupSession } from "./bundle/entry.js";

const mainDoc = document;
const frame = document.querySelector("#frame");

const waitForFrame = new Promise((resolve) => {
  if (frame.contentDocument && frame.contentDocument.readyState === "complete" &&
    frame.contentDocument.querySelector("#portal")) {
    resolve();
  } else {
    frame.addEventListener("load", resolve, { once: true });
  }
});
await waitForFrame;
const frameDoc = frame.contentDocument;

mainDoc.body.insertAdjacentHTML(
  "beforeend",
  `
  <div id="layer-area">
    <div id="edit-modal" class="modal" tabindex="-1">
      <div class="modal-dialog">
        <h4>Edit dialog (main document)</h4>
        <label>composed input
          <input id="composer" placeholder="type with an IME, then press Esc">
        </label>
        <p>
          <button id="open-confirm" type="button">open confirm box</button>
        </p>
        <div class="dropdown">
          <button id="open-menu" data-bs-toggle="dropdown" type="button">
            dropdown
          </button>
          <div class="dropdown-menu" id="demo-menu">
            <button class="dropdown-item" type="button">choice one</button>
            <button class="dropdown-item" type="button">choice two</button>
          </div>
        </div>
      </div>
    </div>

    <div id="confirm-modal" class="modal" tabindex="-1">
      <div class="modal-dialog">
        <h4>Confirm box</h4>
        <p>This child never closes its parent while both are in the session.</p>
        <button id="confirm-yes" type="button">yes</button>
      </div>
    </div>
  </div>`,
);

const editEl = mainDoc.querySelector("#edit-modal");
const confirmEl = mainDoc.querySelector("#confirm-modal");
const menuButton = mainDoc.querySelector("#open-menu");
const portal = frameDoc.querySelector("#portal");

const editModal = new Modal(editEl, { backdrop: false });
const confirmModal = new Modal(confirmEl, { backdrop: false });
const dropdown = new Dropdown(menuButton);

const session = new PopupSession();
session.attach(editModal, { parent: null });
session.attach(confirmModal, { parent: editModal });
session.attach(dropdown, { parent: editModal });

const labelFor = (doc, el) => {
  if (!el) return "(none)";
  const where = doc === frameDoc ? "frame" : "main";
  const name = el.id
    ? `#${el.id}`
    : el.classList?.contains("modal")
    ? ".modal"
    : el.tagName.toLowerCase();
  return `${where}:${name}`;
};

const layers = [
  { name: "edit modal", instance: editModal, isOpen: (i) =>
    i.element.classList.contains("show") },
  { name: "confirm modal", instance: confirmModal, isOpen: (i) =>
    i.element.classList.contains("show") },
  { name: "dropdown", instance: dropdown, isOpen: (i) => i.open === true },
];

const status = mainDoc.querySelector("#status");
const render = () => {
  const open = layers.filter((l) => l.isOpen(l.instance)).map((l) => l.name);
  status.querySelector("#open-layers").textContent = open.length
    ? open.join(" > ")
    : "(none)";
  status.querySelector("#active-main").textContent =
    labelFor(mainDoc, mainDoc.activeElement);
  status.querySelector("#active-frame").textContent =
    labelFor(frameDoc, frameDoc.activeElement);
  const location = editEl.ownerDocument === frameDoc
    ? "iframe document"
    : "main document";
  status.querySelector("#edit-location").textContent = location;
};
mainDoc.addEventListener("focusin", render);
frameDoc.addEventListener("focusin", render);
setInterval(render, 250);

mainDoc.querySelector("#btn-edit").addEventListener("click", () => {
  editModal.show();
  render();
});
mainDoc.querySelector("#btn-confirm").addEventListener("click", () => {
  confirmModal.show();
  render();
});
mainDoc.querySelector("#btn-menu").addEventListener("click", () => {
  dropdown.toggle();
  render();
});
mainDoc.querySelector("#btn-to-frame").addEventListener("click", () => {
  session.relocate(editModal, portal);
  render();
});
mainDoc.querySelector("#btn-to-main").addEventListener("click", () => {
  session.relocate(editModal, mainDoc.querySelector("#layer-area"));
  render();
});
mainDoc.querySelector("#btn-dispose").addEventListener("click", () => {
  session.dispose();
  render();
});
mainDoc.querySelector("#open-confirm").addEventListener("click", () =>
  confirmModal.show());

// veto toggle on the confirm box to exercise the cancelable hide sequence
const vetoToggle = mainDoc.querySelector("#veto");
const veto = (e) => e.preventDefault();
vetoToggle.addEventListener("change", () => {
  if (vetoToggle.checked) {
    confirmEl.addEventListener("hide.bs.modal", veto);
  } else {
    confirmEl.removeEventListener("hide.bs.modal", veto);
  }
});

render();
