import { define, html, createTheme } from "../src/index.js";

/*
 * Interactive demo of the live theme system.
 *
 * Three cards sit next to each other in the same flat DOM - the theme
 * relations exist only between theme objects, not between elements. The
 * controls modify the base theme, delete a local override, and move one
 * derived theme between a warm and a cool parent. Every card holds an
 * editable input whose text and focus survive all theme updates, because
 * theme changes never re-render the components.
 */

const base = createTheme({
  "--accent": "rgb(255, 0, 0)",
  "--space": "12px",
  "--radius": "10px",
});

const warm = createTheme({
  "--accent": "rgb(214, 93, 63)",
  "--space": "12px",
  "--radius": "10px",
});

const cool = createTheme({
  "--accent": "rgb(63, 110, 214)",
  "--space": "12px",
  "--radius": "10px",
});

/* The derived theme starts under the warm parent and shadows the accent. */
const derived = warm.fork({ "--accent": "rgb(196, 88, 34)" });

const themeRegistry = { base, derived };

define({
  tag: "lt-demo-card",
  themeKey: "base",
  title: "card",
  render: ({ themeKey, title }) =>
    html`
      <section class="card">
        <h2>${title}</h2>
        <p class="swatch">accent swatch</p>
        <p class="spaced">spaced block</p>
        <label>
          Editable text (kept across every theme update)
          <input value="type here" />
        </label>
      </section>
    `.style(
      themeRegistry[themeKey],
      `:host{display:block;min-width:220px}
       .card{border:2px solid var(--accent);border-radius:var(--radius);
             padding:var(--space);font-family:system-ui,sans-serif}
       h2{color:var(--accent);margin:0 0 var(--space)}
       .swatch{background:var(--accent);color:#fff;border-radius:var(--radius);
               padding:var(--space);margin:0 0 var(--space)}
       .spaced{margin:0 0 var(--space)}
       input{width:100%;box-sizing:border-box;margin-top:4px;
             border-radius:var(--radius)}`,
    ),
});

const SPACING_STEPS = ["12px", "20px", "4px", "32px"];
let spacingIndex = 0;
let overrideDeleted = false;
let derivedParent = warm;

export function mount(container) {
  const wrapper = document.createElement("div");
  wrapper.style.fontFamily = "system-ui, sans-serif";
  wrapper.innerHTML = `
    <h1>Live themes</h1>
    <p class="status"></p>
    <div class="controls">
      <button type="button" data-action="base">
        Modify base theme (spacing)
      </button>
      <button type="button" data-action="override">
        Delete local accent override
      </button>
      <button type="button" data-action="rebase">
        Move derived theme to cool parent
      </button>
    </div>
    <div class="cards">
      <lt-demo-card theme-key="base" title="Base theme"></lt-demo-card>
      <lt-demo-card theme-key="derived" title="Derived theme"></lt-demo-card>
      <lt-demo-card
        theme-key="derived"
        title="Same derived theme, another component"
      ></lt-demo-card>
    </div>
  `;
  container.appendChild(wrapper);

  const status = wrapper.querySelector(".status");
  const overrideButton = wrapper.querySelector('[data-action="override"]');
  const rebaseButton = wrapper.querySelector('[data-action="rebase"]');

  function setStatus(text) {
    status.textContent = text;
  }

  function onClick(event) {
    const button = event.target.closest("button[data-action]");
    if (!button) return;

    if (button.dataset.action === "base") {
      spacingIndex = (spacingIndex + 1) % SPACING_STEPS.length;
      const next = SPACING_STEPS[spacingIndex];
      /* Live update: both cards restyle immediately, no re-render. */
      base.update({ "--space": next });
      setStatus(`Base theme --space is now ${next}.`);
    }

    if (button.dataset.action === "override") {
      if (!overrideDeleted) {
        /* null removes the local override, revealing the parent accent. */
        derived.update({ "--accent": null });
        overrideDeleted = true;
        overrideButton.textContent = "Restore local accent override";
        setStatus(
          "Local --accent override deleted; parent value shows through.",
        );
      } else {
        derived.update({ "--accent": "rgb(196, 88, 34)" });
        overrideDeleted = false;
        overrideButton.textContent = "Delete local accent override";
        setStatus("Local --accent override restored.");
      }
    }

    if (button.dataset.action === "rebase") {
      if (derivedParent === warm) {
        /* Same derived theme, new inheritance source. */
        derived.rebase(cool);
        derivedParent = cool;
        rebaseButton.textContent = "Move derived theme back to warm parent";
        setStatus("Derived theme rebased from the warm to the cool parent.");
      } else {
        derived.rebase(warm);
        derivedParent = warm;
        rebaseButton.textContent = "Move derived theme to cool parent";
        setStatus("Derived theme rebased back onto the warm parent.");
      }
    }
  }

  wrapper.addEventListener("click", onClick);

  return function cleanup() {
    wrapper.removeEventListener("click", onClick);
    wrapper.remove();
  };
}
