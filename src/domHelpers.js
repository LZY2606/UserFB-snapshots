/**
 * A registry mapping menu DOM elements to the menu instance that owns them.
 *
 * The registry is used to determine which menu logically owns a DOM element
 * when submenus have been relocated outside of their parent menu's DOM.
 *
 * @type {WeakMap<HTMLElement, BaseMenu>}
 */
const menuRegistry = new WeakMap();

/**
 * Registers a menu DOM element with the menu that owns it.
 *
 * @param {HTMLElement} element - The menu element.
 * @param {BaseMenu}    menu    - The menu that owns the element.
 */
export function registerMenu(element, menu) {
  menuRegistry.set(element, menu);
}

/**
 * Finds the closest menu that owns a DOM element.
 *
 * The nearest registered menu element in the element's ancestor chain is
 * returned. This identifies a menu by its logical ownership rather than by
 * physical position, so relocated submenus are still attributed correctly.
 *
 * @param {?HTMLElement} element - The element to inspect.
 *
 * @return {?BaseMenu} The owning menu, or `null` if none was found.
 */
export function getMenuOwner(element) {
  let node = element;

  while (node) {
    const owner = menuRegistry.get(node);

    if (owner) {
      return owner;
    }

    node = node.parentElement;
  }

  return null;
}

/**
 * Add a class or array of classes to an element.
 *
 * @param {string|string[]} className - The class or classes to add.
 * @param {HTMLElement} element - The element to add the class to.
 */
export function addClass(className, element) {
  // Gracefully handle empty strings or arrays.
  if (className === "" || className.length === 0) {
    return;
  }

  if (typeof className === "string") {
    element.classList.add(className);
  } else {
    element.classList.add(...className);
  }
}

/**
 * Remove a class or array of classes from an element.
 *
 * @param {string|string[]} className - The class or classes to remove.
 * @param {HTMLElement} element - The element to remove the class from.
 */
export function removeClass(className, element) {
  // Gracefully handle empty strings or arrays.
  if (className === "" || className.length === 0) {
    return;
  }

  if (typeof className === "string") {
    element.classList.remove(className);
  } else {
    element.classList.remove(...className);
  }
}
