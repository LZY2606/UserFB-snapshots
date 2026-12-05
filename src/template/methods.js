import { isTheme } from "../theme.js";

export function key(id) {
  this.id = id;
  return this;
}

export function style(...styles) {
  this.styleSheets = this.styleSheets || [];

  for (const entry of styles) {
    if (isTheme(entry)) {
      /*
       * Only one theme may drive a template. A theme passed to a later
       * `.style()` call replaces the previous one; `null` drops it.
       */
      this.theme = entry;
    } else if (entry !== null) {
      this.styleSheets.push(entry);
    }
  }

  return this;
}

export function css(parts, ...args) {
  this.styleSheets = this.styleSheets || [];

  let result = parts[0];
  for (let index = 1; index < parts.length; index++) {
    result +=
      (args[index - 1] !== undefined ? args[index - 1] : "") + parts[index];
  }

  this.styleSheets.push(result);

  return this;
}

export function use(plugin) {
  this.plugins = this.plugins || [];
  this.plugins.push(plugin);

  return this;
}
