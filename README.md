<p align="center">
  <img src="./logo.jpg" role="presentation" alt width="500" style="width: 100%; max-width: 90ch;"/>
</p>

# Accessible Menu

[![Latest release](https://img.shields.io/npm/v/accessible-menu?label=RELEASE&style=for-the-badge)](https://www.npmjs.com/package/accessible-menu)
[![License](https://img.shields.io/github/license/NickDJM/accessible-menu?style=for-the-badge)](/LICENSE)
[![Tests](https://img.shields.io/github/actions/workflow/status/nickdjm/accessible-menu/test.yml?branch=4.x&label=Tests&style=for-the-badge)](https://github.com/NickDJM/accessible-menu/actions/workflows/test.yml)
[![GitHub CodeQL](https://img.shields.io/github/actions/workflow/status/nickdjm/accessible-menu/codeql-analysis.yml?branch=4.x&label=CodeQL&style=for-the-badge)](https://github.com/NickDJM/accessible-menu/actions/workflows/codeql-analysis.yml)

A JavaScript library to help you effortlessly create WCAG-compliant menus in the DOM.

The supported menu types are:

- [Disclosure Navigation Menus](https://www.w3.org/WAI/ARIA/apg/patterns/disclosure/examples/disclosure-navigation/),
- [Disclosure Navigation Menus with Top-Level Links](https://www.w3.org/WAI/ARIA/apg/patterns/disclosure/examples/disclosure-navigation-hybrid/),
- [Navigation Menubar](https://www.w3.org/WAI/ARIA/apg/patterns/menubar/examples/menubar-navigation/), and
- [Navigation Treeview](https://www.w3.org/WAI/ARIA/apg/patterns/treeview/examples/treeview-navigation/)

## Getting Started

Please follow the [documentation](https://accessible-menu.dev/).

## Examples

The following codepens are available as examples of how to use `accessible-menu`:

- [Disclosure Navigation Menu](https://codepen.io/nickdjm/pen/NWmWMea)
- [Disclosure Navigation Menu with Top-Level Links](https://codepen.io/nickdjm/pen/xxJNzVR)
- [Navigation Menubar](https://codepen.io/nickdjm/pen/wvZvXvP)
- [Navigation Treeview](https://codepen.io/nickdjm/pen/KKYKewB)

## Moving a menubar submenu to a shared layer

A root `Menubar` can hand an already-initialized submenu branch to another
entry point and place it in a shared floating host:

```js
menu.moveSubmenu(submenu, ownerItem, host);
```

- `submenu` is an existing non-root menu in the same tree.
- `ownerItem` is an initialized menu item in the same root. It must either be
  an ordinary item, or the item that currently owns this branch.
- `host` is a connected `HTMLElement` in the same document. The submenu DOM is
  appended to it. Pass `null` to place the submenu back inside
  `ownerItem.dom.item`.

The call returns the original `submenu` object. Menu and menu item objects,
their DOM, and listeners bound by the application are preserved; the tree is
never re-initialized.

`moveSubmenu` may only be called on the root menu. It throws before making
any change when the submenu or target item belongs to another root, when the
target is the root menu, when the entry point is inside the moved subtree,
when the entry item already controls another branch, or when the host is
cross-document, detached, or inside the moved subtree.

### Browser demo

The demo uses plain ES modules and imports `src/menubar.js` directly, so no
build step or framework is required. Serve the repository root over HTTP and
open the page (file:// URLs cannot load module imports in most browsers):

```sh
# From the repository root, using any static server, for example:
python3 -m http.server 8000
# then browse to http://localhost:8000/demo/portal-transfer.html
```

If the project's dev dependencies are installed, `npx vite` works as well.

The page shows two three-level menubars sharing a single floating host, with
buttons to transfer a branch to a new entry, move it into the shared layer,
and move it back.

## Sponsors

<p align="center">
  <a href="https://coldfrontlabs.ca">
    <img src="https://coldfrontlabs.ca/themes/custom/frosty/images/coldfrontlabs-flakkon-logo.png" alt="Coldfront Labs Inc." width="300px"/>
  </a>
</p>

## Versioning

This project uses Semantic Versioning 2.0.0 to keep track of releases.

For more detailed information about SemVer, please see the [official documentation](https://semver.org/).

## Contributing

If you're interested in contributing to the project, please read the [Contribution Guidelines](.github/CONTRIBUTING.md). Any and all contributions _must_ follow these guidelines or they will not be accepted.
