/* global BaseMenu, BaseMenuToggle */

/**
 * A basic navigation link contained inside of a BaseMenu.
 */
class BaseMenuItem {
  /**
   * The DOM elements within the menu item.
   *
   * @protected
   *
   * @type {Object<HTMLElement>}
   *
   * @property {HTMLElement} item - The menu item.
   * @property {HTMLElement} link - The menu item's link.
   */
  _dom = {
    item: null,
    link: null,
  };

  /**
   * The declared accessible-menu elements within the menu item.
   *
   * @protected
   *
   * @type {Object<BaseMenu, BaseMenuToggle>}
   *
   * @property {BaseMenu}        parentMenu - The menu containing this menu item.
   * @property {?BaseMenu}       childMenu  - The menu contained within this menu item.
   * @property {?BaseMenuToggle} toggle     - The menu toggle within this menu item that controls the `childMenu`.
   */
  _elements = {
    parentMenu: null,
    childMenu: null,
    toggle: null,
  };

  /**
   * A flag marking a submenu item.
   *
   * @protected
   *
   * @type {boolean}
   */
  _submenu = false;

  /**
   * A token identifying the current focus generation of this item.
   *
   * Queued focus actions capture the token so they can be discarded if the
   * menu tree is restructured before the action runs.
   *
   * @protected
   *
   * @type {object}
   */
  _focusToken = {};

  /**
   * Constructs a new `BaseMenuItem`.
   *
   * @param {object}          options                         - The options for generating the menu item.
   * @param {HTMLElement}     options.menuItemElement         - The menu item in the DOM.
   * @param {HTMLElement}     options.menuLinkElement         - The menu item's link in the DOM.
   * @param {BaseMenu}        options.parentMenu              - The parent menu.
   * @param {boolean}         [options.isSubmenuItem = false] - A flag to mark if the menu item is controlling a submenu.
   * @param {?BaseMenu}       [options.childMenu = null]      - The child menu.
   * @param {?BaseMenuToggle} [options.toggle = null]         - The controller for the child menu.
   */
  constructor({
    menuItemElement,
    menuLinkElement,
    parentMenu,
    isSubmenuItem = false,
    childMenu = null,
    toggle = null,
  }) {
    // Set DOM elements.
    this._dom.item = menuItemElement;
    this._dom.link = menuLinkElement;

    // Set menu elements.
    this._elements.parentMenu = parentMenu;
    this._elements.childMenu = childMenu;
    this._elements.toggle = toggle;

    this._submenu = isSubmenuItem;
  }

  /**
   * Initialize the menu item.
   */
  initialize() {}

  /**
   * The DOM elements within the menu item.
   *
   * @readonly
   *
   * @type {Object<HTMLElement>}
   *
   * @see _dom
   */
  get dom() {
    return this._dom;
  }

  /**
   * The declared accessible-menu elements within the menu item.
   *
   * @readonly
   *
   * @type {Object<BaseMenu, BaseMenuToggle>}
   *
   * @see _elements
   */
  get elements() {
    return this._elements;
  }

  /**
   * A flag marking a submenu item.
   *
   * @readonly
   *
   * @type {boolean}
   *
   * @see _submenu
   */
  get isSubmenuItem() {
    return this._submenu;
  }

  /**
   * Makes this item a submenu item or reverts it to a normal item.
   *
   * When turning an item into a submenu item the child menu and toggle are
   * attached. When reverting, both are cleared. DOM roles are not changed
   * here; callers that update the DOM handle role changes themselves.
   *
   * @protected
   *
   * @param {boolean}         value               - Whether the item controls a submenu.
   * @param {?BaseMenu}       [childMenu = null]  - The menu controlled by the item.
   * @param {?BaseMenuToggle} [toggle = null]     - The toggle controlling the menu.
   */
  _setSubmenuItem(value, childMenu = null, toggle = null) {
    this._submenu = value;
    this._elements.childMenu = value ? childMenu : null;
    this._elements.toggle = value ? toggle : null;
  }

  /**
   * Builds a snapshot of the menu ownership path containing this item.
   *
   * The path is used to detect whether a queued focus action is still valid.
   *
   * @protected
   *
   * @return {Object} The path snapshot.
   */
  _focusSnapshot() {
    const path = [];
    let menu = this.elements.parentMenu;

    while (menu) {
      path.push(menu);
      menu = menu.elements.parentMenu;
    }

    return {
      path,
      serial:
        this.elements.parentMenu?.elements.rootMenu?._transferSerial ?? 0,
      token: this._focusToken,
    };
  }

  /**
   * Checks whether a focus snapshot still matches the current ownership path.
   *
   * @protected
   *
   * @param {Object} snapshot - The snapshot taken when the action was queued.
   *
   * @return {boolean} Whether the queued action is still valid.
   */
  _isFocusSnapshotCurrent(snapshot) {
    if (this._focusToken !== snapshot.token) {
      return false;
    }

    const current = this._focusSnapshot();

    if (
      current.serial !== snapshot.serial ||
      current.path.length !== snapshot.path.length
    ) {
      return false;
    }

    return current.path.every((menu, index) => menu === snapshot.path[index]);
  }

  /**
   * Invalidates any focus or blur actions queued before this call.
   *
   * @protected
   */
  _invalidateFocus() {
    this._focusToken = {};
  }

  /**
   * Focuses the menu item's link if the parent menu's
   * shouldFocus value is `true`.
   *
   * @public
   */
  focus() {
    if (this.elements.parentMenu.shouldFocus) {
      const snapshot = this._focusSnapshot();

      requestAnimationFrame(() => {
        if (this._isFocusSnapshotCurrent(snapshot)) {
          this.dom.link.focus();
        }
      });
    }
  }

  /**
   * Blurs the menu item's link if the parent menu's
   * shouldFocus value is `true`.
   *
   * @public
   */
  blur() {
    if (this.elements.parentMenu.shouldFocus) {
      const snapshot = this._focusSnapshot();

      requestAnimationFrame(() => {
        if (this._isFocusSnapshotCurrent(snapshot)) {
          this.dom.link.blur();
        }
      });
    }
  }
}

export default BaseMenuItem;
