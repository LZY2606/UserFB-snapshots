(() => {
  // core/keyboard/types/Theme.ts
  var DEFAULT_THEME = {
    name: "Untitled Theme",
    author: "Anonymous",
    id: "com.example.Theme",
    version: 1,
    description: "",
    options: {
      autoBorders: true,
      centerHints: false,
      roundedness: 1,
      scaleText: 1,
      scaleHints: 1,
      weightText: 400,
      weightHints: 500
    },
    assets: {
      icon: [],
      key: [],
      background: {
        opacity: 1,
        actionBarOpacity: 0.5
      }
    },
    colors: {
      primary: "#B2C8FF",
      onPrimary: "#131D36",
      primaryContainer: "#131D36",
      onPrimaryContainer: "#E6E6EE",
      inversePrimary: "#",
      secondary: "#A7B3D1",
      onSecondary: "#393B40",
      secondaryContainer: "#17181C",
      onSecondaryContainer: "#949499",
      tertiary: "#ADC6FF",
      onTertiary: "#394866",
      tertiaryContainer: "#44567A",
      onTertiaryContainer: "#D6E3FF",
      background: "#121316",
      onBackground: "#E6E6EE",
      surface: "#121316",
      onSurface: "#E6E6EE",
      surfaceVariant: "#",
      onSurfaceVariant: "#BBBDBF",
      surfaceTint: "#",
      inverseSurface: "#",
      inverseOnSurface: "#",
      error: "#FA6060",
      onError: "#663939",
      errorContainer: "#732323",
      onErrorContainer: "#FFD6D6",
      outline: "#767A8A",
      outlineVariant: "#1D1E24",
      scrim: "#",
      surfaceBright: "#",
      surfaceDim: "#",
      surfaceContainer: "#",
      surfaceContainerHigh: "#",
      surfaceContainerHighest: "#2C2F38",
      surfaceContainerLow: "#",
      surfaceContainerLowest: "#",
      keyboardSurface: "#121316",
      keyboardSurfaceDim: "#0D0D0F",
      keyboardContainer: "#1E2024",
      keyboardContainerVariant: "#17181C",
      onKeyboardContainer: "#E6E6EE",
      keyboardPress: "#3C3F47",
      keyboardContainerPressed: "#767A8A54",
      onKeyboardContainerPressed: "#00000000"
    },
    internal: {
      inheritedColors: {
        //primary: true,
        //keyboardSurface: true,
        //keyboardContainer: true,
        onPrimary: true,
        primaryContainer: true,
        onPrimaryContainer: true,
        inversePrimary: true,
        secondary: true,
        onSecondary: true,
        secondaryContainer: true,
        onSecondaryContainer: true,
        tertiary: true,
        onTertiary: true,
        tertiaryContainer: true,
        onTertiaryContainer: true,
        background: true,
        onBackground: true,
        surface: true,
        onSurface: true,
        surfaceVariant: true,
        onSurfaceVariant: true,
        surfaceTint: true,
        inverseSurface: true,
        inverseOnSurface: true,
        error: true,
        onError: true,
        errorContainer: true,
        onErrorContainer: true,
        outline: true,
        outlineVariant: true,
        scrim: true,
        surfaceBright: true,
        surfaceDim: true,
        surfaceContainer: true,
        surfaceContainerHigh: true,
        surfaceContainerHighest: true,
        surfaceContainerLow: true,
        surfaceContainerLowest: true,
        keyboardSurfaceDim: true,
        keyboardContainerVariant: true,
        onKeyboardContainer: true,
        keyboardPress: true,
        keyboardContainerPressed: true,
        onKeyboardContainerPressed: true
      }
    }
  };

  // node_modules/idb/build/index.js
  var instanceOfAny = (object, constructors) => constructors.some((c) => object instanceof c);
  var idbProxyableTypes;
  var cursorAdvanceMethods;
  function getIdbProxyableTypes() {
    return idbProxyableTypes || (idbProxyableTypes = [
      IDBDatabase,
      IDBObjectStore,
      IDBIndex,
      IDBCursor,
      IDBTransaction
    ]);
  }
  function getCursorAdvanceMethods() {
    return cursorAdvanceMethods || (cursorAdvanceMethods = [
      IDBCursor.prototype.advance,
      IDBCursor.prototype.continue,
      IDBCursor.prototype.continuePrimaryKey
    ]);
  }
  var transactionDoneMap = /* @__PURE__ */ new WeakMap();
  var transformCache = /* @__PURE__ */ new WeakMap();
  var reverseTransformCache = /* @__PURE__ */ new WeakMap();
  function promisifyRequest(request) {
    const promise = new Promise((resolve, reject) => {
      const unlisten = () => {
        request.removeEventListener("success", success);
        request.removeEventListener("error", error);
      };
      const success = () => {
        resolve(wrap(request.result));
        unlisten();
      };
      const error = () => {
        reject(request.error);
        unlisten();
      };
      request.addEventListener("success", success);
      request.addEventListener("error", error);
    });
    reverseTransformCache.set(promise, request);
    return promise;
  }
  function cacheDonePromiseForTransaction(tx) {
    if (transactionDoneMap.has(tx))
      return;
    const done = new Promise((resolve, reject) => {
      const unlisten = () => {
        tx.removeEventListener("complete", complete);
        tx.removeEventListener("error", error);
        tx.removeEventListener("abort", error);
      };
      const complete = () => {
        resolve();
        unlisten();
      };
      const error = () => {
        reject(tx.error || new DOMException("AbortError", "AbortError"));
        unlisten();
      };
      tx.addEventListener("complete", complete);
      tx.addEventListener("error", error);
      tx.addEventListener("abort", error);
    });
    transactionDoneMap.set(tx, done);
  }
  var idbProxyTraps = {
    get(target, prop, receiver) {
      if (target instanceof IDBTransaction) {
        if (prop === "done")
          return transactionDoneMap.get(target);
        if (prop === "store") {
          return receiver.objectStoreNames[1] ? void 0 : receiver.objectStore(receiver.objectStoreNames[0]);
        }
      }
      return wrap(target[prop]);
    },
    set(target, prop, value) {
      target[prop] = value;
      return true;
    },
    has(target, prop) {
      if (target instanceof IDBTransaction && (prop === "done" || prop === "store")) {
        return true;
      }
      return prop in target;
    }
  };
  function replaceTraps(callback) {
    idbProxyTraps = callback(idbProxyTraps);
  }
  function wrapFunction(func) {
    if (getCursorAdvanceMethods().includes(func)) {
      return function(...args) {
        func.apply(unwrap(this), args);
        return wrap(this.request);
      };
    }
    return function(...args) {
      return wrap(func.apply(unwrap(this), args));
    };
  }
  function transformCachableValue(value) {
    if (typeof value === "function")
      return wrapFunction(value);
    if (value instanceof IDBTransaction)
      cacheDonePromiseForTransaction(value);
    if (instanceOfAny(value, getIdbProxyableTypes()))
      return new Proxy(value, idbProxyTraps);
    return value;
  }
  function wrap(value) {
    if (value instanceof IDBRequest)
      return promisifyRequest(value);
    if (transformCache.has(value))
      return transformCache.get(value);
    const newValue = transformCachableValue(value);
    if (newValue !== value) {
      transformCache.set(value, newValue);
      reverseTransformCache.set(newValue, value);
    }
    return newValue;
  }
  var unwrap = (value) => reverseTransformCache.get(value);
  function openDB(name, version, { blocked, upgrade, blocking, terminated } = {}) {
    const request = indexedDB.open(name, version);
    const openPromise = wrap(request);
    if (upgrade) {
      request.addEventListener("upgradeneeded", (event2) => {
        upgrade(wrap(request.result), event2.oldVersion, event2.newVersion, wrap(request.transaction), event2);
      });
    }
    if (blocked) {
      request.addEventListener("blocked", (event2) => blocked(
        // Casting due to https://github.com/microsoft/TypeScript-DOM-lib-generator/pull/1405
        event2.oldVersion,
        event2.newVersion,
        event2
      ));
    }
    openPromise.then((db) => {
      if (terminated)
        db.addEventListener("close", () => terminated());
      if (blocking) {
        db.addEventListener("versionchange", (event2) => blocking(event2.oldVersion, event2.newVersion, event2));
      }
    }).catch(() => {
    });
    return openPromise;
  }
  var readMethods = ["get", "getKey", "getAll", "getAllKeys", "count"];
  var writeMethods = ["put", "add", "delete", "clear"];
  var cachedMethods = /* @__PURE__ */ new Map();
  function getMethod(target, prop) {
    if (!(target instanceof IDBDatabase && !(prop in target) && typeof prop === "string")) {
      return;
    }
    if (cachedMethods.get(prop))
      return cachedMethods.get(prop);
    const targetFuncName = prop.replace(/FromIndex$/, "");
    const useIndex = prop !== targetFuncName;
    const isWrite = writeMethods.includes(targetFuncName);
    if (
      // Bail if the target doesn't exist on the target. Eg, getAll isn't in Edge.
      !(targetFuncName in (useIndex ? IDBIndex : IDBObjectStore).prototype) || !(isWrite || readMethods.includes(targetFuncName))
    ) {
      return;
    }
    const method = async function(storeName, ...args) {
      const tx = this.transaction(storeName, isWrite ? "readwrite" : "readonly");
      let target2 = tx.store;
      if (useIndex)
        target2 = target2.index(args.shift());
      return (await Promise.all([
        target2[targetFuncName](...args),
        isWrite && tx.done
      ]))[0];
    };
    cachedMethods.set(prop, method);
    return method;
  }
  replaceTraps((oldTraps) => ({
    ...oldTraps,
    get: (target, prop, receiver) => getMethod(target, prop) || oldTraps.get(target, prop, receiver),
    has: (target, prop) => !!getMethod(target, prop) || oldTraps.has(target, prop)
  }));
  var advanceMethodProps = ["continue", "continuePrimaryKey", "advance"];
  var methodMap = {};
  var advanceResults = /* @__PURE__ */ new WeakMap();
  var ittrProxiedCursorToOriginalProxy = /* @__PURE__ */ new WeakMap();
  var cursorIteratorTraps = {
    get(target, prop) {
      if (!advanceMethodProps.includes(prop))
        return target[prop];
      let cachedFunc = methodMap[prop];
      if (!cachedFunc) {
        cachedFunc = methodMap[prop] = function(...args) {
          advanceResults.set(this, ittrProxiedCursorToOriginalProxy.get(this)[prop](...args));
        };
      }
      return cachedFunc;
    }
  };
  async function* iterate(...args) {
    let cursor = this;
    if (!(cursor instanceof IDBCursor)) {
      cursor = await cursor.openCursor(...args);
    }
    if (!cursor)
      return;
    cursor = cursor;
    const proxiedCursor = new Proxy(cursor, cursorIteratorTraps);
    ittrProxiedCursorToOriginalProxy.set(proxiedCursor, cursor);
    reverseTransformCache.set(proxiedCursor, unwrap(cursor));
    while (cursor) {
      yield proxiedCursor;
      cursor = await (advanceResults.get(proxiedCursor) || cursor.continue());
      advanceResults.delete(proxiedCursor);
    }
  }
  function isIteratorProp(target, prop) {
    return prop === Symbol.asyncIterator && instanceOfAny(target, [IDBIndex, IDBObjectStore, IDBCursor]) || prop === "iterate" && instanceOfAny(target, [IDBIndex, IDBObjectStore]);
  }
  replaceTraps((oldTraps) => ({
    ...oldTraps,
    get(target, prop, receiver) {
      if (isIteratorProp(target, prop))
        return iterate;
      return oldTraps.get(target, prop, receiver);
    },
    has(target, prop) {
      return isIteratorProp(target, prop) || oldTraps.has(target, prop);
    }
  }));

  // core/icons/shift.svg
  var shift_default = '<svg id="vector" xmlns="http://www.w3.org/2000/svg" width="26" height="26" viewBox="0 0 26 26"><path fill="#000000" d="M8.407,21.5L8.407,13.567C6.65,13.567 4.689,13.567 2.5,13.567L13,3.5L23.5,13.567C23.5,13.567 23.5,13.567 17.594,13.567L17.594,21.5C17.594,21.5 17.594,21.5 8.407,21.5ZL8.407,21.5Z" fill-opacity="0" stroke-linejoin="round" stroke="#FFFFFF" stroke-width="2" id="path_0"/></svg>';

  // core/icons/delete.svg
  var delete_default = '<svg id="vector" xmlns="http://www.w3.org/2000/svg" width="26" height="26" viewBox="0 0 26 26"><path fill="#000000" d="M22,5L9,5L2,13L9,21L22,21C23.105,21 24,20.105 24,19L24,7C24,5.895 23.105,5 22,5ZZ" fill-opacity="0" stroke-linejoin="round" stroke-linecap="round" stroke="#FFFFFF" stroke-width="2" id="path_0"/><path fill="#000000" d="M19,10L13,16" fill-opacity="0" stroke-linejoin="round" stroke-linecap="round" stroke="#FFFFFF" stroke-width="2" id="path_1"/><path fill="#000000" d="M13,10L19,16" fill-opacity="0" stroke-linejoin="round" stroke-linecap="round" stroke="#FFFFFF" stroke-width="2" id="path_2"/></svg>';

  // core/icons/space.svg
  var space_default = '<svg id="vector" xmlns="http://www.w3.org/2000/svg" width="26" height="26" viewBox="0 0 26 26"></svg>';

  // core/icons/space_2.svg
  var space_2_default = '<svg id="vector" xmlns="http://www.w3.org/2000/svg" width="24.0d" height="24.0d" viewBox="0 0 24.0 24.0"><path fill="#000000" d="M4,16L4,19C4,19.552 4.448,20 5,20L19,20C19.552,20 20,19.552 20,19L20,16" fill-opacity="0" stroke-linejoin="round" stroke-linecap="round" stroke="#ffffff" stroke-width="2.0" id="path_0"/></svg>';

  // core/icons/enter.svg
  var enter_default = '<svg width="24" xmlns="http://www.w3.org/2000/svg" height="24" id="screenshot-76492864-abc8-803b-8007-a1dc975bb724"\n    viewBox="0 0 24 24" xmlns:xlink="http://www.w3.org/1999/xlink" fill="none" version="1.1">\n    <g id="shape-76492864-abc8-803b-8007-a1dc975bb724" rx="0" ry="0">\n        <g id="shape-76492864-abc8-803b-8007-a1dc534dcb0d">\n            <g class="fills" id="fills-76492864-abc8-803b-8007-a1dc534dcb0d">\n                <path\n                    d="M8,7L8,7L2,13.000579833984375L8.126327514648438,19.12750244140625L9.501327514648438,17.752365112304688L5.75,14.00067138671875L21,14.00067138671875L21,7.9948883056640625L18.983779907226562,7.9948883056640625L18.983779907226562,12.007308959960938L5.75,12.007308959960938L9.5,8.2501220703125L8,7"\n                    style="fill: rgb(255, 255, 255); fill-opacity: 1;" />\n            </g>\n        </g>\n        <g id="shape-76492864-abc8-803b-8007-a1dc975bb728" style="display: none;">\n            <g class="fills" id="fills-76492864-abc8-803b-8007-a1dc975bb728">\n                <rect width="24" height="24" x="0" stroke-linejoin="round"\n                    transform="matrix(1.000000, 0.000000, 0.000000, 1.000000, 0.000000, 0.000000)" style="fill: none;"\n                    ry="0" fill="none" rx="0" y="0" />\n            </g>\n            <g fill="none" stroke-linejoin="round"\n                id="strokes-7114c630-6249-80f2-8007-a1dced69c202-76492864-abc8-803b-8007-a1dc975bb728" class="strokes">\n                <g class="stroke-shape">\n                    <rect rx="0" ry="0" x="0" y="0"\n                        transform="matrix(1.000000, 0.000000, 0.000000, 1.000000, 0.000000, 0.000000)" width="24"\n                        height="24"\n                        style="fill: none; stroke-width: 2; stroke: rgb(255, 255, 255); stroke-opacity: 1;" />\n                </g>\n            </g>\n        </g>\n    </g>\n</svg>';

  // core/icons/emoji.svg
  var emoji_default = '<svg id="vector" xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24"><path fill="#000000" d="M12,12m-10,0a10,10 0,1 1,20 0a10,10 0,1 1,-20 0" fill-opacity="0" stroke-linejoin="round" stroke-linecap="round" stroke="#FFFFFF" stroke-width="2" id="path_0"/><path fill="#000000" d="M8,14s1.5,2 4,2 4,-2 4,-2" fill-opacity="0" stroke-linejoin="round" stroke-linecap="round" stroke="#FFFFFF" stroke-width="2" id="path_1"/><path fill="#000000" d="M9,9L9.01,9" fill-opacity="0" stroke-linejoin="round" stroke-linecap="round" stroke="#FFFFFF" stroke-width="2" id="path_2"/><path fill="#000000" d="M15,9L15.01,9" fill-opacity="0" stroke-linejoin="round" stroke-linecap="round" stroke="#FFFFFF" stroke-width="2" id="path_3"/></svg>';

  // core/icons/chevron_right.svg
  var chevron_right_default = '<svg id="vector" xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24"><path fill="#000000" d="M9,6l6,6l-6,6" fill-opacity="0" stroke-linejoin="round" stroke-linecap="round" stroke="#ffffff" stroke-width="2" id="path_0"/></svg>';

  // core/icons/mic_fill.svg
  var mic_fill_default = '<svg id="vector" xmlns="http://www.w3.org/2000/svg" width="19.5" height="19.5" viewBox="0 0 19.5 19.5"><path fill="#FFFFFF" d="M9.75,1.5C8.507,1.5 7.5,2.507 7.5,3.75L7.5,9.75C7.5,10.993 8.507,12 9.75,12C10.993,12 12,10.993 12,9.75L12,3.75C12,2.507 10.993,1.5 9.75,1.5ZZ" stroke-linejoin="round" stroke-linecap="round" id="path_0"/><path fill="#000000" d="M9.75,1.5C8.507,1.5 7.5,2.507 7.5,3.75L7.5,9.75C7.5,10.993 8.507,12 9.75,12C10.993,12 12,10.993 12,9.75L12,3.75C12,2.507 10.993,1.5 9.75,1.5ZZ" fill-opacity="0" stroke-linejoin="round" stroke-linecap="round" stroke="#FFFFFF" stroke-width="1.5" id="path_1"/><path fill="#000000" d="M15,8.25L15,9.75C15,12.649 12.649,15 9.75,15C6.851,15 4.5,12.649 4.5,9.75L4.5,8.25" fill-opacity="0" stroke-linejoin="round" stroke-linecap="round" stroke="#FFFFFF" stroke-width="1.5" id="path_2"/><path fill="#000000" d="M9.75,15L9.75,18" fill-opacity="0" stroke-linejoin="round" stroke-linecap="round" stroke="#FFFFFF" stroke-width="1.5" id="path_3"/><path fill="#000000" d="M6.75,18L12.75,18" fill-opacity="0" stroke-linejoin="round" stroke-linecap="round" stroke="#FFFFFF" stroke-width="1.5" id="path_4"/></svg>';

  // core/icons/globe.svg
  var globe_default = '<svg width="24" xmlns="http://www.w3.org/2000/svg" height="24" id="screenshot-ee7c4699-15d2-8098-8002-fe97343c5dcb" viewBox="0 0 24 24" xmlns:xlink="http://www.w3.org/1999/xlink" fill="none" version="1.1"><g id="shape-ee7c4699-15d2-8098-8002-fe97343c5dcb" width="24" class="feather feather-globe" height="24" rx="0" ry="0" style="fill: rgb(0, 0, 0);"><g id="shape-ee7c4699-15d2-8098-8002-fe97343d2335" style="display: none;"><g class="fills" id="fills-ee7c4699-15d2-8098-8002-fe97343d2335"><rect width="24" height="24" x="0" stroke-linejoin="round" transform="matrix(1.000000, 0.000000, 0.000000, 1.000000, 0.000000, 0.000000)" style="fill: none;" ry="0" fill="none" stroke-linecap="round" rx="0" y="0"/></g><g fill="none" stroke-linejoin="round" stroke-linecap="round" id="strokes-ca0400c1-89d2-804b-8007-b2a6e093d721-ee7c4699-15d2-8098-8002-fe97343d2335" class="strokes"><g class="stroke-shape"><rect rx="0" ry="0" x="0" y="0" transform="matrix(1.000000, 0.000000, 0.000000, 1.000000, 0.000000, 0.000000)" width="24" height="24" style="fill: none; stroke-width: 2; stroke: rgb(255, 255, 255); stroke-opacity: 1;"/></g></g></g><g id="shape-ee7c4699-15d2-8098-8002-fe97343e4bda"><g class="fills" id="fills-ee7c4699-15d2-8098-8002-fe97343e4bda"><ellipse cy="12" stroke-linejoin="round" transform="matrix(1.000000, 0.000000, 0.000000, 1.000000, 0.000000, 0.000000)" style="fill: none;" ry="10" fill="none" stroke-linecap="round" rx="10" cx="12"/></g><g fill="none" stroke-linecap="round" stroke-linejoin="round" id="strokes-ca0400c1-89d2-804b-8007-b2a6e094ebe1-ee7c4699-15d2-8098-8002-fe97343e4bda" class="strokes"><g class="stroke-shape"><ellipse cx="12" cy="12" rx="10" ry="10" transform="matrix(1.000000, 0.000000, 0.000000, 1.000000, 0.000000, 0.000000)" style="fill: none; stroke-width: 2; stroke: rgb(255, 255, 255); stroke-opacity: 1;"/></g></g></g><g id="shape-ee7c4699-15d2-8098-8002-fe97343f0a42"><g class="fills" id="fills-ee7c4699-15d2-8098-8002-fe97343f0a42"><path d="M2,12L22,12" fill="none" stroke-linejoin="round" stroke-linecap="round" style="fill: none;"/></g><g fill="none" stroke-linejoin="round" stroke-linecap="round" id="strokes-ca0400c1-89d2-804b-8007-b2a6e0954ca2-ee7c4699-15d2-8098-8002-fe97343f0a42" class="strokes"><g class="stroke-shape"><path d="M2,12L22,12" style="fill: none; stroke-width: 2; stroke: rgb(255, 255, 255); stroke-opacity: 1;"/></g></g></g><g id="shape-ee7c4699-15d2-8098-8002-fe97344075ff"><g class="fills" id="fills-ee7c4699-15d2-8098-8002-fe97344075ff"><path d="M12,2C14.50128173828125,4.7383575439453125,15.922760009765625,8.292037963867188,16,12C15.922760009765625,15.707962036132812,14.50128173828125,19.261642456054688,12,22C9.49871826171875,19.261642456054688,8.077239990234375,15.707962036132812,8,12C8.077239990234375,8.292037963867188,9.49871826171875,4.7383575439453125,12,2Z" fill="none" stroke-linecap="round" stroke-linejoin="round" style="fill: none;"/></g><g fill="none" stroke-linecap="round" stroke-linejoin="round" id="strokes-ca0400c1-89d2-804b-8007-b2a6e095ead2-ee7c4699-15d2-8098-8002-fe97344075ff" class="strokes"><g class="stroke-shape"><path d="M12,2C14.50128173828125,4.7383575439453125,15.922760009765625,8.292037963867188,16,12C15.922760009765625,15.707962036132812,14.50128173828125,19.261642456054688,12,22C9.49871826171875,19.261642456054688,8.077239990234375,15.707962036132812,8,12C8.077239990234375,8.292037963867188,9.49871826171875,4.7383575439453125,12,2Z" style="fill: none; stroke-width: 2; stroke: rgb(255, 255, 255); stroke-opacity: 1;"/></g></g></g></g></svg>';

  // core/icons/arrow-left.svg
  var arrow_left_default = `<svg width="24" xmlns="http://www.w3.org/2000/svg" height="24" id="screenshot-e1e675a9-fd15-80c6-8007-b2a71b675d31" viewBox="0 0 24 24" xmlns:xlink="http://www.w3.org/1999/xlink" fill="none" version="1.1"><g id="shape-e1e675a9-fd15-80c6-8007-b2a71b675d31"><g class="frame-container-wrapper"><g class="frame-container-blur"><g class="frame-container-shadows"><g fill="none"><g class="fills" id="fills-e1e675a9-fd15-80c6-8007-b2a71b675d31"><rect rx="0" ry="0" x="0" y="0" width="24" height="24" transform="matrix(1.000000, 0.000000, 0.000000, 1.000000, 0.000000, 0.000000)" class="frame-background"/></g><g class="frame-children"><g id="shape-e1e675a9-fd15-80c6-8007-b2a71b675d32" width="24" class="feather feather-arrow-left" height="24" rx="0" ry="0" style="fill: rgb(0, 0, 0);"><g id="shape-e1e675a9-fd15-80c6-8007-b2a71b675d33" style="display: none;"><g class="fills" id="fills-e1e675a9-fd15-80c6-8007-b2a71b675d33"><rect width="24" height="24" x="0" stroke-linejoin="round" transform="matrix(1.000000, 0.000000, 0.000000, 1.000000, 0.000000, 0.000000)" style="fill: none;" ry="0" fill="none" rx="0" y="0"/></g><g fill="none" stroke-linejoin="round" id="strokes-025c185f-6dff-8013-8007-b2a72d67e856-e1e675a9-fd15-80c6-8007-b2a71b675d33" class="strokes"><g class="inner-stroke-shape" transform="matrix(1.000000, 0.000000, 0.000000, 1.000000, 0.000000, 0.000000)"><defs><clipPath id="inner-stroke-render-3-e1e675a9-fd15-80c6-8007-b2a71b675d33-0"><use href="#stroke-shape-render-3-e1e675a9-fd15-80c6-8007-b2a71b675d33-0"/></clipPath><rect rx="0" ry="0" x="0" y="0" width="24" height="24" id="stroke-shape-render-3-e1e675a9-fd15-80c6-8007-b2a71b675d33-0" style="fill: none; stroke-width: 4; stroke: rgb(255, 255, 255); stroke-opacity: 1;"/></defs><use href="#stroke-shape-render-3-e1e675a9-fd15-80c6-8007-b2a71b675d33-0" clip-path="url('#inner-stroke-render-3-e1e675a9-fd15-80c6-8007-b2a71b675d33-0')"/></g></g></g><g id="shape-e1e675a9-fd15-80c6-8007-b2a71b6784c9"><g class="fills" id="fills-e1e675a9-fd15-80c6-8007-b2a71b6784c9"><path d="M19,12L5,12" fill="none" stroke-linejoin="round" style="fill: none;"/></g><g fill="none" stroke-linejoin="round" id="strokes-025c185f-6dff-8013-8007-b2a72d692db7-e1e675a9-fd15-80c6-8007-b2a71b6784c9" class="strokes"><g class="stroke-shape"><path d="M19,12L5,12" style="fill: none; stroke-width: 2; stroke: rgb(255, 255, 255); stroke-opacity: 1;"/></g></g></g><g id="shape-e1e675a9-fd15-80c6-8007-b2a71b6784ca"><g class="fills" id="fills-e1e675a9-fd15-80c6-8007-b2a71b6784ca"><path d="M12,19L5,12L12,5" fill="none" stroke-linejoin="round" style="fill: none;"/></g><g fill="none" stroke-linejoin="round" id="strokes-025c185f-6dff-8013-8007-b2a72d695fbe-e1e675a9-fd15-80c6-8007-b2a71b6784ca" class="strokes"><g class="stroke-shape"><path d="M12,19L5,12L12,5" style="fill: none; stroke-width: 2; stroke: rgb(255, 255, 255); stroke-opacity: 1;"/></g></g></g></g></g></g></g></g></g></g></svg>`;

  // core/icons/arrow-right.svg
  var arrow_right_default = `<svg width="24" xmlns="http://www.w3.org/2000/svg" height="24" id="screenshot-e1e675a9-fd15-80c6-8007-b2a71ca4251d" viewBox="0 0 24 24" xmlns:xlink="http://www.w3.org/1999/xlink" fill="none" version="1.1"><g id="shape-e1e675a9-fd15-80c6-8007-b2a71ca4251d"><g class="frame-container-wrapper"><g class="frame-container-blur"><g class="frame-container-shadows"><g fill="none"><g class="fills" id="fills-e1e675a9-fd15-80c6-8007-b2a71ca4251d"><rect rx="0" ry="0" x="0" y="0" width="24" height="24" transform="matrix(1.000000, 0.000000, 0.000000, 1.000000, 0.000000, 0.000000)" class="frame-background"/></g><g class="frame-children"><g id="shape-e1e675a9-fd15-80c6-8007-b2a71ca47bd2" width="24" class="feather feather-arrow-right" height="24" rx="0" ry="0" style="fill: rgb(0, 0, 0);"><g id="shape-e1e675a9-fd15-80c6-8007-b2a71ca47bd3" style="display: none;"><g class="fills" id="fills-e1e675a9-fd15-80c6-8007-b2a71ca47bd3"><rect width="24" height="24" x="0" stroke-linejoin="round" transform="matrix(1.000000, 0.000000, 0.000000, 1.000000, 0.000000, 0.000000)" style="fill: none;" ry="0" fill="none" rx="0" y="0"/></g><g fill="none" stroke-linejoin="round" id="strokes-465f46e2-e50e-8017-8007-b2a733938bd7-e1e675a9-fd15-80c6-8007-b2a71ca47bd3" class="strokes"><g class="inner-stroke-shape" transform="matrix(1.000000, 0.000000, 0.000000, 1.000000, 0.000000, 0.000000)"><defs><clipPath id="inner-stroke-render-3-e1e675a9-fd15-80c6-8007-b2a71ca47bd3-0"><use href="#stroke-shape-render-3-e1e675a9-fd15-80c6-8007-b2a71ca47bd3-0"/></clipPath><rect rx="0" ry="0" x="0" y="0" width="24" height="24" id="stroke-shape-render-3-e1e675a9-fd15-80c6-8007-b2a71ca47bd3-0" style="fill: none; stroke-width: 4; stroke: rgb(255, 255, 255); stroke-opacity: 1;"/></defs><use href="#stroke-shape-render-3-e1e675a9-fd15-80c6-8007-b2a71ca47bd3-0" clip-path="url('#inner-stroke-render-3-e1e675a9-fd15-80c6-8007-b2a71ca47bd3-0')"/></g></g></g><g id="shape-e1e675a9-fd15-80c6-8007-b2a71ca47bd4"><g class="fills" id="fills-e1e675a9-fd15-80c6-8007-b2a71ca47bd4"><path d="M5,12L19,12" fill="none" stroke-linejoin="round" style="fill: none;"/></g><g fill="none" stroke-linejoin="round" id="strokes-465f46e2-e50e-8017-8007-b2a73394c815-e1e675a9-fd15-80c6-8007-b2a71ca47bd4" class="strokes"><g class="stroke-shape"><path d="M5,12L19,12" style="fill: none; stroke-width: 2; stroke: rgb(255, 255, 255); stroke-opacity: 1;"/></g></g></g><g id="shape-e1e675a9-fd15-80c6-8007-b2a71ca47bd5"><g class="fills" id="fills-e1e675a9-fd15-80c6-8007-b2a71ca47bd5"><path d="M12,5L19,12L12,19" fill="none" stroke-linejoin="round" style="fill: none;"/></g><g fill="none" stroke-linejoin="round" id="strokes-465f46e2-e50e-8017-8007-b2a733957b4d-e1e675a9-fd15-80c6-8007-b2a71ca47bd5" class="strokes"><g class="stroke-shape"><path d="M12,5L19,12L12,19" style="fill: none; stroke-width: 2; stroke: rgb(255, 255, 255); stroke-opacity: 1;"/></g></g></g></g></g></g></g></g></g></g></svg>`;

  // core/icons/undo.svg
  var undo_default = '<svg id="vector" xmlns="http://www.w3.org/2000/svg" width="24.0d" height="24.0d" viewBox="0 0 24.0 24.0"><path fill="#000000" d="M9,14l-5,-5l5,-5" fill-opacity="0" stroke-linejoin="round" stroke-linecap="round" stroke="#ffffff" stroke-width="2.0" id="path_0"/><path fill="#000000" d="M20,20v-7a4,4 0,0 0,-4 -4H4" fill-opacity="0" stroke-linejoin="round" stroke-linecap="round" stroke="#ffffff" stroke-width="2.0" id="path_1"/></svg>';

  // core/icons/numpad.svg
  var numpad_default = '<svg id="vector" xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24"><path fill="#ffffff" d="M6.779,9.406L8.278,9.406L8.278,2.213L7.536,2.213L5.099,3.146L5.099,4.381L6.779,3.732ZM13.859,9.406L18.839,9.406L18.839,8.234L15.802,8.234L17.418,6.486Q17.946,5.9 18.319,5.358Q18.693,4.816 18.693,4.098Q18.693,3.253 18.087,2.702Q17.482,2.15 16.285,2.15Q15.162,2.15 14.493,2.782Q13.824,3.414 13.824,4.43L13.824,4.596L15.338,4.596L15.338,4.455Q15.338,3.874 15.599,3.58Q15.861,3.288 16.295,3.288Q16.725,3.288 16.942,3.536Q17.16,3.786 17.16,4.157Q17.16,4.557 16.928,4.926Q16.695,5.294 16.281,5.754L13.859,8.498Z" stroke-linejoin="round" stroke-linecap="round" stroke="#000000" stroke-opacity="0" stroke-width="0.765" id="path_0"/><path fill="#ffffff" d="M4.577,19.448Q4.577,20.385 5.202,20.969Q5.827,21.552 7.058,21.552Q8.283,21.552 8.957,20.971Q9.631,20.39 9.631,19.394Q9.631,18.73 9.269,18.281Q8.908,17.832 8.288,17.685L8.288,17.666Q8.864,17.451 9.133,17.009Q9.401,16.567 9.401,15.991Q9.401,15.234 8.82,14.692Q8.239,14.15 7.077,14.15Q5.949,14.15 5.327,14.741Q4.704,15.332 4.704,16.176L4.704,16.245L6.193,16.245L6.193,16.172Q6.193,15.732 6.408,15.502Q6.623,15.273 7.048,15.273Q7.458,15.273 7.67,15.505Q7.883,15.737 7.883,16.181Q7.883,16.655 7.624,16.916Q7.365,17.177 6.862,17.177L6.271,17.177L6.271,18.252L6.906,18.252Q7.497,18.252 7.795,18.523Q8.093,18.793 8.093,19.331Q8.093,19.892 7.834,20.161Q7.575,20.429 7.077,20.429Q6.579,20.429 6.323,20.165Q6.066,19.902 6.066,19.438L6.066,19.336L4.577,19.336ZM16.793,21.406L18.258,21.406L18.258,14.296L16.827,14.296L13.624,18.891L13.624,19.853L19.02,19.853L19.02,18.72L17.506,18.72L17.16,18.725L15.104,18.725L16.744,16.299L16.803,16.299L16.803,19.238L16.793,19.477Z" stroke-linejoin="round" stroke-linecap="round" stroke="#000000" stroke-opacity="0" stroke-width="0.765" id="path_1"/></svg>';

  // core/assets.ts
  var DefaultAssets = {
    "background": {
      colorKind: "constant",
      foregroundConstant: "#000000",
      backgroundConstant: "#ffffff",
      foregroundToken: "onKeyboardContainer",
      backgroundToken: "keyboardContainer",
      padding: {
        left: 0,
        top: 0,
        right: 0,
        bottom: 0
      },
      gap: {
        left: 1,
        top: 1,
        right: 1,
        bottom: 1
      },
      slicing: {
        left: 0,
        top: 0,
        right: 1,
        bottom: 1
      },
      targetDensity: 640
    },
    "icon": {
      targetDensity: 640
    },
    "other": {
      cropping: {
        left: 0,
        top: 0,
        right: 1,
        bottom: 1
      }
    }
  };
  function genUniqueName(fn) {
    return window.crypto.randomUUID() + "___" + (fn ?? "untitled");
  }
  function mergeDicts(first, second) {
    const result = {};
    for (const key in first) {
      if (key in second) {
        const firstVal = first[key];
        const secondVal = second[key];
        if (firstVal !== null && typeof firstVal === "object" && !Array.isArray(firstVal) && secondVal !== null && typeof secondVal === "object" && !Array.isArray(secondVal)) {
          result[key] = mergeDicts(firstVal, secondVal);
        } else {
          result[key] = secondVal;
        }
      } else {
        result[key] = first[key];
      }
    }
    for (const key in second) {
      if (!(key in first)) {
        result[key] = second[key];
      }
    }
    return result;
  }
  function getFileType(name) {
    const split = name.toLowerCase().split(".");
    const extension = split[split.length - 1];
    if (extension === "ttf" || extension === "otf") return "font";
    else return "image";
  }
  function toDataUrl(svgData) {
    return "data:image/svg+xml;utf8," + encodeURIComponent(svgData);
  }
  var DEFAULT_ICONS = {
    "shift_key": toDataUrl(shift_default),
    "delete_key": toDataUrl(delete_default),
    "space_key": toDataUrl(space_default),
    "space_key_for_number_layout": toDataUrl(space_2_default),
    "enter_key": toDataUrl(enter_default),
    "action_emoji": toDataUrl(emoji_default),
    "chevron_right": toDataUrl(chevron_right_default),
    "mic_fill": toDataUrl(mic_fill_default),
    "action_switch_language": toDataUrl(globe_default),
    "action_left": toDataUrl(arrow_left_default),
    "action_right": toDataUrl(arrow_right_default),
    "action_undo": toDataUrl(undo_default),
    "numpad": toDataUrl(numpad_default)
  };

  // src/systems/assets.ts
  var AssetStore = {
    EV_FILE_ADDED: "fileAdded",
    EV_IMG_LOADED: "imageLoaded",
    EV_FILE_REMOVED: "fileRemoved",
    store: {},
    reset: () => {
      Object.keys(AssetStore.store).forEach((v) => {
        State.ev.emit(AssetStore.EV_FILE_REMOVED, v);
        URL.revokeObjectURL(AssetStore.store[v].runtime.url);
      });
      AssetStore.store = {};
      addBuiltInAssets();
    },
    add: addAsset,
    remove: removeAsset,
    update: updateAsset,
    loadSaved: loadSavedAsset
  };
  async function createFontPreview(filename, url) {
    const fontName = filename + "FontPreview";
    const fontFace = new FontFace(fontName, `url("${url}")`);
    await fontFace.load();
    document.fonts.add(fontFace);
    const canvas = document.createElement("canvas");
    canvas.width = 64;
    canvas.height = 64;
    const ctx = canvas.getContext("2d");
    if (!ctx) throw Error("No ctx2d");
    ctx.fillStyle = "#fff";
    ctx.fillRect(0, 0, canvas.width, canvas.height);
    ctx.fillStyle = "#000";
    ctx.font = `48px "${fontName}"`;
    ctx.textBaseline = "middle";
    ctx.textAlign = "center";
    ctx.fillText("Aa", 32, 32);
    const blob = await new Promise((res) => canvas.toBlob(res));
    if (!blob) throw Error("no blob");
    const result = URL.createObjectURL(blob);
    document.fonts.delete(fontFace);
    return [blob, result];
  }
  function setPreviewAndImgOnAsset(asset, assetName, file) {
    const url = asset.runtime.url;
    let previewPromise;
    if (asset.meta.type === "font") {
      if (asset.meta.kind !== "other") {
        console.error("A font is only permitted on 'other' kind.");
        return false;
      }
      previewPromise = createFontPreview(genUniqueName(""), url);
    } else {
      previewPromise = (async () => [file, url])();
    }
    previewPromise.then(([data, uri]) => {
      asset.runtime.preview = uri;
      createImageBitmap(data).then((img) => {
        asset.runtime.img = img;
        if (AssetStore.store[assetName]) {
          State.ev.emit(AssetStore.EV_IMG_LOADED, assetName);
        }
      });
    });
    return true;
  }
  function updateAsset(assetName, newFile) {
    const asset = AssetStore.store[assetName];
    if (!asset) return false;
    const typeName = newFile.name ? getFileType(newFile.name) : asset.meta.type;
    if (typeName !== asset.meta.type) {
      console.error("Mismatching type! That's illegal", asset, newFile.name);
      return false;
    }
    const url = URL.createObjectURL(newFile);
    const newAsset = structuredClone(asset);
    newAsset.runtime = {
      url,
      preview: void 0,
      img: void 0
    };
    setPreviewAndImgOnAsset(newAsset, assetName, newFile);
    State.execute(`Replace asset ${asset.meta.name}`, () => {
      AssetStore.store[assetName] = newAsset;
      State.ev.emit(AssetStore.EV_IMG_LOADED, assetName);
    }, () => {
      AssetStore.store[assetName] = asset;
      State.ev.emit(AssetStore.EV_IMG_LOADED, assetName);
    });
  }
  function makeAsset(file, kind, name) {
    const assetName = genUniqueName(name ?? file.name);
    const url = URL.createObjectURL(file);
    const obj = {
      runtime: {
        url
      },
      meta: {
        name: name ?? file.name,
        type: getFileType(name ?? file.name),
        kind,
        builtin: false
      },
      data: structuredClone(DefaultAssets[kind])
    };
    if (!setPreviewAndImgOnAsset(obj, assetName, file)) throw Error("cant set preview");
    return [assetName, obj];
  }
  function addAsset(file, kind, name, overrides) {
    const [assetName, asset] = makeAsset(file, kind, name);
    if (overrides) {
      Object.keys(overrides).forEach((k) => asset.data[k] = overrides[k]);
    }
    State.execute(`Add asset ${name ?? file.name}`, () => {
      AssetStore.store[assetName] = asset;
      State.ev.emit(AssetStore.EV_FILE_ADDED, assetName);
    }, () => {
      delete AssetStore.store[assetName];
      State.ev.emit(AssetStore.EV_FILE_REMOVED, assetName);
    });
    return assetName;
  }
  function addBuiltinAsset(name, url, kind) {
    const asset = {
      runtime: {
        url
      },
      meta: {
        name,
        type: getFileType(name),
        kind,
        builtin: true
      },
      data: structuredClone(DefaultAssets[kind])
    };
    const img = new Image();
    img.onload = () => {
      asset.runtime.img = img;
      State.ev.emit(AssetStore.EV_IMG_LOADED, name);
    };
    img.src = url;
    AssetStore.store[name] = asset;
    State.ev.emit(AssetStore.EV_FILE_ADDED, name);
  }
  function addBuiltInAssets() {
    Object.entries(DEFAULT_ICONS).forEach(([filename, url]) => {
      addBuiltinAsset(filename, url, "icon");
    });
  }
  function removeAsset(filename) {
    const item = AssetStore.store[filename];
    if (!item) return;
    State.execute(`Remove asset ${item.meta.name}`, () => {
      delete AssetStore.store[filename];
      State.ev.emit(AssetStore.EV_FILE_REMOVED, filename);
    }, () => {
      AssetStore.store[filename] = item;
      State.ev.emit(AssetStore.EV_FILE_ADDED, filename);
    });
  }
  function loadSavedAsset(assetName, meta, data, blob, undoable) {
    const url = URL.createObjectURL(blob);
    const d2 = mergeDicts(structuredClone(DefaultAssets[meta.kind]), data);
    const obj = {
      runtime: { url },
      meta,
      data: d2
    };
    if (!setPreviewAndImgOnAsset(obj, assetName, blob)) throw new Error("cant set preview");
    if (undoable === true) {
      State.execute(`Add asset ${meta.name}`, () => {
        AssetStore.store[assetName] = obj;
        State.ev.emit(AssetStore.EV_FILE_ADDED, assetName);
      }, () => {
        delete AssetStore.store[assetName];
        State.ev.emit(AssetStore.EV_FILE_REMOVED, assetName);
      });
    } else {
      AssetStore.store[assetName] = obj;
      State.ev.emit(AssetStore.EV_FILE_ADDED, assetName);
    }
  }
  var assets_default = AssetStore;

  // src/db.ts
  var DB_NAME = "asndajfs";
  var DB_VERSION = 1;
  var dbPromise = openDB(DB_NAME, DB_VERSION, {
    upgrade(db, oldVersion, _newVersion, _ev) {
      if (oldVersion === 0) {
        const projectStore = db.createObjectStore("projects", {
          keyPath: "uid"
        });
        projectStore.createIndex("by-modified", "modified", { unique: false });
        projectStore.createIndex("by-name", "name", { unique: false });
        const assetStore = db.createObjectStore("assets", {
          keyPath: "assetName"
        });
        assetStore.createIndex("by-project", "projectUid", { unique: false });
        assetStore.createIndex("by-project-name", ["projectUid", "assetName"], { unique: true });
      }
    },
    blocked(_currentVersion, _blockedVersion, _ev) {
      alert("Blocked, close other tabs");
    },
    blocking(_currentVersion, _blockedVersion, _ev) {
      alert("Blocking, refresh this tab");
    },
    terminated() {
      alert("Terminated.");
    }
  });
  async function saveProject() {
    if (!state_default.isProjectLoaded) return;
    const db = await dbPromise;
    const now = Date.now();
    const uid = state_default.projectUid;
    if (!uid) return;
    const project = {
      uid,
      name: state_default.theme.name,
      modified: now,
      theme: state_default.theme,
      tokenProject: state_default.tokenProject ?? null,
      assets: []
    };
    const assets = [];
    for (const assetName of Object.keys(assets_default.store)) {
      const asset = assets_default.store[assetName];
      if (asset.meta.builtin) continue;
      project.assets.push({
        assetName,
        meta: asset.meta,
        data: asset.data
      });
      const url = asset.runtime.url;
      const blob = await (await fetch(url)).blob();
      assets.push({
        assetName,
        projectUid: uid,
        blob
      });
    }
    const tx = db.transaction(["projects", "assets"], "readwrite");
    const projectStore = tx.objectStore("projects");
    const assetStore = tx.objectStore("assets");
    await projectStore.put(project);
    for (const asset of assets) {
      await assetStore.put(asset);
    }
    await tx.done;
    alert("Saved project " + project.name);
    state_default.markNonDirty();
    return true;
  }
  async function getLatestProjects(limit = 20) {
    const db = await dbPromise;
    const index = db.transaction("projects").store.index("by-modified");
    const projects = [];
    let cursor = await index.openCursor(null, "prev");
    while (cursor && projects.length < limit) {
      projects.push({
        uid: cursor.value.uid,
        name: cursor.value.name,
        modified: cursor.value.modified
      });
      cursor = await cursor.continue();
    }
    return projects;
  }
  async function loadProject(uid) {
    const db = await dbPromise;
    const tx = db.transaction(["projects", "assets"], "readonly");
    const projectStore = tx.objectStore("projects");
    const assetStore = tx.objectStore("assets");
    const project = await projectStore.get(uid);
    if (!project) {
      throw new Error("Project not found! " + uid);
    }
    const assetIndex = assetStore.index("by-project");
    const assets = await assetIndex.getAll(uid);
    await tx.done;
    const newTheme = mergeDicts(structuredClone(DEFAULT_THEME), project.theme);
    state_default.newProject("load", () => {
      state_default.theme = newTheme;
      state_default.projectUid = uid;
      state_default.tokenProject = project.tokenProject ?? null;
      state_default.tokenResolution = null;
      for (const asset of project.assets) {
        const { assetName, meta, data } = asset;
        const savedBlob = assets.filter((v) => v.assetName === assetName);
        if (savedBlob.length !== 1) {
          console.error("Saved blob not found, or multiple found!", assetName, savedBlob);
          continue;
        }
        assets_default.loadSaved(assetName, meta, data, savedBlob[0].blob);
      }
    });
    state_default.markNonDirty();
  }
  var Persistence = {
    save: saveProject,
    getRecent: getLatestProjects,
    load: loadProject
  };
  globalThis.Persistence = Persistence;

  // src/event.js
  var Ev = {
    makeEventBus: () => {
      const t = new EventTarget();
      return {
        target: t,
        emit: (n, ...p) => t.dispatchEvent(new CustomEvent(n, { detail: p })),
        listen: (n, c) => Array.isArray(n) ? n.forEach((v) => t.addEventListener(v, (e) => c(...e.detail))) : t.addEventListener(n, (e) => c(...e.detail)),
        unlisten: (n, c) => Array.isArray(n) ? n.forEach((v) => t.removeEventListener(v, c)) : t.removeEventListener(n, c)
      };
    }
  };
  var event_default = Ev;

  // src/state.js
  var uniqueCounter = 0;
  var State2 = {
    isProjectLoaded: false,
    ev: event_default.makeEventBus(),
    EV_RESET: "reset",
    EV_LOADED: "projectLoaded",
    EV_COMMAND: "command",
    execute: executeCommand,
    commands: [],
    redoableCommands: [],
    unique: () => genUniqueName(uniqueCounter++),
    projectUid: null,
    init: initState,
    redo,
    undo,
    canUndo: () => State2.commands.length > 1,
    canRedo: () => State2.redoableCommands.length > 0,
    isDirty: () => {
      if (!State2.isProjectLoaded) return false;
      if (State2.commands.length === 0) return false;
      return State2.commands[State2.commands.length - 1].saved !== true;
    },
    markNonDirty: () => {
      if (!State2.isProjectLoaded) return;
      if (State2.commands.length === 0) return;
      State2.commands.forEach((v) => v.saved = void 0);
      State2.commands[State2.commands.length - 1].saved = true;
    },
    paste,
    canPaste: () => false,
    newProject: (kind, initializer) => {
      State2.ev.emit(State2.EV_RESET);
      State2.theme = structuredClone(DEFAULT_THEME);
      State2.tokenProject = null;
      State2.tokenResolution = null;
      State2.isProjectLoaded = true;
      State2.commands = [];
      State2.redoableCommands = [];
      State2.projectUid = genUniqueName(uniqueCounter++);
      assets_default.reset();
      if (initializer) initializer();
      State2.ev.emit(State2.EV_LOADED);
      executeCommand("Load project", () => {
      }, () => {
      });
      State2.markNonDirty();
    },
    openProject: () => console.log("open project"),
    saveProject: () => Persistence.save(),
    theme: structuredClone(DEFAULT_THEME),
    // Editable multi-theme token inheritance graph ({format, activeTheme, themes})
    // and the last resolveTokenProject() result for the active theme.
    tokenProject: null,
    tokenResolution: null,
    EV_EDITING_ASSET_CHANGE: "editingAssetChange",
    EV_ASSET_EDITED: "assetEdited",
    editingAsset: void 0,
    setCurrentEditingAsset
  };
  function setCurrentEditingAsset(fname) {
    if (State2.editingAsset === fname) return;
    State2.editingAsset = fname;
    State2.ev.emit(State2.EV_EDITING_ASSET_CHANGE, "set", fname);
  }
  function executeCommand(name, fwd, bwd, arg) {
    if (!State2.isProjectLoaded) {
      alert("No project is loaded. Load a project in File > New project...");
      bwd();
      State2.ev.emit(State2.EV_COMMAND, name, "backward");
      if (arg) State2.ev.emit(arg, "backward");
      return;
    }
    const commandObj = { name, forward: () => {
      fwd();
      State2.ev.emit(State2.EV_COMMAND, name, "forward");
      if (arg) State2.ev.emit(arg, "forward");
    }, backward: () => {
      bwd();
      State2.ev.emit(State2.EV_COMMAND, name, "backward");
      if (arg) State2.ev.emit(arg, "backward");
    } };
    State2.redoableCommands = [];
    State2.commands.push(commandObj);
    commandObj.forward();
  }
  function paste() {
  }
  function undo() {
    if (State2.commands.length >= 1) {
      const lastCommand = State2.commands.pop();
      State2.redoableCommands.push(lastCommand);
      lastCommand.backward();
    }
  }
  function redo() {
    if (State2.redoableCommands.length >= 0) {
      const lastCommand = State2.redoableCommands.pop();
      State2.commands.push(lastCommand);
      lastCommand.forward();
    }
  }
  function initState() {
    setTimeout(() => globalThis.Ui.showWindow(globalThis.AboutWindow), 50);
    window.addEventListener("beforeunload", function(e) {
      let confirmationMessage = "There are unsaved changes in this project. If you leave this page, your changes will be lost.";
      if (State2.isDirty()) {
        (e || window.event).returnValue = confirmationMessage;
        return confirmationMessage;
      }
    });
  }
  var state_default = State2;
  globalThis.State = State2;

  // src/quickh.js
  var activeNamespaces = [];
  var namespaceCounts = {};
  function namespaced(namespace, name, constructor) {
    if (constructor === void 0) {
      constructor = name;
      name = "untitled";
    }
    namespaceCounts[name] = (namespaceCounts[name] ?? -1) + 1;
    if (namespaceCounts[name] !== 0) name = name + namespaceCounts[name];
    activeNamespaces.push({ namespace, name });
    const result = constructor();
    activeNamespaces.pop();
    return result;
  }
  function activeNamespace() {
    if (activeNamespaces.length === 0) return null;
    else return activeNamespaces[activeNamespaces.length - 1];
  }
  function quickh(type, props, ...children) {
    if (type === null) {
      return document.createTextNode(props);
    }
    const el = document.createElement(type);
    if (props) {
      if (props["id"] !== void 0) {
        const namespace = activeNamespace();
        if (namespace) {
          namespace.namespace[props["id"]] = el;
          props["id"] = namespace.name + "_" + props["id"];
        }
        ui_default.id[props["id"]] = el;
      }
      for (const [k, v] of Object.entries(props)) {
        if (v === void 0) continue;
        if (k === "for") {
          const namespace = activeNamespace();
          if (namespace) {
            el.setAttribute("for", namespace.name + "_" + v);
            continue;
          }
        }
        if (k === "className") {
          el.className = v;
          continue;
        }
        if (k === "style" && typeof v === "object") {
          Object.assign(el.style, v);
          continue;
        }
        if (k.startsWith("on") && typeof v === "function") {
          if (k.toLowerCase() === "oncreate") {
            v(el);
            continue;
          }
          el.addEventListener(k.slice(2).toLowerCase(), v);
          continue;
        }
        if (k.toLowerCase() === "detectpointer") {
          let pressing = void 0;
          el.addEventListener("pointerdown", (ev) => {
            pressing = ev.pointerId;
            v(ev, 0);
            const pointerMoveListener = (ev2) => {
              if (pressing === ev2.pointerId) v(ev2, 1);
            };
            const pointerCancelListener = (ev2) => {
              if (pressing === ev2.pointerId) {
                pressing = void 0;
                v(ev2, 2);
                document.removeEventListener("pointermove", pointerMoveListener);
                document.removeEventListener("pointerup", pointerCancelListener);
              }
            };
            document.addEventListener("pointermove", pointerMoveListener);
            document.addEventListener("pointerup", pointerCancelListener);
          });
          continue;
        }
        if (k === "disabled" && !v) continue;
        el.setAttribute(k, v);
      }
    }
    const add = (kids) => {
      for (const c of kids) {
        if (c === void 0 || c === false) continue;
        if (Array.isArray(c)) add(c);
        else el.appendChild(
          c instanceof Node ? c : document.createTextNode(String(c))
        );
      }
    };
    add(children);
    return el;
  }

  // src/ui/menu.jsx
  function getItemName(item) {
    return item.name.replace("&", "");
  }
  function getItemNameUnderlined(item, underline) {
    if (underline) {
      const idx = item.name.indexOf("&");
      if (idx === -1) return item.name;
      else return /* @__PURE__ */ ui_default.quickh("span", null, item.name.substr(0, idx), /* @__PURE__ */ ui_default.quickh("u", null, item.name.substr(idx + 1, 1)), item.name.substr(idx + 2));
    } else return getItemName(item);
  }
  function getItemAlt(item) {
    const idx = item.name.indexOf("&");
    if (idx === -1) return void 0;
    return item.name[idx + 1];
  }
  function makePopup(items) {
    return /* @__PURE__ */ ui_default.quickh("ul", { className: "popup", style: { display: "none" } }, items.map((it) => {
      return /* @__PURE__ */ ui_default.quickh("li", { className: "item" }, /* @__PURE__ */ ui_default.quickh(
        "button",
        {
          disabled: it.enabled ? !it.enabled() : false,
          onclick: () => {
            it.action();
            closeAllPopups();
          },
          oncreate: (el) => it.el = el
        },
        /* @__PURE__ */ ui_default.quickh("span", { className: "label" }, it.uname),
        it.shortcut && /* @__PURE__ */ ui_default.quickh("span", { className: "shortcut" }, it.shortcut)
      ));
    }));
  }
  var underlineClass = "underline-accelerators";
  function togglePopup(top, popup) {
    const showing = popups.includes(popup);
    const underlineEls = ui_default.query("." + underlineClass);
    const wasUnderlineShowing = underlineEls.length > 0;
    underlineEls.forEach((v) => v.classList.remove(underlineClass));
    closeAllPopups();
    if (!showing) {
      top.items.forEach((v) => {
        if (v.enabled) {
          if (v.enabled()) {
            v.el.removeAttribute("disabled");
          } else {
            v.el.setAttribute("disabled", "true");
          }
        }
      });
      popups.push(popup);
      popups.forEach((p) => p.style.display = "block");
      if (wasUnderlineShowing) {
        popups.forEach((p) => {
          p.previousElementSibling.classList.add(underlineClass);
          p.classList.add(underlineClass);
        });
      }
    } else {
      if (wasUnderlineShowing) ui_default.id.menuBar.classList.add(underlineClass);
    }
  }
  var popups = [];
  function closeAllPopups() {
    popups.forEach((p) => p.style.display = "none");
    popups.length = 0;
    const underlineEls = ui_default.query("." + underlineClass);
    const wasUnderlineShowing = underlineEls.length > 0;
    underlineEls.forEach((v) => v.classList.remove(underlineClass));
    if (wasUnderlineShowing) ui_default.id.menuBar.classList.add(underlineClass);
  }
  function buildMenuBar(menu2) {
    const enrichEl = (v) => {
      v.alt = getItemAlt(v).toLowerCase();
      v.uname = getItemNameUnderlined(v, true);
      v.name = getItemName(v);
      return true;
    };
    menu2.forEach((v) => enrichEl(v) && v.items.forEach((v2) => enrichEl(v2)));
    window.addEventListener("keydown", (e) => {
      if (e.key === "Escape") closeAllPopups();
    });
    window.addEventListener("mousedown", (e) => {
      if (!ui_default.id.menuBar.contains(e.target)) closeAllPopups();
    });
    let altDown = false;
    function underlineAltLetters(show) {
      if (show) {
        const classList = popups.length > 0 ? popups[0].classList : ui_default.id.menuBar.classList;
        classList.add(underlineClass);
      } else {
        ui_default.query("." + underlineClass).forEach((v) => v.classList.remove(underlineClass));
      }
    }
    window.addEventListener("keydown", (e) => {
      if (e.key === "Alt") {
        altDown = true;
        underlineAltLetters(true);
        e.preventDefault();
      }
    });
    window.addEventListener("keyup", (e) => {
      if (e.key === "Alt") {
        altDown = false;
        underlineAltLetters(false);
        e.preventDefault();
      }
    });
    let shortcutRegistry = Object.fromEntries(
      menu2.map((v) => v.items.map((v2) => [v2.shortcut ? v2.shortcut.toLowerCase() : void 0, v2])).flat().filter((v) => v[0] !== void 0)
    );
    window.addEventListener("keydown", (e) => {
      const target = e.target;
      const isEditing = target && (target.tagName === "INPUT" && !["button", "checkbox", "radio", "submit", "reset"].includes(target.type) || target.tagName === "TEXTAREA" || target.isContentEditable);
      if (isEditing) {
        if (altDown) {
          altDown = false;
          underlineAltLetters(false);
        }
        return;
      }
      let canUseShortcut = popups.length === 0;
      if (altDown && e.key.length === 1 && !e.ctrlKey && !e.shiftKey) {
        const key = e.key.toLowerCase();
        const subtop = menu2.find((v) => popups.includes(v.el.nextSibling));
        if (subtop) {
          if (subtop.alt === key) {
            e.preventDefault();
            togglePopup(subtop, subtop.el.nextSibling);
            canUseShortcut = false;
          } else {
            const item = subtop.items.find((v) => v.alt === key);
            if (item) {
              e.preventDefault();
              if (!item.enabled || item.enabled()) {
                item.action();
                closeAllPopups();
              }
              canUseShortcut = false;
            }
          }
        } else {
          const top = menu2.find((v) => v.alt === key);
          if (top) {
            e.preventDefault();
            togglePopup(top, top.el.nextSibling);
            canUseShortcut = false;
          }
        }
      }
      if (canUseShortcut) {
        const pieces = [];
        if (e.ctrlKey) pieces.push("ctrl");
        if (e.shiftKey) pieces.push("shift");
        if (e.altKey) pieces.push("alt");
        pieces.push(e.key.toLowerCase());
        const canon = pieces.join("+");
        const item = shortcutRegistry[canon];
        if (item !== void 0 && (!e.altKey || popups.length === 0)) {
          e.preventDefault();
          if (!item.enabled || item.enabled()) item.action();
        }
      }
    });
    return /* @__PURE__ */ ui_default.quickh("header", { id: "menuBar", className: "menu-bar" }, /* @__PURE__ */ ui_default.quickh("ul", { className: "menu-strip" }, menu2.map((top) => /* @__PURE__ */ ui_default.quickh("li", { className: "top-level" }, /* @__PURE__ */ ui_default.quickh(
      "button",
      {
        className: "strip-label",
        accessKey: top.alt,
        onclick: (e) => togglePopup(top, e.currentTarget.nextSibling),
        oncreate: (el) => top.el = el
      },
      top.uname
    ), makePopup(top.items)))));
  }

  // src/windows/AboutWindow.jsx
  function aboutWindowContents() {
    return /* @__PURE__ */ ui_default.quickh("div", { style: "width: 400px; max-height: 700px; overflow: scroll; padding: 8px;" }, /* @__PURE__ */ ui_default.quickh("h1", null, "Theme Editor"), /* @__PURE__ */ ui_default.quickh("p", null, "This is an in-development version and is subject to change. It may be unstable, have missing or broken features."), /* @__PURE__ */ ui_default.quickh("h1", null, "Usage"), /* @__PURE__ */ ui_default.quickh("p", null, "Begin a project in File > New project. You can File > Save at any time for in-browser saving."), /* @__PURE__ */ ui_default.quickh("p", null, 'To set a keyboard background image, add an image to "Other assets", then drag it to Config > Background Image'), /* @__PURE__ */ ui_default.quickh("p", null, "To change keyboard background color, edit keyboardSurface"), /* @__PURE__ */ ui_default.quickh("p", null, 'To set a font, add a font to "Other assets", then drag it to Config > Font'), /* @__PURE__ */ ui_default.quickh("p", null, "By default most colors are set to automatic, meaning they're derived from other colors. You can still change them manually. It's recommended to keep them at auto as much as possible, since that normally ensures good color contrast."), /* @__PURE__ */ ui_default.quickh("p", null, 'Many colors come in pairs, for example primary and onPrimary. The "on" version defines the foreground color on that particular color.'), /* @__PURE__ */ ui_default.quickh("p", null, "To change all key colors, edit keyboardContainer in Colors. Also see onKeyboardContainer, keyboardContainerVariant and primary. To change individual key colors, you'll need to use custom borders and matchrules."), /* @__PURE__ */ ui_default.quickh("p", null, "To customize key borders, add border assets (or generate rectangle in Insert), add a matchrule, then drag the asset to matchrule. Instead of dragging you can also click on the left part of the matchrule to open a select window."), /* @__PURE__ */ ui_default.quickh("h2", null, "Saving"), /* @__PURE__ */ ui_default.quickh("p", null, "You can click File > Save for an in-browser save. You should get an alert if it was successful."), /* @__PURE__ */ ui_default.quickh("p", null, "Use File > Export for an exported zip. You can also import a zip. This is useful to backup your theme in case your browser deletes site data."), /* @__PURE__ */ ui_default.quickh("h2", null, "Exporting, publishing"), /* @__PURE__ */ ui_default.quickh("p", null, "Make sure your theme has no errors before exporting, especially contrast errors. Also double-check the color preview that the UI colors make sense."), /* @__PURE__ */ ui_default.quickh("p", null, "You can submit your theme for publishing at ", /* @__PURE__ */ ui_default.quickh("a", { href: "https://keyboard-themes.futo.tech/themes/new" }, "https://keyboard-themes.futo.tech/themes/new"), ". You should test your theme in FUTO Keyboard before publishing to make sure there are no last-minute fixes needed, if you can."), /* @__PURE__ */ ui_default.quickh("h2", null, "Borders and icons"), /* @__PURE__ */ ui_default.quickh("p", null, "Your border assets should be fairly low resolution. As an example, this one is 128x140"), /* @__PURE__ */ ui_default.quickh("img", { src: "example_border.png" }), /* @__PURE__ */ ui_default.quickh("p", null, "You will need to ", ui_default.iconEl("sliders"), " configure your border assets after adding, in particular set the foreground color."), /* @__PURE__ */ ui_default.quickh("p", null, "We use ", /* @__PURE__ */ ui_default.quickh("a", { href: "https://en.wikipedia.org/wiki/9-slice_scaling?useskin=vector" }, "9-slicing"), " to allow borders to support arbitrary key dimensions. You need to use the ", ui_default.iconEl("crop-simple"), " crop tool to adjust the slice center when configuring the asset. Example:"), /* @__PURE__ */ ui_default.quickh("img", { src: "example_border_9.png" }), /* @__PURE__ */ ui_default.quickh("p", null, "Your icons should be white. Example:"), /* @__PURE__ */ ui_default.quickh("img", { src: "example_icon.png" }), /* @__PURE__ */ ui_default.quickh("h2", null, "Matchrule syntax"), /* @__PURE__ */ ui_default.quickh("p", null, "Matchrules let you match specific keys or types of keys on a layout to apply a border or icon to. Use the autocomplete functionality to discover all available keywords."), /* @__PURE__ */ ui_default.quickh("p", null, "Multiple keywords apply an AND operation. So don't specify mutually exclusive rules like ", /* @__PURE__ */ ui_default.quickh("code", null, "normal functional"), " as that will exclude everything."), /* @__PURE__ */ ui_default.quickh("p", null, "Only the first matchrule gets applied. So put more specific ones above more broad ones, e.g. ones with ", /* @__PURE__ */ ui_default.quickh("code", null, "pressed"), " should be above all others."), /* @__PURE__ */ ui_default.quickh("p", null, "Some common examples:"), /* @__PURE__ */ ui_default.quickh("ul", null, /* @__PURE__ */ ui_default.quickh("li", null, /* @__PURE__ */ ui_default.quickh("code", null, "normal"), " - match normal alphabet letter keys"), /* @__PURE__ */ ui_default.quickh("li", null, /* @__PURE__ */ ui_default.quickh("code", null, "functional"), " - match darker keys"), /* @__PURE__ */ ui_default.quickh("li", null, /* @__PURE__ */ ui_default.quickh("code", null, "action"), " - match the enter key"), /* @__PURE__ */ ui_default.quickh("li", null, /* @__PURE__ */ ui_default.quickh("code", null, "functional row -1 col 0"), " - match ?123 key"), /* @__PURE__ */ ui_default.quickh("li", null, /* @__PURE__ */ ui_default.quickh("code", null, "icon shift_key"), " - match shift key"), /* @__PURE__ */ ui_default.quickh("li", null, /* @__PURE__ */ ui_default.quickh("code", null, "icon action_emoji"), " - match emoji key")), /* @__PURE__ */ ui_default.quickh("h3", null, "State Filters"), /* @__PURE__ */ ui_default.quickh("p", null, "You can test these by using the arrow pointer tool on the left: ", ui_default.iconEl("arrow-pointer"), ", to click on keyboard keys. Beware that if you override a key's border but don't add a matching pressed rule, there may be no visual indication for it being pressed."), /* @__PURE__ */ ui_default.quickh("ul", null, /* @__PURE__ */ ui_default.quickh("li", null, /* @__PURE__ */ ui_default.quickh("code", null, "popup"), " - Matches the key popup, which is there for alphabet letters on QWERTY"), /* @__PURE__ */ ui_default.quickh("li", null, /* @__PURE__ */ ui_default.quickh("code", null, "pressed"), " - Matches if key is currently pressed if popups are disabled, either by the user in settings, or by the key itself (e.g. functional keys like spacebar, backspace, numpad keys)")), /* @__PURE__ */ ui_default.quickh("p", null, 'Long-press a key with the arrow pointer tool to preview morekeys. You will probably need to add these rules! Test with keys "q" or "d" to see just one morekey, "k" or "l" to see a few on one line, and "a", "z", "." to see many with two lines. The morekeys will remain open until you tap a key again.'), /* @__PURE__ */ ui_default.quickh("ul", null, /* @__PURE__ */ ui_default.quickh("li", null, /* @__PURE__ */ ui_default.quickh("code", null, "morekeysbox"), " - The box drawn behind the morekeys"), /* @__PURE__ */ ui_default.quickh("li", null, /* @__PURE__ */ ui_default.quickh("code", null, "morekey"), " - The background for a morekey (common: transparent background, or same as morekeysbox)"), /* @__PURE__ */ ui_default.quickh("li", null, /* @__PURE__ */ ui_default.quickh("code", null, "morekey pressed"), " - The currently selected morekey (should be bright and visible against morekeysbox and morekey)"), /* @__PURE__ */ ui_default.quickh("li", null, "If you're not using matchrules, then ", /* @__PURE__ */ ui_default.quickh("code", null, "keyboardPress"), " is the background for the box, ", /* @__PURE__ */ ui_default.quickh("code", null, "onKeyboardContainer"), " are the unfocused keys, and ", /* @__PURE__ */ ui_default.quickh("code", null, "primary/onPrimary"), " is the focused key.")));
  }
  var AboutWindow = {
    name: "About",
    contents: aboutWindowContents
  };
  var AboutWindow_default = AboutWindow;
  globalThis.AboutWindow = AboutWindow;

  // src/windows/NewProjectWindow.jsx
  function newProjectWindowContents() {
    return /* @__PURE__ */ ui_default.quickh("div", null, /* @__PURE__ */ ui_default.quickh("h2", null, "Recent projects"), /* @__PURE__ */ ui_default.quickh("div", { id: "recentProjects", oncreate: (el) => {
      Persistence.getRecent().then((recent) => {
        el.replaceChildren(...recent.map(
          (p) => /* @__PURE__ */ ui_default.quickh("button", { onclick: () => {
            Persistence.load(p.uid);
            ui_default.closeWindow(NewProjectWindow);
          } }, p.name)
        ));
      });
    } }), /* @__PURE__ */ ui_default.quickh("h2", null, "New project"), /* @__PURE__ */ ui_default.quickh("button", { onclick: () => {
      state_default.newProject({});
      ui_default.closeWindow(NewProjectWindow);
    } }, "Blank project"));
  }
  var NewProjectWindow = {
    name: "New Project",
    contents: newProjectWindowContents
  };
  var NewProjectWindow_default = NewProjectWindow;

  // src/windows/WindowWrapper.jsx
  var windows = {};
  var persistedWindows = {};
  var z = 0;
  function WindowWrapper(w) {
    const contents2 = (w.persist === true ? persistedWindows[w.name] : null) ?? w.contents();
    if (w.persist === true) persistedWindows[w.name] = contents2;
    const position = 100 + 100 * Object.keys(windows).length;
    return /* @__PURE__ */ ui_default.quickh(
      "div",
      {
        class: "win",
        style: `z-index: ${++z};`,
        oncreate: (el) => {
          windows[w.name] = el;
          el.style.left = `${position}px`;
          el.style.top = `${position}px`;
        }
      },
      /* @__PURE__ */ ui_default.quickh("div", { class: "bar", onmousedown: (e) => {
        const el = windows[w.name];
        el.style.zIndex = ++z;
        const ox = e.clientX - el.offsetLeft, oy = e.clientY - el.offsetTop;
        const move = (e2) => {
          el.style.left = e2.clientX - ox + "px";
          el.style.top = e2.clientY - oy + "px";
        };
        const up = () => {
          removeEventListener("mousemove", move);
          removeEventListener("mouseup", up);
        };
        addEventListener("mousemove", move);
        addEventListener("mouseup", up);
        e.preventDefault();
      } }, /* @__PURE__ */ ui_default.quickh("span", { class: "title" }, w.name), /* @__PURE__ */ ui_default.quickh("button", { onclick: () => {
        closeWindow(w);
      } }, "\xD7")),
      /* @__PURE__ */ ui_default.quickh("div", { class: "body" }, contents2)
    );
  }
  var Window = {
    spawn: spawnWindow,
    close: closeWindow
  };
  function spawnWindow(w) {
    console.log("spawn", w, windows);
    if (windows[w.name]) {
      windows[w.name].style.zIndex = ++z;
      return;
    }
    ui_default.id.windowRoot.appendChild(WindowWrapper(w));
  }
  function closeWindow(w) {
    if (!windows[w.name]) return;
    if (w.onClose !== void 0) w.onClose();
    ui_default.id.windowRoot.removeChild(windows[w.name]);
    delete windows[w.name];
  }
  var WindowWrapper_default = Window;

  // src/panels/tools.jsx
  var ToolPanel = {
    build: makeToolPanel,
    EV_TOOL_CHANGE: "toolChange",
    ev: event_default.makeEventBus(),
    activeTool: "pan",
    setTool: (to) => {
      ToolPanel.activeTool = to;
      ToolPanel.ev.emit(ToolPanel.EV_TOOL_CHANGE, to);
      for (const child of ToolPanel.el.children) {
        if (child.name === to) {
          child.classList.add("active");
        } else {
          child.classList.remove("active");
        }
      }
    }
  };
  function toolButton(name, icon) {
    return /* @__PURE__ */ ui_default.quickh("button", { name, title: name, className: ToolPanel.activeTool === name ? "active" : "", onclick: (_e) => ToolPanel.setTool(name) }, ui_default.iconEl(icon));
  }
  function makeToolPanel() {
    return /* @__PURE__ */ ui_default.quickh("div", { className: "tool-panel", oncreate: (el) => {
      ToolPanel.el = el;
    } }, toolButton("pan", "hand"), toolButton("zoom", "magnifying-glass"), toolButton("interact", "arrow-pointer"), toolButton("crop", "crop-simple"), toolButton("inspect", "eyedropper"));
  }
  var tools_default = ToolPanel;

  // src/panels/tabs.jsx
  var TabbedPanels = {};
  function makeTabbedPanel(name, tabs) {
    let currentTab = 0;
    let tabButtons = {};
    let tabContents = {};
    let updateState = () => {
      Object.values(tabButtons).forEach((v) => v.classList.remove("active"));
      Object.values(tabContents).forEach((v) => v.style.display = "none");
      tabButtons[currentTab].classList.add("active");
      tabContents[currentTab].style.display = "block";
    };
    TabbedPanels[name] = {
      setTab: (to) => {
        let tgt = -1;
        for (let i = 0; i < tabs.length; i++) {
          if (tabs[i].name === to) {
            tgt = i;
            break;
          }
        }
        if (tgt === -1) {
          console.error("No such tab exists: " + to);
          return;
        }
        currentTab = tgt;
        updateState();
      }
    };
    return /* @__PURE__ */ ui_default.quickh("div", { className: "tabbed-panel", oncreate: (_el) => updateState() }, /* @__PURE__ */ ui_default.quickh("div", { className: "tab-switcher" }, tabs.map((v, i) => /* @__PURE__ */ ui_default.quickh("button", { oncreate: (el) => tabButtons[i] = el, onclick: (_e) => {
      currentTab = i;
      updateState();
    } }, v.name))), /* @__PURE__ */ ui_default.quickh("div", { className: "content" }, tabs.map((v, i) => /* @__PURE__ */ ui_default.quickh("div", { className: "tab", oncreate: (el) => tabContents[i] = el }, v.content))));
  }

  // core/keyboard/layouts/layouts.js
  var Layouts = {
    "QWERTY": { "density": 440, "width": 1070, "height": 656, "name": "qwerty", "keys": [{ "code": 113, "label": "q", "iconId": "", "hintLabel": "1", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 0, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 0 }, { "code": 119, "label": "w", "iconId": "", "hintLabel": "2", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 107, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 1 }, { "code": 101, "label": "e", "iconId": "", "hintLabel": "3", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 214, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 2 }, { "code": 114, "label": "r", "iconId": "", "hintLabel": "4", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 321, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 3 }, { "code": 116, "label": "t", "iconId": "", "hintLabel": "5", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 428, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 4 }, { "code": 121, "label": "y", "iconId": "", "hintLabel": "6", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 535, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 5 }, { "code": 117, "label": "u", "iconId": "", "hintLabel": "7", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 642, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 6 }, { "code": 105, "label": "i", "iconId": "", "hintLabel": "8", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 749, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 7 }, { "code": 111, "label": "o", "iconId": "", "hintLabel": "9", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 856, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 8 }, { "code": 112, "label": "p", "iconId": "", "hintLabel": "0", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 963, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 9 }, { "code": 97, "label": "a", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 54, "y": 156, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 0 }, { "code": 115, "label": "s", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 161, "y": 156, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 1 }, { "code": 100, "label": "d", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 268, "y": 156, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 2 }, { "code": 102, "label": "f", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 375, "y": 156, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 3 }, { "code": 103, "label": "g", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 482, "y": 156, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 4 }, { "code": 104, "label": "h", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 589, "y": 156, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 5 }, { "code": 106, "label": "j", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 696, "y": 156, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 6 }, { "code": 107, "label": "k", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 803, "y": 156, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 7 }, { "code": 108, "label": "l", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 910, "y": 156, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 8 }, { "code": -1, "label": "", "iconId": "shift_key", "hintLabel": "", "hintIconId": "", "labelFlags": 0, "actionFlags": 10, "width": 150, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 0, "y": 312, "visualStyle": "Functional", "outputText": null, "row": 2, "column": 0 }, { "code": 122, "label": "z", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 161, "y": 312, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 1 }, { "code": 120, "label": "x", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 268, "y": 312, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 2 }, { "code": 99, "label": "c", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 375, "y": 312, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 3 }, { "code": 118, "label": "v", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 482, "y": 312, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 4 }, { "code": 98, "label": "b", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 589, "y": 312, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 5 }, { "code": 110, "label": "n", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 696, "y": 312, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 6 }, { "code": 109, "label": "m", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 803, "y": 312, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 7 }, { "code": -5, "label": "", "iconId": "delete_key", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 3, "width": 150, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 910, "y": 312, "visualStyle": "Functional", "outputText": null, "row": 2, "column": 8 }, { "code": -3, "label": "?123", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 2, "width": 150, "height": 138, "horizontalGap": 11, "verticalGap": 22, "x": 0, "y": 469, "visualStyle": "Functional", "outputText": null, "row": 3, "column": 0 }, { "code": 44, "label": ",", "iconId": "", "hintLabel": "", "hintIconId": "action_settings", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 138, "horizontalGap": 11, "verticalGap": 22, "x": 161, "y": 469, "visualStyle": "Functional", "outputText": null, "row": 3, "column": 1 }, { "code": -1050, "label": "", "iconId": "action_emoji", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 10, "width": 96, "height": 138, "horizontalGap": 11, "verticalGap": 22, "x": 268, "y": 469, "visualStyle": "Functional", "outputText": null, "row": 3, "column": 2 }, { "code": 32, "label": "", "iconId": "space_key", "hintLabel": "", "hintIconId": null, "labelFlags": 16384, "actionFlags": 10, "width": 417, "height": 138, "horizontalGap": 11, "verticalGap": 22, "x": 375, "y": 469, "visualStyle": "Spacebar", "outputText": null, "row": 3, "column": 3 }, { "code": 46, "label": ".", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 138, "horizontalGap": 11, "verticalGap": 22, "x": 803, "y": 469, "visualStyle": "Functional", "outputText": null, "row": 3, "column": 4 }, { "code": 10, "label": "", "iconId": "enter_key", "hintLabel": " ", "hintIconId": "", "labelFlags": 0, "actionFlags": 10, "width": 150, "height": 138, "horizontalGap": 11, "verticalGap": 22, "x": 910, "y": 469, "visualStyle": "Action", "outputText": null, "row": 3, "column": 5 }], "screenWidth": 1080, "screenHeight": 2072 },
    "Landscape QWERTY Split": { "density": 440, "width": 2028, "height": 433, "name": "qwerty", "keys": [{ "code": 113, "label": "q", "iconId": "", "hintLabel": "1", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 126, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 0, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 0 }, { "code": 119, "label": "w", "iconId": "", "hintLabel": "2", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 126, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 137, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 1 }, { "code": 101, "label": "e", "iconId": "", "hintLabel": "3", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 126, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 273, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 2 }, { "code": 114, "label": "r", "iconId": "", "hintLabel": "4", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 126, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 410, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 3 }, { "code": 116, "label": "t", "iconId": "", "hintLabel": "5", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 126, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 547, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 4 }, { "code": 121, "label": "y", "iconId": "", "hintLabel": "6", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 126, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 1344, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 0 }, { "code": 117, "label": "u", "iconId": "", "hintLabel": "7", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 126, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 1481, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 1 }, { "code": 105, "label": "i", "iconId": "", "hintLabel": "8", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 126, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 1618, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 2 }, { "code": 111, "label": "o", "iconId": "", "hintLabel": "9", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 126, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 1755, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 3 }, { "code": 112, "label": "p", "iconId": "", "hintLabel": "0", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 126, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 1891, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 4 }, { "code": 97, "label": "a", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 113, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 62, "y": 106, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 0 }, { "code": 115, "label": "s", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 113, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 186, "y": 106, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 1 }, { "code": 100, "label": "d", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 113, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 311, "y": 106, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 2 }, { "code": 102, "label": "f", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 113, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 435, "y": 106, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 3 }, { "code": 103, "label": "g", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 113, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 559, "y": 106, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 4 }, { "code": 103, "label": "g", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 113, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 1344, "y": 106, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 0 }, { "code": 104, "label": "h", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 113, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 1469, "y": 106, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 1 }, { "code": 106, "label": "j", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 113, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 1593, "y": 106, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 2 }, { "code": 107, "label": "k", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 113, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 1717, "y": 106, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 3 }, { "code": 108, "label": "l", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 113, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 1842, "y": 106, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 4 }, { "code": -1, "label": "", "iconId": "shift_key", "hintLabel": "", "hintIconId": "", "labelFlags": 0, "actionFlags": 10, "width": 175, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 0, "y": 213, "visualStyle": "Functional", "outputText": null, "row": 2, "column": 0 }, { "code": 122, "label": "z", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 113, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 186, "y": 213, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 1 }, { "code": 120, "label": "x", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 113, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 311, "y": 213, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 2 }, { "code": 99, "label": "c", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 113, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 435, "y": 213, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 3 }, { "code": 118, "label": "v", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 113, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 559, "y": 213, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 4 }, { "code": 118, "label": "v", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 113, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 1344, "y": 213, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 0 }, { "code": 98, "label": "b", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 113, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 1469, "y": 213, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 1 }, { "code": 110, "label": "n", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 113, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 1593, "y": 213, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 2 }, { "code": 109, "label": "m", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 113, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 1717, "y": 213, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 3 }, { "code": -5, "label": "", "iconId": "delete_key", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 3, "width": 175, "height": 84, "horizontalGap": 11, "verticalGap": 22, "x": 1842, "y": 213, "visualStyle": "Functional", "outputText": null, "row": 2, "column": 4 }, { "code": -3, "label": "?123", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 2, "width": 175, "height": 86, "horizontalGap": 11, "verticalGap": 22, "x": 0, "y": 320, "visualStyle": "Functional", "outputText": null, "row": 3, "column": 0 }, { "code": 44, "label": ",", "iconId": "", "hintLabel": "", "hintIconId": "action_settings", "labelFlags": 16384, "actionFlags": 8, "width": 113, "height": 86, "horizontalGap": 11, "verticalGap": 22, "x": 186, "y": 320, "visualStyle": "Functional", "outputText": null, "row": 3, "column": 1 }, { "code": -1050, "label": "", "iconId": "action_emoji", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 10, "width": 113, "height": 86, "horizontalGap": 11, "verticalGap": 22, "x": 311, "y": 320, "visualStyle": "Functional", "outputText": null, "row": 3, "column": 2 }, { "code": 32, "label": "", "iconId": "space_key", "hintLabel": "", "hintIconId": null, "labelFlags": 16384, "actionFlags": 10, "width": 1271, "height": 86, "horizontalGap": 11, "verticalGap": 22, "x": 435, "y": 320, "visualStyle": "Spacebar", "outputText": null, "row": 3, "column": 3 }, { "code": 46, "label": ".", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 113, "height": 86, "horizontalGap": 11, "verticalGap": 22, "x": 1717, "y": 320, "visualStyle": "Functional", "outputText": null, "row": 3, "column": 4 }, { "code": 10, "label": "", "iconId": "enter_key", "hintLabel": " ", "hintIconId": "", "labelFlags": 0, "actionFlags": 10, "width": 175, "height": 86, "horizontalGap": 11, "verticalGap": 22, "x": 1842, "y": 320, "visualStyle": "Action", "outputText": null, "row": 3, "column": 5 }], "screenWidth": 2072, "screenHeight": 1080 },
    "Japanese 12-Key": { "density": 440, "width": 1070, "height": 656, "name": "flick", "keys": [{ "code": -1045, "label": "", "iconId": "action_undo", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 2, "width": 203, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 0, "y": 0, "visualStyle": "Functional", "outputText": null, "row": 0, "column": 0 }, { "code": 49, "label": "\u3042", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 0, "width": 203, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 214, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 1 }, { "code": 50, "label": "\u304B", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 0, "width": 203, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 428, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 2 }, { "code": 51, "label": "\u3055", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 0, "width": 203, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 642, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 3 }, { "code": -5, "label": "", "iconId": "delete_key", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 3, "width": 203, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 856, "y": 0, "visualStyle": "Functional", "outputText": null, "row": 0, "column": 4 }, { "code": -1030, "label": "", "iconId": "action_left", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 3, "width": 203, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 0, "y": 157, "visualStyle": "Functional", "outputText": null, "row": 1, "column": 0 }, { "code": 52, "label": "\u305F", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 0, "width": 203, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 214, "y": 157, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 1 }, { "code": 53, "label": "\u306A", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 0, "width": 203, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 428, "y": 157, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 2 }, { "code": 54, "label": "\u306F", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 0, "width": 203, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 642, "y": 157, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 3 }, { "code": -1029, "label": "", "iconId": "action_right", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 3, "width": 203, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 856, "y": 157, "visualStyle": "Functional", "outputText": null, "row": 1, "column": 4 }, { "code": -1050, "label": "", "iconId": "action_emoji", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 2, "width": 203, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 0, "y": 314, "visualStyle": "Functional", "outputText": null, "row": 2, "column": 0 }, { "code": 55, "label": "\u307E", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 0, "width": 203, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 214, "y": 314, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 1 }, { "code": 56, "label": "\u3084", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 0, "width": 203, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 428, "y": 314, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 2 }, { "code": 57, "label": "\u3089", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 0, "width": 203, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 642, "y": 314, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 3 }, { "code": 32, "label": "", "iconId": "space_key_for_number_layout", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 10, "width": 203, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 856, "y": 314, "visualStyle": "Functional", "outputText": null, "row": 2, "column": 4 }, { "code": -20, "label": "ABC", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 2, "width": 203, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 0, "y": 471, "visualStyle": "Functional", "outputText": null, "row": 3, "column": 0 }, { "code": -1041, "label": "", "iconId": "action_switch_language", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 10, "width": 203, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 214, "y": 471, "visualStyle": "Normal", "outputText": null, "row": 3, "column": 1 }, { "code": 48, "label": "\u308F", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 0, "width": 203, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 428, "y": 471, "visualStyle": "Normal", "outputText": null, "row": 3, "column": 2 }, { "code": 35, "label": "\u3001", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 0, "width": 203, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 642, "y": 471, "visualStyle": "Normal", "outputText": null, "row": 3, "column": 3 }, { "code": 10, "label": "", "iconId": "enter_key", "hintLabel": " ", "hintIconId": "", "labelFlags": 0, "actionFlags": 10, "width": 203, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 856, "y": 471, "visualStyle": "Action", "outputText": null, "row": 3, "column": 4 }], "screenWidth": 1080, "screenHeight": 2072 },
    "Symbols": { "density": 440, "width": 1070, "height": 656, "name": "qwerty", "keys": [{ "code": 49, "label": "1", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 0, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 0 }, { "code": 50, "label": "2", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 107, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 1 }, { "code": 51, "label": "3", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 214, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 2 }, { "code": 52, "label": "4", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 321, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 3 }, { "code": 53, "label": "5", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 428, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 4 }, { "code": 54, "label": "6", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 535, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 5 }, { "code": 55, "label": "7", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 642, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 6 }, { "code": 56, "label": "8", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 749, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 7 }, { "code": 57, "label": "9", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 856, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 8 }, { "code": 48, "label": "0", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 963, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 9 }, { "code": 64, "label": "@", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 16384, "actionFlags": 0, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 0, "y": 156, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 0 }, { "code": 35, "label": "#", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 107, "y": 156, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 1 }, { "code": 36, "label": "$", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 214, "y": 156, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 2 }, { "code": 95, "label": "_", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 16384, "actionFlags": 0, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 321, "y": 156, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 3 }, { "code": 37, "label": "%", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 428, "y": 156, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 4 }, { "code": 38, "label": "&", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 16384, "actionFlags": 0, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 535, "y": 156, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 5 }, { "code": 45, "label": "-", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 642, "y": 156, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 6 }, { "code": 43, "label": "+", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 749, "y": 156, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 7 }, { "code": 40, "label": "(", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 856, "y": 156, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 8 }, { "code": 41, "label": ")", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 963, "y": 156, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 9 }, { "code": -1, "label": "= \\ <", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 2, "width": 150, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 0, "y": 312, "visualStyle": "Functional", "outputText": null, "row": 2, "column": 0 }, { "code": 42, "label": "*", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 161, "y": 312, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 1 }, { "code": 34, "label": '"', "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 268, "y": 312, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 2 }, { "code": 39, "label": "'", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 375, "y": 312, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 3 }, { "code": 58, "label": ":", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 16384, "actionFlags": 0, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 482, "y": 312, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 4 }, { "code": 59, "label": ";", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 16384, "actionFlags": 0, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 589, "y": 312, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 5 }, { "code": 33, "label": "!", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 696, "y": 312, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 6 }, { "code": 63, "label": "?", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 803, "y": 312, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 7 }, { "code": -5, "label": "", "iconId": "delete_key", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 3, "width": 150, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 910, "y": 312, "visualStyle": "Functional", "outputText": null, "row": 2, "column": 8 }, { "code": -3, "label": "ABC", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 2, "width": 150, "height": 138, "horizontalGap": 11, "verticalGap": 22, "x": 0, "y": 469, "visualStyle": "Functional", "outputText": null, "row": 3, "column": 0 }, { "code": 44, "label": ",", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 16384, "actionFlags": 0, "width": 96, "height": 138, "horizontalGap": 11, "verticalGap": 22, "x": 161, "y": 469, "visualStyle": "Functional", "outputText": null, "row": 3, "column": 1 }, { "code": -15, "label": "", "iconId": "numpad", "hintLabel": "", "hintIconId": null, "labelFlags": 16384, "actionFlags": 2, "width": 96, "height": 138, "horizontalGap": 11, "verticalGap": 22, "x": 268, "y": 469, "visualStyle": "Functional", "outputText": null, "row": 3, "column": 2 }, { "code": 32, "label": "", "iconId": "space_key", "hintLabel": "", "hintIconId": null, "labelFlags": 16384, "actionFlags": 10, "width": 310, "height": 138, "horizontalGap": 11, "verticalGap": 22, "x": 375, "y": 469, "visualStyle": "Spacebar", "outputText": null, "row": 3, "column": 3 }, { "code": 47, "label": "/", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 16384, "actionFlags": 0, "width": 96, "height": 138, "horizontalGap": 11, "verticalGap": 22, "x": 696, "y": 469, "visualStyle": "Functional", "outputText": null, "row": 3, "column": 4 }, { "code": 46, "label": ".", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 16384, "actionFlags": 8, "width": 96, "height": 138, "horizontalGap": 11, "verticalGap": 22, "x": 803, "y": 469, "visualStyle": "Functional", "outputText": null, "row": 3, "column": 5 }, { "code": 10, "label": "", "iconId": "enter_key", "hintLabel": " ", "hintIconId": "", "labelFlags": 0, "actionFlags": 10, "width": 150, "height": 138, "horizontalGap": 11, "verticalGap": 22, "x": 910, "y": 469, "visualStyle": "Action", "outputText": null, "row": 3, "column": 6 }], "screenWidth": 1080, "screenHeight": 2072 },
    "Numpad": { "density": 440, "width": 1070, "height": 656, "name": "qwerty", "keys": [{ "code": 43, "label": "+", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 0, "actionFlags": 10, "width": 150, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 0, "y": 0, "visualStyle": "Functional", "outputText": null, "row": 0, "column": 0 }, { "code": 49, "label": "1", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 0, "actionFlags": 10, "width": 239, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 161, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 1 }, { "code": 50, "label": "2", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 0, "actionFlags": 10, "width": 239, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 410, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 2 }, { "code": 51, "label": "3", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 0, "actionFlags": 10, "width": 239, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 660, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 3 }, { "code": 37, "label": "%", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 2, "width": 150, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 910, "y": 0, "visualStyle": "Functional", "outputText": null, "row": 0, "column": 4 }, { "code": 45, "label": "-", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 0, "actionFlags": 10, "width": 150, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 0, "y": 156, "visualStyle": "Functional", "outputText": null, "row": 1, "column": 0 }, { "code": 52, "label": "4", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 0, "actionFlags": 10, "width": 239, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 161, "y": 156, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 1 }, { "code": 53, "label": "5", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 0, "actionFlags": 10, "width": 239, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 410, "y": 156, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 2 }, { "code": 54, "label": "6", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 0, "actionFlags": 10, "width": 239, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 660, "y": 156, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 3 }, { "code": 32, "label": "", "iconId": "space_key_for_number_layout", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 10, "width": 150, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 910, "y": 156, "visualStyle": "Functional", "outputText": null, "row": 1, "column": 4 }, { "code": 42, "label": "*", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 0, "actionFlags": 10, "width": 150, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 0, "y": 312, "visualStyle": "Functional", "outputText": null, "row": 2, "column": 0 }, { "code": 55, "label": "7", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 0, "actionFlags": 10, "width": 239, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 161, "y": 312, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 1 }, { "code": 56, "label": "8", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 0, "actionFlags": 10, "width": 239, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 410, "y": 312, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 2 }, { "code": 57, "label": "9", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 0, "actionFlags": 10, "width": 239, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 660, "y": 312, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 3 }, { "code": -5, "label": "", "iconId": "delete_key", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 2, "width": 150, "height": 134, "horizontalGap": 11, "verticalGap": 22, "x": 910, "y": 312, "visualStyle": "Functional", "outputText": null, "row": 2, "column": 4 }, { "code": -3, "label": "ABC", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 2, "width": 150, "height": 138, "horizontalGap": 11, "verticalGap": 22, "x": 0, "y": 469, "visualStyle": "Functional", "outputText": null, "row": 3, "column": 0 }, { "code": 44, "label": ",", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 2, "width": 96, "height": 138, "horizontalGap": 11, "verticalGap": 22, "x": 161, "y": 469, "visualStyle": "Functional", "outputText": null, "row": 3, "column": 1 }, { "code": -15, "label": "!?#", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 2, "width": 132, "height": 138, "horizontalGap": 11, "verticalGap": 22, "x": 268, "y": 469, "visualStyle": "Functional", "outputText": null, "row": 3, "column": 2 }, { "code": 48, "label": "0", "iconId": "", "hintLabel": "", "hintIconId": "", "labelFlags": 0, "actionFlags": 10, "width": 239, "height": 138, "horizontalGap": 11, "verticalGap": 22, "x": 410, "y": 469, "visualStyle": "Normal", "outputText": null, "row": 3, "column": 3 }, { "code": 61, "label": "=", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 2, "width": 132, "height": 138, "horizontalGap": 11, "verticalGap": 22, "x": 660, "y": 469, "visualStyle": "Functional", "outputText": null, "row": 3, "column": 4 }, { "code": 46, "label": ".", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 2, "width": 96, "height": 138, "horizontalGap": 11, "verticalGap": 22, "x": 803, "y": 469, "visualStyle": "Functional", "outputText": null, "row": 3, "column": 5 }, { "code": 10, "label": "", "iconId": "enter_key", "hintLabel": " ", "hintIconId": "", "labelFlags": 0, "actionFlags": 10, "width": 150, "height": 138, "horizontalGap": 11, "verticalGap": 22, "x": 910, "y": 469, "visualStyle": "Action", "outputText": null, "row": 3, "column": 6 }], "screenWidth": 1080, "screenHeight": 2072 },
    "Phone": { "density": 440, "width": 1070, "height": 656, "name": "phone", "keys": [{ "code": 49, "label": "1", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 2056, "actionFlags": 2, "width": 257, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 0, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 0 }, { "code": 50, "label": "2", "iconId": "", "hintLabel": "ABC", "hintIconId": "", "labelFlags": 2056, "actionFlags": 2, "width": 257, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 268, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 1 }, { "code": 51, "label": "3", "iconId": "", "hintLabel": "DEF", "hintIconId": "", "labelFlags": 2056, "actionFlags": 2, "width": 257, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 535, "y": 0, "visualStyle": "Normal", "outputText": null, "row": 0, "column": 2 }, { "code": 45, "label": "-", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 2, "width": 257, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 803, "y": 0, "visualStyle": "Functional", "outputText": null, "row": 0, "column": 3 }, { "code": 52, "label": "4", "iconId": "", "hintLabel": "GHI", "hintIconId": "", "labelFlags": 2056, "actionFlags": 2, "width": 257, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 0, "y": 157, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 0 }, { "code": 53, "label": "5", "iconId": "", "hintLabel": "JKL", "hintIconId": "", "labelFlags": 2056, "actionFlags": 2, "width": 257, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 268, "y": 157, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 1 }, { "code": 54, "label": "6", "iconId": "", "hintLabel": "MNO", "hintIconId": "", "labelFlags": 2056, "actionFlags": 2, "width": 257, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 535, "y": 157, "visualStyle": "Normal", "outputText": null, "row": 1, "column": 2 }, { "code": 32, "label": "", "iconId": "space_key_for_number_layout", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 10, "width": 257, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 803, "y": 157, "visualStyle": "Functional", "outputText": null, "row": 1, "column": 3 }, { "code": 55, "label": "7", "iconId": "", "hintLabel": "PQRS", "hintIconId": "", "labelFlags": 2056, "actionFlags": 2, "width": 257, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 0, "y": 314, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 0 }, { "code": 56, "label": "8", "iconId": "", "hintLabel": "TUV", "hintIconId": "", "labelFlags": 2056, "actionFlags": 2, "width": 257, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 268, "y": 314, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 1 }, { "code": 57, "label": "9", "iconId": "", "hintLabel": "WXYZ", "hintIconId": "", "labelFlags": 2056, "actionFlags": 2, "width": 257, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 535, "y": 314, "visualStyle": "Normal", "outputText": null, "row": 2, "column": 2 }, { "code": -5, "label": "", "iconId": "delete_key", "hintLabel": "", "hintIconId": null, "labelFlags": 0, "actionFlags": 2, "width": 257, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 803, "y": 314, "visualStyle": "Functional", "outputText": null, "row": 2, "column": 3 }, { "code": -1, "label": "\uFF0A\uFF03", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 2056, "actionFlags": 2, "width": 257, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 0, "y": 471, "visualStyle": "Normal", "outputText": null, "row": 3, "column": 0 }, { "code": 48, "label": "0", "iconId": "", "hintLabel": "+", "hintIconId": "", "labelFlags": 2056, "actionFlags": 10, "width": 257, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 268, "y": 471, "visualStyle": "Normal", "outputText": null, "row": 3, "column": 1 }, { "code": 46, "label": ".", "iconId": "", "hintLabel": "", "hintIconId": null, "labelFlags": 2056, "actionFlags": 2, "width": 257, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 535, "y": 471, "visualStyle": "Normal", "outputText": null, "row": 3, "column": 2 }, { "code": 10, "label": "", "iconId": "enter_key", "hintLabel": " ", "hintIconId": "", "labelFlags": 0, "actionFlags": 10, "width": 257, "height": 135, "horizontalGap": 11, "verticalGap": 22, "x": 803, "y": 471, "visualStyle": "Action", "outputText": null, "row": 3, "column": 3 }], "screenWidth": 1080, "screenHeight": 2072 }
    //"Landscape QWERTY Normal": {"density":440,"width":2028,"height":433,"name":"qwerty","keys":[{"code":113,"label":"q","iconId":"","hintLabel":"1","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":192,"height":84,"horizontalGap":11,"verticalGap":22,"x":0,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":0},{"code":119,"label":"w","iconId":"","hintLabel":"2","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":192,"height":84,"horizontalGap":11,"verticalGap":22,"x":203,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":1},{"code":101,"label":"e","iconId":"","hintLabel":"3","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":192,"height":84,"horizontalGap":11,"verticalGap":22,"x":406,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":2},{"code":114,"label":"r","iconId":"","hintLabel":"4","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":192,"height":84,"horizontalGap":11,"verticalGap":22,"x":608,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":3},{"code":116,"label":"t","iconId":"","hintLabel":"5","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":192,"height":84,"horizontalGap":11,"verticalGap":22,"x":811,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":4},{"code":121,"label":"y","iconId":"","hintLabel":"6","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":192,"height":84,"horizontalGap":11,"verticalGap":22,"x":1014,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":5},{"code":117,"label":"u","iconId":"","hintLabel":"7","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":192,"height":84,"horizontalGap":11,"verticalGap":22,"x":1217,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":6},{"code":105,"label":"i","iconId":"","hintLabel":"8","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":192,"height":84,"horizontalGap":11,"verticalGap":22,"x":1420,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":7},{"code":111,"label":"o","iconId":"","hintLabel":"9","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":192,"height":84,"horizontalGap":11,"verticalGap":22,"x":1622,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":8},{"code":112,"label":"p","iconId":"","hintLabel":"0","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":192,"height":84,"horizontalGap":11,"verticalGap":22,"x":1825,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":9},{"code":97,"label":"a","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":192,"height":84,"horizontalGap":11,"verticalGap":22,"x":101,"y":106,"visualStyle":"Normal","outputText":null,"row":1,"column":0},{"code":115,"label":"s","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":192,"height":84,"horizontalGap":11,"verticalGap":22,"x":304,"y":106,"visualStyle":"Normal","outputText":null,"row":1,"column":1},{"code":100,"label":"d","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":192,"height":84,"horizontalGap":11,"verticalGap":22,"x":507,"y":106,"visualStyle":"Normal","outputText":null,"row":1,"column":2},{"code":102,"label":"f","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":192,"height":84,"horizontalGap":11,"verticalGap":22,"x":710,"y":106,"visualStyle":"Normal","outputText":null,"row":1,"column":3},{"code":103,"label":"g","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":192,"height":84,"horizontalGap":11,"verticalGap":22,"x":913,"y":106,"visualStyle":"Normal","outputText":null,"row":1,"column":4},{"code":104,"label":"h","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":192,"height":84,"horizontalGap":11,"verticalGap":22,"x":1115,"y":106,"visualStyle":"Normal","outputText":null,"row":1,"column":5},{"code":106,"label":"j","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":192,"height":84,"horizontalGap":11,"verticalGap":22,"x":1318,"y":106,"visualStyle":"Normal","outputText":null,"row":1,"column":6},{"code":107,"label":"k","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":192,"height":84,"horizontalGap":11,"verticalGap":22,"x":1521,"y":106,"visualStyle":"Normal","outputText":null,"row":1,"column":7},{"code":108,"label":"l","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":192,"height":84,"horizontalGap":11,"verticalGap":22,"x":1724,"y":106,"visualStyle":"Normal","outputText":null,"row":1,"column":8},{"code":-1,"label":"","iconId":"shift_key","hintLabel":"","hintIconId":"","labelFlags":0,"actionFlags":10,"width":293,"height":84,"horizontalGap":11,"verticalGap":22,"x":0,"y":213,"visualStyle":"Functional","outputText":null,"row":2,"column":0},{"code":122,"label":"z","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":192,"height":84,"horizontalGap":11,"verticalGap":22,"x":304,"y":213,"visualStyle":"Normal","outputText":null,"row":2,"column":1},{"code":120,"label":"x","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":192,"height":84,"horizontalGap":11,"verticalGap":22,"x":507,"y":213,"visualStyle":"Normal","outputText":null,"row":2,"column":2},{"code":99,"label":"c","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":192,"height":84,"horizontalGap":11,"verticalGap":22,"x":710,"y":213,"visualStyle":"Normal","outputText":null,"row":2,"column":3},{"code":118,"label":"v","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":192,"height":84,"horizontalGap":11,"verticalGap":22,"x":913,"y":213,"visualStyle":"Normal","outputText":null,"row":2,"column":4},{"code":98,"label":"b","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":192,"height":84,"horizontalGap":11,"verticalGap":22,"x":1115,"y":213,"visualStyle":"Normal","outputText":null,"row":2,"column":5},{"code":110,"label":"n","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":192,"height":84,"horizontalGap":11,"verticalGap":22,"x":1318,"y":213,"visualStyle":"Normal","outputText":null,"row":2,"column":6},{"code":109,"label":"m","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":192,"height":84,"horizontalGap":11,"verticalGap":22,"x":1521,"y":213,"visualStyle":"Normal","outputText":null,"row":2,"column":7},{"code":-5,"label":"","iconId":"delete_key","hintLabel":"","hintIconId":null,"labelFlags":0,"actionFlags":3,"width":293,"height":84,"horizontalGap":11,"verticalGap":22,"x":1724,"y":213,"visualStyle":"Functional","outputText":null,"row":2,"column":8},{"code":-3,"label":"?123","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":0,"actionFlags":2,"width":293,"height":86,"horizontalGap":11,"verticalGap":22,"x":0,"y":320,"visualStyle":"Functional","outputText":null,"row":3,"column":0},{"code":44,"label":",","iconId":"","hintLabel":"","hintIconId":"action_settings","labelFlags":16384,"actionFlags":8,"width":192,"height":86,"horizontalGap":11,"verticalGap":22,"x":304,"y":320,"visualStyle":"Functional","outputText":null,"row":3,"column":1},{"code":-1050,"label":"","iconId":"action_emoji","hintLabel":"","hintIconId":null,"labelFlags":0,"actionFlags":10,"width":192,"height":86,"horizontalGap":11,"verticalGap":22,"x":507,"y":320,"visualStyle":"Functional","outputText":null,"row":3,"column":2},{"code":32,"label":"","iconId":"space_key","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":10,"width":800,"height":86,"horizontalGap":11,"verticalGap":22,"x":710,"y":320,"visualStyle":"Spacebar","outputText":null,"row":3,"column":3},{"code":46,"label":".","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":192,"height":86,"horizontalGap":11,"verticalGap":22,"x":1521,"y":320,"visualStyle":"Functional","outputText":null,"row":3,"column":4},{"code":10,"label":"","iconId":"enter_key","hintLabel":" ","hintIconId":"","labelFlags":0,"actionFlags":10,"width":293,"height":86,"horizontalGap":11,"verticalGap":22,"x":1724,"y":320,"visualStyle":"Action","outputText":null,"row":3,"column":5}],"screenWidth":2072,"screenHeight":1080},
    //"Landscape Numpad": {"density":440,"width":2028,"height":433,"name":"qwerty","keys":[{"code":43,"label":"+","iconId":"","hintLabel":"","hintIconId":"","labelFlags":0,"actionFlags":10,"width":293,"height":84,"horizontalGap":11,"verticalGap":22,"x":0,"y":0,"visualStyle":"Functional","outputText":null,"row":0,"column":0},{"code":49,"label":"1","iconId":"","hintLabel":"","hintIconId":"","labelFlags":0,"actionFlags":10,"width":462,"height":84,"horizontalGap":11,"verticalGap":22,"x":304,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":1},{"code":50,"label":"2","iconId":"","hintLabel":"","hintIconId":"","labelFlags":0,"actionFlags":10,"width":462,"height":84,"horizontalGap":11,"verticalGap":22,"x":777,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":2},{"code":51,"label":"3","iconId":"","hintLabel":"","hintIconId":"","labelFlags":0,"actionFlags":10,"width":462,"height":84,"horizontalGap":11,"verticalGap":22,"x":1251,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":3},{"code":37,"label":"%","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":0,"actionFlags":2,"width":293,"height":84,"horizontalGap":11,"verticalGap":22,"x":1724,"y":0,"visualStyle":"Functional","outputText":null,"row":0,"column":4},{"code":45,"label":"-","iconId":"","hintLabel":"","hintIconId":"","labelFlags":0,"actionFlags":10,"width":293,"height":84,"horizontalGap":11,"verticalGap":22,"x":0,"y":106,"visualStyle":"Functional","outputText":null,"row":1,"column":0},{"code":52,"label":"4","iconId":"","hintLabel":"","hintIconId":"","labelFlags":0,"actionFlags":10,"width":462,"height":84,"horizontalGap":11,"verticalGap":22,"x":304,"y":106,"visualStyle":"Normal","outputText":null,"row":1,"column":1},{"code":53,"label":"5","iconId":"","hintLabel":"","hintIconId":"","labelFlags":0,"actionFlags":10,"width":462,"height":84,"horizontalGap":11,"verticalGap":22,"x":777,"y":106,"visualStyle":"Normal","outputText":null,"row":1,"column":2},{"code":54,"label":"6","iconId":"","hintLabel":"","hintIconId":"","labelFlags":0,"actionFlags":10,"width":462,"height":84,"horizontalGap":11,"verticalGap":22,"x":1251,"y":106,"visualStyle":"Normal","outputText":null,"row":1,"column":3},{"code":32,"label":"","iconId":"space_key_for_number_layout","hintLabel":"","hintIconId":null,"labelFlags":0,"actionFlags":10,"width":293,"height":84,"horizontalGap":11,"verticalGap":22,"x":1724,"y":106,"visualStyle":"Functional","outputText":null,"row":1,"column":4},{"code":42,"label":"*","iconId":"","hintLabel":"","hintIconId":"","labelFlags":0,"actionFlags":10,"width":293,"height":84,"horizontalGap":11,"verticalGap":22,"x":0,"y":213,"visualStyle":"Functional","outputText":null,"row":2,"column":0},{"code":55,"label":"7","iconId":"","hintLabel":"","hintIconId":"","labelFlags":0,"actionFlags":10,"width":462,"height":84,"horizontalGap":11,"verticalGap":22,"x":304,"y":213,"visualStyle":"Normal","outputText":null,"row":2,"column":1},{"code":56,"label":"8","iconId":"","hintLabel":"","hintIconId":"","labelFlags":0,"actionFlags":10,"width":462,"height":84,"horizontalGap":11,"verticalGap":22,"x":777,"y":213,"visualStyle":"Normal","outputText":null,"row":2,"column":2},{"code":57,"label":"9","iconId":"","hintLabel":"","hintIconId":"","labelFlags":0,"actionFlags":10,"width":462,"height":84,"horizontalGap":11,"verticalGap":22,"x":1251,"y":213,"visualStyle":"Normal","outputText":null,"row":2,"column":3},{"code":-5,"label":"","iconId":"delete_key","hintLabel":"","hintIconId":null,"labelFlags":0,"actionFlags":2,"width":293,"height":84,"horizontalGap":11,"verticalGap":22,"x":1724,"y":213,"visualStyle":"Functional","outputText":null,"row":2,"column":4},{"code":-3,"label":"ABC","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":0,"actionFlags":2,"width":293,"height":86,"horizontalGap":11,"verticalGap":22,"x":0,"y":320,"visualStyle":"Functional","outputText":null,"row":3,"column":0},{"code":44,"label":",","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":0,"actionFlags":2,"width":192,"height":86,"horizontalGap":11,"verticalGap":22,"x":304,"y":320,"visualStyle":"Functional","outputText":null,"row":3,"column":1},{"code":-15,"label":"!?#","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":0,"actionFlags":2,"width":259,"height":86,"horizontalGap":11,"verticalGap":22,"x":507,"y":320,"visualStyle":"Functional","outputText":null,"row":3,"column":2},{"code":48,"label":"0","iconId":"","hintLabel":"","hintIconId":"","labelFlags":0,"actionFlags":10,"width":462,"height":86,"horizontalGap":11,"verticalGap":22,"x":777,"y":320,"visualStyle":"Normal","outputText":null,"row":3,"column":3},{"code":61,"label":"=","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":0,"actionFlags":2,"width":259,"height":86,"horizontalGap":11,"verticalGap":22,"x":1251,"y":320,"visualStyle":"Functional","outputText":null,"row":3,"column":4},{"code":46,"label":".","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":0,"actionFlags":2,"width":192,"height":86,"horizontalGap":11,"verticalGap":22,"x":1521,"y":320,"visualStyle":"Functional","outputText":null,"row":3,"column":5},{"code":10,"label":"","iconId":"enter_key","hintLabel":" ","hintIconId":"","labelFlags":0,"actionFlags":10,"width":293,"height":86,"horizontalGap":11,"verticalGap":22,"x":1724,"y":320,"visualStyle":"Action","outputText":null,"row":3,"column":6}],"screenWidth":2072,"screenHeight":1080},
    //"Lithuanian": {"density":440,"width":1070,"height":736,"name":"lithuanian_qwerty","keys":[{"code":261,"label":"ą","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":54,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":0},{"code":269,"label":"č","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":161,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":1},{"code":281,"label":"ę","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":268,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":2},{"code":279,"label":"ė","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":375,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":3},{"code":303,"label":"į","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":482,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":4},{"code":353,"label":"š","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":589,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":5},{"code":371,"label":"ų","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":696,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":6},{"code":363,"label":"ū","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":803,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":7},{"code":382,"label":"ž","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":910,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":8},{"code":113,"label":"q","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":0,"y":137,"visualStyle":"Normal","outputText":null,"row":1,"column":0},{"code":119,"label":"w","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":107,"y":137,"visualStyle":"Normal","outputText":null,"row":1,"column":1},{"code":101,"label":"e","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":214,"y":137,"visualStyle":"Normal","outputText":null,"row":1,"column":2},{"code":114,"label":"r","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":321,"y":137,"visualStyle":"Normal","outputText":null,"row":1,"column":3},{"code":116,"label":"t","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":428,"y":137,"visualStyle":"Normal","outputText":null,"row":1,"column":4},{"code":121,"label":"y","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":535,"y":137,"visualStyle":"Normal","outputText":null,"row":1,"column":5},{"code":117,"label":"u","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":642,"y":137,"visualStyle":"Normal","outputText":null,"row":1,"column":6},{"code":105,"label":"i","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":749,"y":137,"visualStyle":"Normal","outputText":null,"row":1,"column":7},{"code":111,"label":"o","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":856,"y":137,"visualStyle":"Normal","outputText":null,"row":1,"column":8},{"code":112,"label":"p","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":963,"y":137,"visualStyle":"Normal","outputText":null,"row":1,"column":9},{"code":97,"label":"a","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":54,"y":274,"visualStyle":"Normal","outputText":null,"row":2,"column":0},{"code":115,"label":"s","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":161,"y":274,"visualStyle":"Normal","outputText":null,"row":2,"column":1},{"code":100,"label":"d","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":268,"y":274,"visualStyle":"Normal","outputText":null,"row":2,"column":2},{"code":102,"label":"f","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":375,"y":274,"visualStyle":"Normal","outputText":null,"row":2,"column":3},{"code":103,"label":"g","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":482,"y":274,"visualStyle":"Normal","outputText":null,"row":2,"column":4},{"code":104,"label":"h","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":589,"y":274,"visualStyle":"Normal","outputText":null,"row":2,"column":5},{"code":106,"label":"j","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":696,"y":274,"visualStyle":"Normal","outputText":null,"row":2,"column":6},{"code":107,"label":"k","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":803,"y":274,"visualStyle":"Normal","outputText":null,"row":2,"column":7},{"code":108,"label":"l","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":910,"y":274,"visualStyle":"Normal","outputText":null,"row":2,"column":8},{"code":-1,"label":"","iconId":"shift_key","hintLabel":"","hintIconId":"","labelFlags":0,"actionFlags":10,"width":150,"height":115,"horizontalGap":11,"verticalGap":22,"x":0,"y":411,"visualStyle":"Functional","outputText":null,"row":3,"column":0},{"code":122,"label":"z","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":161,"y":411,"visualStyle":"Normal","outputText":null,"row":3,"column":1},{"code":120,"label":"x","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":268,"y":411,"visualStyle":"Normal","outputText":null,"row":3,"column":2},{"code":99,"label":"c","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":375,"y":411,"visualStyle":"Normal","outputText":null,"row":3,"column":3},{"code":118,"label":"v","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":482,"y":411,"visualStyle":"Normal","outputText":null,"row":3,"column":4},{"code":98,"label":"b","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":589,"y":411,"visualStyle":"Normal","outputText":null,"row":3,"column":5},{"code":110,"label":"n","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":696,"y":411,"visualStyle":"Normal","outputText":null,"row":3,"column":6},{"code":109,"label":"m","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":803,"y":411,"visualStyle":"Normal","outputText":null,"row":3,"column":7},{"code":-5,"label":"","iconId":"delete_key","hintLabel":"","hintIconId":null,"labelFlags":0,"actionFlags":3,"width":150,"height":115,"horizontalGap":11,"verticalGap":22,"x":910,"y":411,"visualStyle":"Functional","outputText":null,"row":3,"column":8},{"code":-3,"label":"?123","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":0,"actionFlags":2,"width":150,"height":138,"horizontalGap":11,"verticalGap":22,"x":0,"y":549,"visualStyle":"Functional","outputText":null,"row":4,"column":0},{"code":44,"label":",","iconId":"","hintLabel":"","hintIconId":"action_settings","labelFlags":16384,"actionFlags":8,"width":96,"height":138,"horizontalGap":11,"verticalGap":22,"x":161,"y":549,"visualStyle":"Functional","outputText":null,"row":4,"column":1},{"code":-1050,"label":"","iconId":"action_emoji","hintLabel":"","hintIconId":null,"labelFlags":0,"actionFlags":10,"width":96,"height":138,"horizontalGap":11,"verticalGap":22,"x":268,"y":549,"visualStyle":"Functional","outputText":null,"row":4,"column":2},{"code":32,"label":"","iconId":"space_key","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":10,"width":417,"height":138,"horizontalGap":11,"verticalGap":22,"x":375,"y":549,"visualStyle":"Spacebar","outputText":null,"row":4,"column":3},{"code":46,"label":".","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":138,"horizontalGap":11,"verticalGap":22,"x":803,"y":549,"visualStyle":"Functional","outputText":null,"row":4,"column":4},{"code":10,"label":"","iconId":"enter_key","hintLabel":" ","hintIconId":"","labelFlags":0,"actionFlags":10,"width":150,"height":138,"horizontalGap":11,"verticalGap":22,"x":910,"y":549,"visualStyle":"Action","outputText":null,"row":4,"column":5}],"screenWidth":1080,"screenHeight":2072},
    //"Arabic Lulua": {"density":440,"width":1070,"height":656,"name":"lulua","keys":[{"code":1579,"label":"ث","iconId":"","hintLabel":"٣","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":78,"height":134,"horizontalGap":11,"verticalGap":22,"x":0,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":0},{"code":1591,"label":"ط","iconId":"","hintLabel":"٢","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":78,"height":134,"horizontalGap":11,"verticalGap":22,"x":89,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":1},{"code":1601,"label":"ف","iconId":"","hintLabel":"١","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":78,"height":134,"horizontalGap":11,"verticalGap":22,"x":178,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":2},{"code":1577,"label":"ة","iconId":"","hintLabel":"٠","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":78,"height":134,"horizontalGap":11,"verticalGap":22,"x":268,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":3},{"code":1620,"label":"ٔ","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":78,"height":134,"horizontalGap":11,"verticalGap":22,"x":357,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":4},{"code":1602,"label":"ق","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":78,"height":134,"horizontalGap":11,"verticalGap":22,"x":446,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":5},{"code":1583,"label":"د","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":78,"height":134,"horizontalGap":11,"verticalGap":22,"x":535,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":6},{"code":1593,"label":"ع","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":78,"height":134,"horizontalGap":11,"verticalGap":22,"x":624,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":7},{"code":1581,"label":"ح","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":78,"height":134,"horizontalGap":11,"verticalGap":22,"x":713,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":8},{"code":1590,"label":"ض","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":78,"height":134,"horizontalGap":11,"verticalGap":22,"x":803,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":9},{"code":1569,"label":"ء","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":78,"height":134,"horizontalGap":11,"verticalGap":22,"x":892,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":10},{"code":1592,"label":"ظ","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":78,"height":134,"horizontalGap":11,"verticalGap":22,"x":981,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":11},{"code":1576,"label":"ب","iconId":"","hintLabel":"٧","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":86,"height":134,"horizontalGap":11,"verticalGap":22,"x":0,"y":156,"visualStyle":"Normal","outputText":null,"row":1,"column":0},{"code":1605,"label":"م","iconId":"","hintLabel":"٦","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":86,"height":134,"horizontalGap":11,"verticalGap":22,"x":97,"y":156,"visualStyle":"Normal","outputText":null,"row":1,"column":1},{"code":1575,"label":"ا","iconId":"","hintLabel":"٥","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":86,"height":134,"horizontalGap":11,"verticalGap":22,"x":195,"y":156,"visualStyle":"Normal","outputText":null,"row":1,"column":2},{"code":1608,"label":"و","iconId":"","hintLabel":"٤","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":86,"height":134,"horizontalGap":11,"verticalGap":22,"x":292,"y":156,"visualStyle":"Normal","outputText":null,"row":1,"column":3},{"code":1578,"label":"ت","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":86,"height":134,"horizontalGap":11,"verticalGap":22,"x":389,"y":156,"visualStyle":"Normal","outputText":null,"row":1,"column":4},{"code":1585,"label":"ر","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":86,"height":134,"horizontalGap":11,"verticalGap":22,"x":486,"y":156,"visualStyle":"Normal","outputText":null,"row":1,"column":5},{"code":1604,"label":"ل","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":86,"height":134,"horizontalGap":11,"verticalGap":22,"x":584,"y":156,"visualStyle":"Normal","outputText":null,"row":1,"column":6},{"code":1610,"label":"ي","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":86,"height":134,"horizontalGap":11,"verticalGap":22,"x":681,"y":156,"visualStyle":"Normal","outputText":null,"row":1,"column":7},{"code":1606,"label":"ن","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":86,"height":134,"horizontalGap":11,"verticalGap":22,"x":778,"y":156,"visualStyle":"Normal","outputText":null,"row":1,"column":8},{"code":1587,"label":"س","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":86,"height":134,"horizontalGap":11,"verticalGap":22,"x":875,"y":156,"visualStyle":"Normal","outputText":null,"row":1,"column":9},{"code":1589,"label":"ص","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":86,"height":134,"horizontalGap":11,"verticalGap":22,"x":973,"y":156,"visualStyle":"Normal","outputText":null,"row":1,"column":10},{"code":1584,"label":"ذ","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":134,"horizontalGap":11,"verticalGap":22,"x":0,"y":312,"visualStyle":"Normal","outputText":null,"row":2,"column":0},{"code":1609,"label":"ى","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":134,"horizontalGap":11,"verticalGap":22,"x":107,"y":312,"visualStyle":"Normal","outputText":null,"row":2,"column":1},{"code":1580,"label":"ج","iconId":"","hintLabel":"٩","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":134,"horizontalGap":11,"verticalGap":22,"x":214,"y":312,"visualStyle":"Normal","outputText":null,"row":2,"column":2},{"code":1588,"label":"ش","iconId":"","hintLabel":"٨","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":134,"horizontalGap":11,"verticalGap":22,"x":321,"y":312,"visualStyle":"Normal","outputText":null,"row":2,"column":3},{"code":1621,"label":"ٕ","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":134,"horizontalGap":11,"verticalGap":22,"x":428,"y":312,"visualStyle":"Normal","outputText":null,"row":2,"column":4},{"code":1607,"label":"ه","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":96,"height":134,"horizontalGap":11,"verticalGap":22,"x":535,"y":312,"visualStyle":"Normal","outputText":null,"row":2,"column":5},{"code":1586,"label":"ز","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":96,"height":134,"horizontalGap":11,"verticalGap":22,"x":642,"y":312,"visualStyle":"Normal","outputText":null,"row":2,"column":6},{"code":1603,"label":"ك","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":96,"height":134,"horizontalGap":11,"verticalGap":22,"x":749,"y":312,"visualStyle":"Normal","outputText":null,"row":2,"column":7},{"code":1582,"label":"خ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":96,"height":134,"horizontalGap":11,"verticalGap":22,"x":856,"y":312,"visualStyle":"Normal","outputText":null,"row":2,"column":8},{"code":1594,"label":"غ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":96,"height":134,"horizontalGap":11,"verticalGap":22,"x":963,"y":312,"visualStyle":"Normal","outputText":null,"row":2,"column":9},{"code":10,"label":"","iconId":"enter_key","hintLabel":" ","hintIconId":"","labelFlags":0,"actionFlags":10,"width":257,"height":138,"horizontalGap":11,"verticalGap":22,"x":0,"y":469,"visualStyle":"Action","outputText":null,"row":3,"column":0},{"code":32,"label":"","iconId":"space_key","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":10,"width":524,"height":138,"horizontalGap":11,"verticalGap":22,"x":268,"y":469,"visualStyle":"Spacebar","outputText":null,"row":3,"column":1},{"code":-5,"label":"","iconId":"delete_key","hintLabel":"","hintIconId":null,"labelFlags":0,"actionFlags":3,"width":257,"height":138,"horizontalGap":11,"verticalGap":22,"x":803,"y":469,"visualStyle":"Functional","outputText":null,"row":3,"column":2}],"screenWidth":1080,"screenHeight":2072},
    //"Armenian": {"density":440,"width":1070,"height":736,"name":"armenian_phonetic","keys":[{"code":1383,"label":"է","iconId":"","hintLabel":"1","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":0,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":0},{"code":1385,"label":"թ","iconId":"","hintLabel":"2","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":107,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":1},{"code":1411,"label":"փ","iconId":"","hintLabel":"3","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":214,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":2},{"code":1393,"label":"ձ","iconId":"","hintLabel":"4","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":321,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":3},{"code":1403,"label":"ջ","iconId":"","hintLabel":"5","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":428,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":4},{"code":1408,"label":"ր","iconId":"","hintLabel":"6","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":535,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":5},{"code":1401,"label":"չ","iconId":"","hintLabel":"7","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":642,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":6},{"code":1395,"label":"ճ","iconId":"","hintLabel":"8","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":749,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":7},{"code":1386,"label":"ժ","iconId":"","hintLabel":"9","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":856,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":8},{"code":1390,"label":"ծ","iconId":"","hintLabel":"0","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":963,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":9},{"code":1412,"label":"ք","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":0,"y":137,"visualStyle":"Normal","outputText":null,"row":1,"column":0},{"code":1400,"label":"ո","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":107,"y":137,"visualStyle":"Normal","outputText":null,"row":1,"column":1},{"code":1381,"label":"ե","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":214,"y":137,"visualStyle":"Normal","outputText":null,"row":1,"column":2},{"code":1404,"label":"ռ","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":321,"y":137,"visualStyle":"Normal","outputText":null,"row":1,"column":3},{"code":1407,"label":"տ","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":428,"y":137,"visualStyle":"Normal","outputText":null,"row":1,"column":4},{"code":1384,"label":"ը","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":535,"y":137,"visualStyle":"Normal","outputText":null,"row":1,"column":5},{"code":1410,"label":"ւ","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":642,"y":137,"visualStyle":"Normal","outputText":null,"row":1,"column":6},{"code":1387,"label":"ի","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":749,"y":137,"visualStyle":"Normal","outputText":null,"row":1,"column":7},{"code":1413,"label":"օ","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":856,"y":137,"visualStyle":"Normal","outputText":null,"row":1,"column":8},{"code":1402,"label":"պ","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":963,"y":137,"visualStyle":"Normal","outputText":null,"row":1,"column":9},{"code":1377,"label":"ա","iconId":"","hintLabel":"","hintIconId":"action_undo","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":0,"y":274,"visualStyle":"Normal","outputText":null,"row":2,"column":0},{"code":1405,"label":"ս","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":107,"y":274,"visualStyle":"Normal","outputText":null,"row":2,"column":1},{"code":1380,"label":"դ","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":214,"y":274,"visualStyle":"Normal","outputText":null,"row":2,"column":2},{"code":1414,"label":"ֆ","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":321,"y":274,"visualStyle":"Normal","outputText":null,"row":2,"column":3},{"code":1379,"label":"գ","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":428,"y":274,"visualStyle":"Normal","outputText":null,"row":2,"column":4},{"code":1392,"label":"հ","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":535,"y":274,"visualStyle":"Normal","outputText":null,"row":2,"column":5},{"code":1397,"label":"յ","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":642,"y":274,"visualStyle":"Normal","outputText":null,"row":2,"column":6},{"code":1391,"label":"կ","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":749,"y":274,"visualStyle":"Normal","outputText":null,"row":2,"column":7},{"code":1388,"label":"լ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":856,"y":274,"visualStyle":"Normal","outputText":null,"row":2,"column":8},{"code":1389,"label":"խ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":96,"height":115,"horizontalGap":11,"verticalGap":22,"x":963,"y":274,"visualStyle":"Normal","outputText":null,"row":2,"column":9},{"code":-1,"label":"","iconId":"shift_key","hintLabel":"","hintIconId":"","labelFlags":0,"actionFlags":10,"width":123,"height":115,"horizontalGap":11,"verticalGap":22,"x":0,"y":411,"visualStyle":"Functional","outputText":null,"row":3,"column":0},{"code":1382,"label":"զ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":89,"height":115,"horizontalGap":11,"verticalGap":22,"x":134,"y":411,"visualStyle":"Normal","outputText":null,"row":3,"column":1},{"code":1394,"label":"ղ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":89,"height":115,"horizontalGap":11,"verticalGap":22,"x":234,"y":411,"visualStyle":"Normal","outputText":null,"row":3,"column":2},{"code":1409,"label":"ց","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":89,"height":115,"horizontalGap":11,"verticalGap":22,"x":334,"y":411,"visualStyle":"Normal","outputText":null,"row":3,"column":3},{"code":1406,"label":"վ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":89,"height":115,"horizontalGap":11,"verticalGap":22,"x":435,"y":411,"visualStyle":"Normal","outputText":null,"row":3,"column":4},{"code":1378,"label":"բ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":89,"height":115,"horizontalGap":11,"verticalGap":22,"x":535,"y":411,"visualStyle":"Normal","outputText":null,"row":3,"column":5},{"code":1398,"label":"ն","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":89,"height":115,"horizontalGap":11,"verticalGap":22,"x":635,"y":411,"visualStyle":"Normal","outputText":null,"row":3,"column":6},{"code":1396,"label":"մ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":89,"height":115,"horizontalGap":11,"verticalGap":22,"x":736,"y":411,"visualStyle":"Normal","outputText":null,"row":3,"column":7},{"code":1399,"label":"շ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":89,"height":115,"horizontalGap":11,"verticalGap":22,"x":836,"y":411,"visualStyle":"Normal","outputText":null,"row":3,"column":8},{"code":-5,"label":"","iconId":"delete_key","hintLabel":"","hintIconId":null,"labelFlags":0,"actionFlags":3,"width":123,"height":115,"horizontalGap":11,"verticalGap":22,"x":936,"y":411,"visualStyle":"Functional","outputText":null,"row":3,"column":9},{"code":-3,"label":"?123","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":0,"actionFlags":2,"width":150,"height":138,"horizontalGap":11,"verticalGap":22,"x":0,"y":549,"visualStyle":"Functional","outputText":null,"row":4,"column":0},{"code":44,"label":",","iconId":"","hintLabel":"","hintIconId":"action_settings","labelFlags":16384,"actionFlags":8,"width":96,"height":138,"horizontalGap":11,"verticalGap":22,"x":161,"y":549,"visualStyle":"Functional","outputText":null,"row":4,"column":1},{"code":-1050,"label":"","iconId":"action_emoji","hintLabel":"","hintIconId":null,"labelFlags":0,"actionFlags":10,"width":96,"height":138,"horizontalGap":11,"verticalGap":22,"x":268,"y":549,"visualStyle":"Functional","outputText":null,"row":4,"column":2},{"code":32,"label":"","iconId":"space_key","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":10,"width":417,"height":138,"horizontalGap":11,"verticalGap":22,"x":375,"y":549,"visualStyle":"Spacebar","outputText":null,"row":4,"column":3},{"code":1417,"label":"։","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":138,"horizontalGap":11,"verticalGap":22,"x":803,"y":549,"visualStyle":"Functional","outputText":null,"row":4,"column":4},{"code":10,"label":"","iconId":"enter_key","hintLabel":" ","hintIconId":"","labelFlags":0,"actionFlags":10,"width":150,"height":138,"horizontalGap":11,"verticalGap":22,"x":910,"y":549,"visualStyle":"Action","outputText":null,"row":4,"column":5}],"screenWidth":1080,"screenHeight":2072},
    //"English Shavian": {"density":440,"width":1070,"height":816,"name":"shavian","keys":[{"code":66640,"label":"𐑐","iconId":"","hintLabel":"1","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":0,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":0},{"code":66641,"label":"𐑑","iconId":"","hintLabel":"2","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":107,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":1},{"code":66642,"label":"𐑒","iconId":"","hintLabel":"3","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":214,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":2},{"code":66643,"label":"𐑓","iconId":"","hintLabel":"4","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":321,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":3},{"code":66644,"label":"𐑔","iconId":"","hintLabel":"5","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":428,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":4},{"code":66645,"label":"𐑕","iconId":"","hintLabel":"6","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":535,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":5},{"code":66646,"label":"𐑖","iconId":"","hintLabel":"7","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":642,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":6},{"code":66647,"label":"𐑗","iconId":"","hintLabel":"8","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":749,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":7},{"code":66648,"label":"𐑘","iconId":"","hintLabel":"9","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":856,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":8},{"code":66649,"label":"𐑙","iconId":"","hintLabel":"0","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":963,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":9},{"code":66650,"label":"𐑚","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":0,"y":125,"visualStyle":"Normal","outputText":null,"row":1,"column":0},{"code":66651,"label":"𐑛","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":107,"y":125,"visualStyle":"Normal","outputText":null,"row":1,"column":1},{"code":66652,"label":"𐑜","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":214,"y":125,"visualStyle":"Normal","outputText":null,"row":1,"column":2},{"code":66653,"label":"𐑝","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":321,"y":125,"visualStyle":"Normal","outputText":null,"row":1,"column":3},{"code":66654,"label":"𐑞","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":428,"y":125,"visualStyle":"Normal","outputText":null,"row":1,"column":4},{"code":66655,"label":"𐑟","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":535,"y":125,"visualStyle":"Normal","outputText":null,"row":1,"column":5},{"code":66656,"label":"𐑠","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":642,"y":125,"visualStyle":"Normal","outputText":null,"row":1,"column":6},{"code":66657,"label":"𐑡","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":749,"y":125,"visualStyle":"Normal","outputText":null,"row":1,"column":7},{"code":66658,"label":"𐑢","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":856,"y":125,"visualStyle":"Normal","outputText":null,"row":1,"column":8},{"code":66659,"label":"𐑣","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":963,"y":125,"visualStyle":"Normal","outputText":null,"row":1,"column":9},{"code":66660,"label":"𐑤","iconId":"","hintLabel":"","hintIconId":"action_undo","labelFlags":16384,"actionFlags":8,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":0,"y":251,"visualStyle":"Normal","outputText":null,"row":2,"column":0},{"code":66661,"label":"𐑥","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":107,"y":251,"visualStyle":"Normal","outputText":null,"row":2,"column":1},{"code":66662,"label":"𐑦","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":214,"y":251,"visualStyle":"Normal","outputText":null,"row":2,"column":2},{"code":66663,"label":"𐑧","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":321,"y":251,"visualStyle":"Normal","outputText":null,"row":2,"column":3},{"code":66664,"label":"𐑨","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":428,"y":251,"visualStyle":"Normal","outputText":null,"row":2,"column":4},{"code":66665,"label":"𐑩","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":535,"y":251,"visualStyle":"Normal","outputText":null,"row":2,"column":5},{"code":66666,"label":"𐑪","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":642,"y":251,"visualStyle":"Normal","outputText":null,"row":2,"column":6},{"code":66667,"label":"𐑫","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":749,"y":251,"visualStyle":"Normal","outputText":null,"row":2,"column":7},{"code":66668,"label":"𐑬","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":856,"y":251,"visualStyle":"Normal","outputText":null,"row":2,"column":8},{"code":66669,"label":"𐑭","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":963,"y":251,"visualStyle":"Normal","outputText":null,"row":2,"column":9},{"code":66670,"label":"𐑮","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":0,"y":377,"visualStyle":"Normal","outputText":null,"row":3,"column":0},{"code":66671,"label":"𐑯","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":107,"y":377,"visualStyle":"Normal","outputText":null,"row":3,"column":1},{"code":66672,"label":"𐑰","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":214,"y":377,"visualStyle":"Normal","outputText":null,"row":3,"column":2},{"code":66673,"label":"𐑱","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":321,"y":377,"visualStyle":"Normal","outputText":null,"row":3,"column":3},{"code":66674,"label":"𐑲","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":428,"y":377,"visualStyle":"Normal","outputText":null,"row":3,"column":4},{"code":66675,"label":"𐑳","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":535,"y":377,"visualStyle":"Normal","outputText":null,"row":3,"column":5},{"code":66676,"label":"𐑴","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":642,"y":377,"visualStyle":"Normal","outputText":null,"row":3,"column":6},{"code":66677,"label":"𐑵","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":749,"y":377,"visualStyle":"Normal","outputText":null,"row":3,"column":7},{"code":66678,"label":"𐑶","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":856,"y":377,"visualStyle":"Normal","outputText":null,"row":3,"column":8},{"code":66679,"label":"𐑷","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":96,"height":103,"horizontalGap":11,"verticalGap":22,"x":963,"y":377,"visualStyle":"Normal","outputText":null,"row":3,"column":9},{"code":-1,"label":"","iconId":"shift_key","hintLabel":"","hintIconId":"","labelFlags":0,"actionFlags":10,"width":123,"height":103,"horizontalGap":11,"verticalGap":22,"x":0,"y":503,"visualStyle":"Functional","outputText":null,"row":4,"column":0},{"code":66680,"label":"𐑸","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":89,"height":103,"horizontalGap":11,"verticalGap":22,"x":134,"y":503,"visualStyle":"Normal","outputText":null,"row":4,"column":1},{"code":66681,"label":"𐑹","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":89,"height":103,"horizontalGap":11,"verticalGap":22,"x":234,"y":503,"visualStyle":"Normal","outputText":null,"row":4,"column":2},{"code":66682,"label":"𐑺","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":89,"height":103,"horizontalGap":11,"verticalGap":22,"x":334,"y":503,"visualStyle":"Normal","outputText":null,"row":4,"column":3},{"code":66683,"label":"𐑻","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":89,"height":103,"horizontalGap":11,"verticalGap":22,"x":435,"y":503,"visualStyle":"Normal","outputText":null,"row":4,"column":4},{"code":66684,"label":"𐑼","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":89,"height":103,"horizontalGap":11,"verticalGap":22,"x":535,"y":503,"visualStyle":"Normal","outputText":null,"row":4,"column":5},{"code":66685,"label":"𐑽","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":89,"height":103,"horizontalGap":11,"verticalGap":22,"x":635,"y":503,"visualStyle":"Normal","outputText":null,"row":4,"column":6},{"code":66686,"label":"𐑾","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":89,"height":103,"horizontalGap":11,"verticalGap":22,"x":736,"y":503,"visualStyle":"Normal","outputText":null,"row":4,"column":7},{"code":66687,"label":"𐑿","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":0,"width":89,"height":103,"horizontalGap":11,"verticalGap":22,"x":836,"y":503,"visualStyle":"Normal","outputText":null,"row":4,"column":8},{"code":-5,"label":"","iconId":"delete_key","hintLabel":"","hintIconId":null,"labelFlags":0,"actionFlags":3,"width":123,"height":103,"horizontalGap":11,"verticalGap":22,"x":936,"y":503,"visualStyle":"Functional","outputText":null,"row":4,"column":9},{"code":-3,"label":"?123","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":0,"actionFlags":2,"width":150,"height":138,"horizontalGap":11,"verticalGap":22,"x":0,"y":629,"visualStyle":"Functional","outputText":null,"row":5,"column":0},{"code":44,"label":",","iconId":"","hintLabel":"","hintIconId":"action_settings","labelFlags":16384,"actionFlags":8,"width":96,"height":138,"horizontalGap":11,"verticalGap":22,"x":161,"y":629,"visualStyle":"Functional","outputText":null,"row":5,"column":1},{"code":-1050,"label":"","iconId":"action_emoji","hintLabel":"","hintIconId":null,"labelFlags":0,"actionFlags":10,"width":96,"height":138,"horizontalGap":11,"verticalGap":22,"x":268,"y":629,"visualStyle":"Functional","outputText":null,"row":5,"column":2},{"code":32,"label":"","iconId":"space_key","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":10,"width":417,"height":138,"horizontalGap":11,"verticalGap":22,"x":375,"y":629,"visualStyle":"Spacebar","outputText":null,"row":5,"column":3},{"code":46,"label":".","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":138,"horizontalGap":11,"verticalGap":22,"x":803,"y":629,"visualStyle":"Functional","outputText":null,"row":5,"column":4},{"code":10,"label":"","iconId":"enter_key","hintLabel":" ","hintIconId":"","labelFlags":0,"actionFlags":10,"width":150,"height":138,"horizontalGap":11,"verticalGap":22,"x":910,"y":629,"visualStyle":"Action","outputText":null,"row":5,"column":5}],"screenWidth":1080,"screenHeight":2072},
    //"International Phonetic Alphabet": {"density":440,"width":1070,"height":816,"name":"ipa","keys":[{"code":112,"label":"p","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":0,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":0},{"code":98,"label":"b","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":89,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":1},{"code":116,"label":"t","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":178,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":2},{"code":100,"label":"d","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":268,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":3},{"code":648,"label":"ʈ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":357,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":4},{"code":598,"label":"ɖ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":446,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":5},{"code":99,"label":"c","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":535,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":6},{"code":607,"label":"ɟ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":624,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":7},{"code":107,"label":"k","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":713,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":8},{"code":609,"label":"ɡ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":802,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":9},{"code":113,"label":"q","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":892,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":10},{"code":610,"label":"ɢ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":981,"y":0,"visualStyle":"Normal","outputText":null,"row":0,"column":11},{"code":109,"label":"m","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":0,"y":125,"visualStyle":"Normal","outputText":null,"row":1,"column":0},{"code":625,"label":"ɱ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":89,"y":125,"visualStyle":"Normal","outputText":null,"row":1,"column":1},{"code":665,"label":"ʙ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":178,"y":125,"visualStyle":"Normal","outputText":null,"row":1,"column":2},{"code":110,"label":"n","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":268,"y":125,"visualStyle":"Normal","outputText":null,"row":1,"column":3},{"code":114,"label":"r","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":357,"y":125,"visualStyle":"Normal","outputText":null,"row":1,"column":4},{"code":627,"label":"ɳ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":446,"y":125,"visualStyle":"Normal","outputText":null,"row":1,"column":5},{"code":637,"label":"ɽ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":535,"y":125,"visualStyle":"Normal","outputText":null,"row":1,"column":6},{"code":626,"label":"ɲ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":624,"y":125,"visualStyle":"Normal","outputText":null,"row":1,"column":7},{"code":331,"label":"ŋ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":713,"y":125,"visualStyle":"Normal","outputText":null,"row":1,"column":8},{"code":628,"label":"ɴ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":802,"y":125,"visualStyle":"Normal","outputText":null,"row":1,"column":9},{"code":640,"label":"ʀ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":892,"y":125,"visualStyle":"Normal","outputText":null,"row":1,"column":10},{"code":660,"label":"ʔ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":981,"y":125,"visualStyle":"Normal","outputText":null,"row":1,"column":11},{"code":632,"label":"ɸ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":0,"y":251,"visualStyle":"Normal","outputText":null,"row":2,"column":0},{"code":102,"label":"f","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":89,"y":251,"visualStyle":"Normal","outputText":null,"row":2,"column":1},{"code":952,"label":"θ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":178,"y":251,"visualStyle":"Normal","outputText":null,"row":2,"column":2},{"code":620,"label":"ɬ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":268,"y":251,"visualStyle":"Normal","outputText":null,"row":2,"column":3},{"code":115,"label":"s","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":357,"y":251,"visualStyle":"Normal","outputText":null,"row":2,"column":4},{"code":643,"label":"ʃ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":446,"y":251,"visualStyle":"Normal","outputText":null,"row":2,"column":5},{"code":642,"label":"ʂ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":535,"y":251,"visualStyle":"Normal","outputText":null,"row":2,"column":6},{"code":231,"label":"ç","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":624,"y":251,"visualStyle":"Normal","outputText":null,"row":2,"column":7},{"code":120,"label":"x","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":713,"y":251,"visualStyle":"Normal","outputText":null,"row":2,"column":8},{"code":967,"label":"χ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":802,"y":251,"visualStyle":"Normal","outputText":null,"row":2,"column":9},{"code":295,"label":"ħ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":892,"y":251,"visualStyle":"Normal","outputText":null,"row":2,"column":10},{"code":104,"label":"h","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":981,"y":251,"visualStyle":"Normal","outputText":null,"row":2,"column":11},{"code":946,"label":"β","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":0,"y":377,"visualStyle":"Normal","outputText":null,"row":3,"column":0},{"code":118,"label":"v","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":89,"y":377,"visualStyle":"Normal","outputText":null,"row":3,"column":1},{"code":240,"label":"ð","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":178,"y":377,"visualStyle":"Normal","outputText":null,"row":3,"column":2},{"code":622,"label":"ɮ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":268,"y":377,"visualStyle":"Normal","outputText":null,"row":3,"column":3},{"code":122,"label":"z","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":357,"y":377,"visualStyle":"Normal","outputText":null,"row":3,"column":4},{"code":658,"label":"ʒ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":446,"y":377,"visualStyle":"Normal","outputText":null,"row":3,"column":5},{"code":656,"label":"ʐ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":535,"y":377,"visualStyle":"Normal","outputText":null,"row":3,"column":6},{"code":669,"label":"ʝ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":624,"y":377,"visualStyle":"Normal","outputText":null,"row":3,"column":7},{"code":611,"label":"ɣ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":713,"y":377,"visualStyle":"Normal","outputText":null,"row":3,"column":8},{"code":641,"label":"ʁ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":802,"y":377,"visualStyle":"Normal","outputText":null,"row":3,"column":9},{"code":661,"label":"ʕ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":892,"y":377,"visualStyle":"Normal","outputText":null,"row":3,"column":10},{"code":614,"label":"ɦ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":981,"y":377,"visualStyle":"Normal","outputText":null,"row":3,"column":11},{"code":-16,"label":"1/3","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":0,"actionFlags":2,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":0,"y":503,"visualStyle":"Functional","outputText":null,"row":4,"column":0},{"code":119,"label":"w","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":89,"y":503,"visualStyle":"Normal","outputText":null,"row":4,"column":1},{"code":651,"label":"ʋ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":178,"y":503,"visualStyle":"Normal","outputText":null,"row":4,"column":2},{"code":633,"label":"ɹ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":268,"y":503,"visualStyle":"Normal","outputText":null,"row":4,"column":3},{"code":108,"label":"l","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":357,"y":503,"visualStyle":"Normal","outputText":null,"row":4,"column":4},{"code":635,"label":"ɻ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":446,"y":503,"visualStyle":"Normal","outputText":null,"row":4,"column":5},{"code":621,"label":"ɭ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":535,"y":503,"visualStyle":"Normal","outputText":null,"row":4,"column":6},{"code":613,"label":"ɥ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":624,"y":503,"visualStyle":"Normal","outputText":null,"row":4,"column":7},{"code":106,"label":"j","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":713,"y":503,"visualStyle":"Normal","outputText":null,"row":4,"column":8},{"code":654,"label":"ʎ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":802,"y":503,"visualStyle":"Normal","outputText":null,"row":4,"column":9},{"code":624,"label":"ɰ","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":128,"actionFlags":0,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":892,"y":503,"visualStyle":"Normal","outputText":null,"row":4,"column":10},{"code":-5,"label":"","iconId":"delete_key","hintLabel":"","hintIconId":null,"labelFlags":0,"actionFlags":3,"width":78,"height":103,"horizontalGap":11,"verticalGap":22,"x":981,"y":503,"visualStyle":"Functional","outputText":null,"row":4,"column":11},{"code":-3,"label":"?123","iconId":"","hintLabel":"","hintIconId":null,"labelFlags":0,"actionFlags":2,"width":150,"height":138,"horizontalGap":11,"verticalGap":22,"x":0,"y":629,"visualStyle":"Functional","outputText":null,"row":5,"column":0},{"code":44,"label":",","iconId":"","hintLabel":"","hintIconId":"action_settings","labelFlags":16384,"actionFlags":8,"width":96,"height":138,"horizontalGap":11,"verticalGap":22,"x":161,"y":629,"visualStyle":"Functional","outputText":null,"row":5,"column":1},{"code":-1050,"label":"","iconId":"action_emoji","hintLabel":"","hintIconId":null,"labelFlags":0,"actionFlags":10,"width":96,"height":138,"horizontalGap":11,"verticalGap":22,"x":268,"y":629,"visualStyle":"Functional","outputText":null,"row":5,"column":2},{"code":32,"label":"","iconId":"space_key","hintLabel":"","hintIconId":null,"labelFlags":16384,"actionFlags":10,"width":417,"height":138,"horizontalGap":11,"verticalGap":22,"x":375,"y":629,"visualStyle":"Spacebar","outputText":null,"row":5,"column":3},{"code":46,"label":".","iconId":"","hintLabel":"","hintIconId":"","labelFlags":16384,"actionFlags":8,"width":96,"height":138,"horizontalGap":11,"verticalGap":22,"x":803,"y":629,"visualStyle":"Functional","outputText":null,"row":5,"column":4},{"code":10,"label":"","iconId":"enter_key","hintLabel":" ","hintIconId":"","labelFlags":0,"actionFlags":10,"width":150,"height":138,"horizontalGap":11,"verticalGap":22,"x":910,"y":629,"visualStyle":"Action","outputText":null,"row":5,"column":5}],"screenWidth":1080,"screenHeight":2072}
  };
  var layouts_default = Layouts;

  // core/keyboard/color.ts
  function clamp0255r(v) {
    return Math.min(255, Math.max(0, Math.round(v)));
  }
  function ths2(num) {
    return clamp0255r(num).toString(16).padStart(2, "0");
  }
  function HEXtoRGB(hex) {
    let cleanHex = hex.startsWith("#") ? hex.slice(1) : hex;
    if (hex.startsWith("rgb") && hex.includes("(") && hex.includes(")")) {
      const colors = hex.split("(")[1].split(")")[0].split(",").map((v) => parseFloat(v.trim()));
      return {
        r: colors[0],
        g: colors[1],
        b: colors[2],
        a: colors.length == 4 ? colors[3] : 1
      };
    }
    if (cleanHex.length === 3) {
      cleanHex = cleanHex.split("").map((char) => char + char).join("");
    }
    const r = parseInt(cleanHex.substring(0, 2), 16);
    const g = parseInt(cleanHex.substring(2, 4), 16);
    const b = parseInt(cleanHex.substring(4, 6), 16);
    let a = 255;
    if (cleanHex.length == 8) {
      a = parseInt(cleanHex.substring(6, 8), 16);
    }
    a /= 255;
    return { r, g, b, a };
  }
  function forceAlpha(hex, alpha) {
    return hex.slice(0, 7) + ths2(alpha * 255);
  }

  // core/keyboard/ninepatch.js
  function drawNinePatch(ctx, ninePatch, destX, destY, destWidth, destHeight) {
    let { image, stretchX, stretchY } = ninePatch;
    const srcWidth = image.width;
    const srcHeight = image.height;
    if (!stretchX || stretchX.length === 0) {
      stretchX = [[0, srcWidth]];
    }
    if (!stretchY || stretchY.length === 0) {
      stretchY = [[0, srcHeight]];
    }
    const buildRegions = (srcSize, stretchRegions) => {
      const regions = [];
      let lastPos = 0;
      for (const [stretchStart, stretchEnd] of stretchRegions) {
        if (stretchStart > lastPos) {
          regions.push({ start: lastPos, end: stretchStart, stretch: false });
        }
        regions.push({ start: stretchStart, end: stretchEnd, stretch: true });
        lastPos = stretchEnd;
      }
      if (lastPos < srcSize) {
        regions.push({ start: lastPos, end: srcSize, stretch: false });
      }
      return regions;
    };
    const xRegions = buildRegions(srcWidth, stretchX);
    const yRegions = buildRegions(srcHeight, stretchY);
    const totalStretchableX = stretchX.reduce((sum, [start, end]) => sum + (end - start), 0);
    const totalStretchableY = stretchY.reduce((sum, [start, end]) => sum + (end - start), 0);
    const totalFixedX = srcWidth - totalStretchableX;
    const totalFixedY = srcHeight - totalStretchableY;
    let scale = 1;
    if (totalFixedX > destWidth || totalFixedY > destHeight) {
      scale = Math.min(destWidth / totalFixedX, destHeight / totalFixedY);
    }
    const destStretchableX = Math.max(0, destWidth / scale - totalFixedX);
    const destStretchableY = Math.max(0, destHeight / scale - totalFixedY);
    const scaleX = totalStretchableX > 0 ? destStretchableX / totalStretchableX : 1;
    const scaleY = totalStretchableY > 0 ? destStretchableY / totalStretchableY : 1;
    let currentY = Math.round(destY);
    for (const yRegion of yRegions) {
      const srcH = yRegion.end - yRegion.start;
      const destH = Math.round(scale * (yRegion.stretch ? srcH * scaleY : srcH));
      let currentX = Math.round(destX);
      for (const xRegion of xRegions) {
        const srcW = xRegion.end - xRegion.start;
        const destW = Math.round(scale * (xRegion.stretch ? srcW * scaleX : srcW));
        ctx.drawImage(
          image,
          xRegion.start,
          yRegion.start,
          srcW,
          srcH,
          currentX,
          currentY,
          destW,
          destH
        );
        currentX += destW;
      }
      currentY += destH;
    }
  }
  function scaleNinePatchImage(image, scale, tint) {
    const canvas = document.createElement("canvas");
    const ctx = canvas.getContext("2d");
    const sc = (v) => Math.round(v * scale);
    const newWidth = sc(image.width);
    const newHeight = sc(image.height);
    if (newWidth > 4096 || newHeight > 4096) {
      console.error("Invalid scale! " + scale);
      throw new Error("Image too large");
    }
    canvas.width = sc(image.width);
    canvas.height = sc(image.height);
    ctx.drawImage(image, 0, 0, image.width, image.height, 0, 0, canvas.width, canvas.height);
    if (tint !== "#ffffff" && tint !== "#FFFFFF") {
      const { r, g, b } = HEXtoRGB(tint);
      const imageData = ctx.getImageData(0, 0, canvas.width, canvas.height);
      const data = imageData.data;
      for (let i = 0; i < data.length; i += 4) {
        data[i] = Math.round(data[i] * (r / 255));
        data[i + 1] = Math.round(data[i + 1] * (g / 255));
        data[i + 2] = Math.round(data[i + 2] * (b / 255));
      }
      ctx.putImageData(imageData, 0, 0);
    }
    return canvas;
  }
  function getEffectiveForegroundTint(theme, assetObj, passthruToken) {
    if (assetObj.data.colorKind === "constant") {
      return assetObj.data.foregroundConstant;
    } else {
      if (passthruToken) return assetObj.data.foregroundToken;
      return theme.colors[assetObj.data.foregroundToken];
    }
  }
  function getEffectiveBackgroundTint(theme, assetObj, passthruToken) {
    if (assetObj.data.colorKind === "constant") {
      return assetObj.data.backgroundConstant;
    } else {
      if (passthruToken) return assetObj.data.backgroundToken;
      return theme.colors[assetObj.data.backgroundToken];
    }
  }
  function createNinePatch(theme, assetObj, density) {
    const img = assetObj.runtime.img;
    if (!img) return null;
    const { slicing, padding, targetDensity, gap } = assetObj.data;
    const tint = getEffectiveBackgroundTint(theme, assetObj);
    const scale = density / targetDensity;
    const scaled = scaleNinePatchImage(img, scale, tint);
    const sx = (v) => Math.round(v * scaled.width);
    const sy = (v) => Math.round(v * scaled.height);
    const stretchX = [[sx(slicing.left), sx(slicing.right)]];
    const stretchY = [[sy(slicing.top), sy(slicing.bottom)]];
    let padding2 = {
      left: sx(padding.left),
      right: sx(padding.right),
      top: sy(padding.top),
      bottom: sy(padding.bottom)
    };
    const foreground = getEffectiveForegroundTint(theme, assetObj);
    const result = {
      image: scaled,
      foreground,
      stretchX,
      stretchY,
      padding: padding2,
      gap
    };
    return result;
  }

  // core/keyboard/qualifiers.js
  function getMinMaxFromRatioName(name) {
    let min, max;
    switch (name) {
      case "Tallest":
        min = 2.2;
        max = Infinity;
        break;
      case "Tall":
        min = 1.35;
        max = 2.2;
        break;
      case "Squarish":
        min = 0.85;
        max = 1.35;
        break;
      case "Wide":
        min = 0.5;
        max = 0.85;
        break;
      case "ExtraWide":
        min = 0.33;
        max = 0.5;
        break;
      case "Widest":
        min = 0;
        max = 0.33;
        break;
      default:
        return void 0;
    }
    return [min, max];
  }
  function parseQualifiers(qualifier, strict) {
    const result = [];
    const tokens = qualifier.split(" ");
    let i = 0;
    while (i < tokens.length) {
      const token = tokens[i];
      let fn = null;
      if (!token.trim()) {
        i++;
        continue;
      }
      const obj = {};
      let arg0, arg1;
      switch (token) {
        case "normal":
          fn = (key, _kb) => key.visualStyle === "Normal";
          break;
        case "nobackground":
          fn = (key, _kb) => key.visualStyle === "NoBackground";
          break;
        case "functional":
          fn = (key, _kb) => key.visualStyle === "Functional";
          break;
        case "stickyoff":
          fn = (key, _kb) => key.visualStyle === "StickyOff";
          break;
        case "stickyon":
          fn = (key, _kb) => key.visualStyle === "StickyOn";
          break;
        case "action":
          fn = (key, _kb) => key.visualStyle === "Action";
          break;
        case "spacebar":
          fn = (key, _kb) => key.visualStyle === "Spacebar";
          break;
        case "morekey":
          fn = (key, _kb) => key.visualStyle === "MoreKey";
          break;
        case "code":
          arg0 = tokens[++i];
          fn = (key, _kb) => key.code == arg0;
          break;
        case "label":
          arg0 = tokens[++i];
          fn = (key, _kb) => key.label == arg0;
          break;
        case "icon":
          arg0 = tokens[++i];
          fn = (key, _kb) => key.iconId == arg0;
          break;
        case "outputtext":
          arg0 = tokens[++i];
          fn = (key, _kb) => key.outputText == arg0;
          break;
        case "layout":
          arg0 = tokens[++i];
          fn = (_key, kb) => kb.name == arg0;
          break;
        case "row":
          arg0 = parseInt(tokens[++i]);
          fn = (key, kb) => {
            let relevantRow = arg0;
            if (relevantRow < 0) {
              relevantRow = Math.max(...kb.keys.map((v) => v.row)) + arg0 + 1;
            }
            return key.row == relevantRow;
          };
          break;
        case "col":
          arg0 = parseInt(tokens[++i]);
          fn = (key, kb) => {
            let relevantCol = arg0;
            if (relevantCol < 0) {
              relevantCol = Math.max(...kb.keys.filter((v) => v.row === key.row).map((v) => v.column)) + arg0 + 1;
            }
            return key.column == relevantCol;
          };
          break;
        case "rowmod":
          arg0 = parseInt(tokens[++i]);
          arg1 = parseInt(tokens[++i]);
          fn = (key, _kb) => (key.row + arg0) % arg1 == 0;
          break;
        case "colmod":
          arg0 = parseInt(tokens[++i]);
          arg1 = parseInt(tokens[++i]);
          fn = (key, _kb) => (key.column + arg0) % arg1 == 0;
          break;
        case "ratio":
          arg0 = getMinMaxFromRatioName(tokens[++i]);
          if (arg0 == void 0) break;
          fn = (key, _kb) => key.height / key.width > arg0[0] && key.height / key.width < arg0[1];
          break;
        case "pressed":
          fn = (key, _kb) => key.pressed === true;
          break;
        case "morekeysbox":
          fn = (_, _1) => false;
          break;
        case "popup":
          fn = (_, _1) => false;
          break;
        case "layer":
          arg0 = parseInt(tokens[++i]);
          obj.layer = arg0;
          fn = (_, _1) => true;
          break;
        default:
          fn = (_, _1) => false;
          console.error("Unknown token: " + token);
          if (strict === true) return void 0;
          break;
      }
      result.push({ ...obj, token, fn });
      i++;
    }
    if (result.length === 0) return void 0;
    return result;
  }
  function matchesKey(qualifiers, key, kb) {
    for (const q of qualifiers) {
      if (!q.fn(key, kb)) return false;
    }
    return true;
  }
  function suggestQualifiersForKey(kb, key) {
    const kind = key.visualStyle.toLowerCase();
    const suggestions = [];
    suggestions.push(`${kind}`);
    const rowCount = Math.max(...kb.keys.map((v) => v.row));
    const colCount = Math.max(...kb.keys.filter((v) => v.row === key.row).map((v) => v.column));
    const suggestedCol = key.column < colCount / 2 ? key.column : key.column - colCount - 1;
    if (kind !== "morekey") {
      suggestions.push(`${kind} row ${key.row}`);
      suggestions.push(`${kind} row ${key.row - rowCount - 1}`);
      suggestions.push(`${kind} col ${suggestedCol}`);
      suggestions.push(`col ${suggestedCol}`);
      suggestions.push(`${kind} row ${key.row} col ${suggestedCol}`);
      suggestions.push(`${kind} row ${key.row - rowCount - 1} col ${suggestedCol}`);
      suggestions.push(`${kind} row ${key.row} colmod ${-(key.column % 2)} 2`);
      suggestions.push(`${kind} row ${key.row} colmod ${-(key.column % 3)} 3`);
      suggestions.push(`${kind} row ${key.row} colmod ${-(key.column % 4)} 4`);
      suggestions.push(`${kind} rowmod ${-(key.row % 2)} 2 colmod ${-(key.column % 2)} 2`);
      if (key.iconId) {
        suggestions.push(`icon ${key.iconId}`);
      }
      if (key.label) {
        suggestions.push(`${kind} layout ${kb.name} label ${key.label}`);
      }
    } else {
      suggestions.push(`${kind} row ${key.row}`);
      suggestions.push(`${kind} col ${key.column}`);
      suggestions.push(`${kind} row ${key.row} col ${key.column}`);
      suggestions.push(`${kind} layout ${kb.name} label ${key.label}`);
    }
    return suggestions;
  }

  // core/keyboard/density.ts
  function dp(v, density) {
    return v * (density / 160);
  }
  function pxToDp(px, density) {
    return px / (density / 160);
  }

  // core/keyboard/render.ts
  var robotoUrl = "Roboto-Regular.ttf";
  function drawTintedImage(ctx, icon, x, y, w, h, tint) {
    const tempCanvas = document.createElement("canvas");
    const tempCtx = tempCanvas.getContext("2d");
    tempCanvas.width = w;
    tempCanvas.height = h;
    tempCtx.drawImage(icon, 0, 0, w, h);
    tempCtx.globalCompositeOperation = "source-in";
    tempCtx.fillStyle = tint;
    tempCtx.fillRect(0, 0, w, h);
    ctx.drawImage(tempCanvas, x, y);
  }
  function getAssetImage(store, assetName) {
    const asset = store.store[assetName];
    if (!asset) {
      console.error("asset " + assetName + " has no corresponding entry in assetStore...");
      return void 0;
    }
    return asset.runtime.img;
  }
  function drawKeyForeground(store, ctx, currIcons, key, fgCol, hintCol, offsetY, layout, padding, options, kx, ky, kw, kh) {
    const centerHints = options.centerHints;
    ctx.fillStyle = fgCol;
    const autoXScale = (key.labelFlags & 16384) === 16384;
    const autoYScale = (key.labelFlags & 32768) === 32768;
    const autoScale = autoXScale && autoYScale;
    const hasHintLabel = (key.labelFlags & 2048) === 2048;
    const alignOffCenter = (key.labelFlags & 8) === 8;
    const followKeyLargeLetterRatio = (key.labelFlags & 64) === 64;
    const followKeyLetterRatio = (key.labelFlags & 128) === 128;
    const followKeyLabelRatio = (key.labelFlags & 192) === 192;
    const followKeyHintLabelRatio = (key.labelFlags & 320) === 320;
    let size;
    if (followKeyLetterRatio) {
      size = layout.keySizes.letter;
    } else if (followKeyLargeLetterRatio) {
      size = layout.keySizes.largeLetter;
    } else if (followKeyLabelRatio) {
      size = layout.keySizes.label;
    } else if (followKeyHintLabelRatio) {
      size = layout.keySizes.hintLabel;
    } else if (key.label.length <= 1 || key.visualStyle === "Normal") {
      size = layout.keySizes.letter;
    } else {
      size = layout.keySizes.label;
    }
    if (autoXScale) {
      if (autoScale) {
      }
    }
    const keyboardWidthDp = pxToDp(layout.width, layout.density);
    let keyHintPaddingX = dp(2.5, layout.density);
    if (keyboardWidthDp > 600) {
      keyHintPaddingX = dp(3, layout.density);
    }
    let keyHintPaddingY = keyHintPaddingX;
    if (padding !== void 0 && (padding.left != 0 || padding.right != 0 || padding.top != 0 || padding.bottom != 0)) {
      keyHintPaddingX = padding.right;
      keyHintPaddingY = padding.top;
    }
    let icon = void 0;
    for (const v of currIcons) {
      if (matchesKey(v[0], key, layout)) {
        icon = getAssetImage(store, v[1]);
        if (icon) break;
      }
    }
    let baseX = kx;
    if (alignOffCenter) {
      baseX += size * -1.2 / 2;
    }
    size *= options.scaleText;
    if (icon) {
      const cx = baseX + kw / 2;
      const cy = ky + kh / 2;
      drawTintedImage(ctx, icon, cx - size / 2, cy - size / 2 + offsetY, size, size, ctx.fillStyle);
    } else if (key.iconId) {
      ctx.font = `${options.weightText} ${0.25 * size * 1.1}px theme-font`;
      ctx.textAlign = "center";
      ctx.textBaseline = "middle";
      ctx.fillText(key.iconId, baseX + kw / 2, ky + kh / 2 + offsetY);
    } else {
      ctx.font = `${options.weightText} ${size * 1.1}px theme-font`;
      ctx.textAlign = "center";
      ctx.textBaseline = "middle";
      const offset = -ctx.measureText("").actualBoundingBoxAscent / 2 + (centerHints && key.hintLabel && !hasHintLabel ? size * 0.1 : 0);
      ctx.fillText(key.label, baseX + kw / 2, ky + kh / 2 + offset + offsetY);
    }
    size /= options.scaleText;
    if (key.hintLabel && offsetY == 0 && options.scaleHints > 0) {
      size *= 0.5;
      size *= options.scaleHints;
      ctx.fillStyle = hintCol || forceAlpha(fgCol, 0.8);
      ctx.font = `${hasHintLabel ? Math.max(700, options.weightHints) : options.weightHints} ${size}px theme-font`;
      if (!hasHintLabel) {
        ctx.textAlign = "center";
        ctx.textBaseline = "top";
        const hintDigitMeasurement = ctx.measureText("8");
        const hintLabelMeasurement = ctx.measureText(key.hintLabel);
        const maxHintWidth = Math.max(hintDigitMeasurement.width, hintLabelMeasurement.width);
        const hintX = centerHints ? baseX + kw / 2 : baseX + kw - keyHintPaddingX - maxHintWidth / 2;
        const hintBaseline = ky + keyHintPaddingY - (centerHints ? 0 : ctx.measureText("").actualBoundingBoxAscent / 3);
        ctx.fillText(key.hintLabel, hintX, hintBaseline);
      } else {
        ctx.textAlign = "center";
        ctx.textBaseline = "middle";
        ctx.fillText(key.hintLabel, baseX + kw / 2 + 4 * size / 2, ky + kh / 2);
      }
    }
  }
  function drawQualifierHighlight(ctx, key, layout) {
    const radius = dp(9, layout.density);
    ctx.strokeStyle = "#00FFFF";
    ctx.lineWidth = 4;
    ctx.beginPath();
    ctx.roundRect(key.drawX, key.y, key.width, key.height, radius);
    ctx.stroke();
    ctx.strokeStyle = "#227777";
    ctx.lineWidth = 2;
    ctx.beginPath();
    ctx.roundRect(key.drawX, key.y, key.width, key.height, radius);
    ctx.stroke();
  }
  function lookupFillStyles(key, theme, lookup) {
    const fillStyleNames = {
      Action: { borders: ["primary", "onPrimary"], noborders: ["primary", "onPrimary"] },
      Normal: { borders: ["keyboardContainer", "onKeyboardContainer"], noborders: ["", "onBackground"] },
      Functional: { borders: ["keyboardContainerVariant", "onKeyboardContainer"], noborders: ["", "onBackground"] },
      Spacebar: { borders: ["keyboardContainer", "onKeyboardContainer"], noborders: ["keyboardContainerPressed", "onBackground"] }
    };
    const fallbackStyle = { borders: ["", "onBackground"], noborders: ["", "onBackground"] };
    let names = (fillStyleNames[key.visualStyle] ?? fallbackStyle)[theme.options.autoBorders ? "borders" : "noborders"];
    const result = {
      background: "",
      foreground: "",
      radius: 9,
      highlightOnPress: true
    };
    if (key.visualStyle === "MoreKey" && key.pressed) {
      names = key.pressed ? ["primary", "onPrimary"] : ["", "onKeyboardContainer"];
      result.highlightOnPress = false;
    }
    if (key.visualStyle === "Action") {
      result.highlightOnPress = false;
      result.radius = 128;
      if (key.pressed) names = ["secondaryContainer", "onSecondaryContainer"];
    }
    if (key.visualStyle === "Spacebar" && !theme.options.autoBorders) {
      result.radius = 100;
      if (key.pressed) names = ["", "onBackground"];
    }
    if (lookup) {
      if (names[0]) {
        result.background = theme.colors[names[0]];
      }
      if (names[1]) {
        result.foreground = theme.colors[names[1]];
      }
    } else {
      result.background = names[0] ? names[0] : "(none)";
      result.foreground = names[1] ? names[1] : "(none)";
    }
    return result;
  }
  function drawFallbackBackground(ctx, key, theme, layout) {
    const style = lookupFillStyles(key, theme, true);
    const radius = dp(style.radius, layout.density) * theme.options.roundedness;
    if (style.background) {
      ctx.fillStyle = style.background;
      ctx.beginPath();
      ctx.roundRect(key.drawX, key.y, key.width, key.height, radius);
      ctx.fill();
    }
    if (style.highlightOnPress && key.pressed) {
      ctx.fillStyle = theme.colors.keyboardContainerPressed;
      ctx.beginPath();
      ctx.roundRect(key.drawX, key.y, key.width, key.height, radius);
      ctx.fill();
    }
    return style.foreground;
  }
  function drawFallbackPopup(ctx, theme, key, layout, x, y, width, height) {
    const radius = dp(9, layout.density) * theme.options.roundedness;
    ctx.fillStyle = theme.colors.keyboardPress;
    ctx.beginPath();
    ctx.roundRect(x, y, width, height, radius);
    ctx.fill();
    return theme.colors.onKeyboardContainer;
  }
  function matchIcon(store, icon, currIcons) {
    for (const candidate of currIcons) {
      if (candidate[0][0].token == "DEFAULT_ICONS" && candidate[0][1].fn({ iconId: icon }, {})) {
        const result = getAssetImage(store, candidate[1]);
        if (result) return result;
      }
    }
    return null;
  }
  function renderActionBar(store, ctx, theme, layout, currIcons) {
    if (layout.actionBar !== true) return;
    const dpl = (v) => dp(v, layout.density);
    const sep = dpl(1);
    const height = layout.actionBarHeight;
    ctx.fillStyle = theme.colors.keyboardSurfaceDim;
    if (theme.assets.background.image) {
      ctx.fillStyle = forceAlpha(theme.colors.keyboardSurface, theme.assets.background.actionBarOpacity);
    } else if (theme.options.autoBorders) {
      ctx.fillStyle = theme.colors.keyboardSurface;
    } else {
      ctx.fillStyle = theme.colors.keyboardSurfaceDim;
    }
    ctx.fillRect(0, 0, layout.width, height);
    ctx.fillStyle = theme.colors.keyboardContainer;
    ctx.fillRect(0, 0, layout.width, sep);
    if (!theme.options.autoBorders) {
      ctx.fillStyle = theme.colors.keyboardContainer;
      ctx.fillRect(0, height - sep, layout.width, sep);
    }
    let words = ["thus", "the", '"thr"'];
    if (layout.name == "flick") {
      words = ["\u3053\u3093\u306B\u3061\u306F"];
    } else if (layout.name == "lithuanian_qwerty") {
      words = ["labas", "labuka", '"labubu"'];
    }
    for (let i = 0; i < words.length; i++) {
      const width = (layout.width - 2 * dpl(42)) / words.length;
      const x = dpl(42) + i * width;
      ctx.fillStyle = i == 1 ? theme.colors.onSurface : theme.colors.onSurfaceVariant;
      const size = dpl(18);
      ctx.font = (words[i].startsWith('"') ? "italic" : "") + (i == 1 ? "bold" : "") + ` ${size}px theme-font`;
      ctx.textAlign = "center";
      ctx.textBaseline = "middle";
      ctx.fillText(words[i], x + width / 2, height / 2);
      if (i < words.length - 1) {
        ctx.fillStyle = theme.colors.outlineVariant;
        ctx.fillRect(x + width - sep, height * 0.165, sep, height * 0.66);
      }
    }
    ctx.fillStyle = theme.colors.keyboardContainer;
    ctx.beginPath();
    ctx.arc(dpl(20), height / 2, dpl(16), 0, 2 * Math.PI);
    ctx.fill();
    ctx.fillStyle = theme.colors.keyboardContainer;
    ctx.beginPath();
    ctx.arc(layout.width - dpl(20), height / 2, dpl(16), 0, 2 * Math.PI);
    ctx.fill();
    const chevron = matchIcon(store, "chevron_right", currIcons);
    const mic = matchIcon(store, "mic_fill", currIcons);
    let iconSize = dpl(20);
    if (chevron) drawTintedImage(ctx, chevron, dpl(20) - iconSize / 2, height / 2 - iconSize / 2, iconSize, iconSize, theme.colors.onKeyboardContainer);
    iconSize = dpl(16);
    if (mic) drawTintedImage(ctx, mic, layout.width - dpl(20) - iconSize / 2, height / 2 - iconSize / 2, iconSize, iconSize, theme.colors.onKeyboardContainer);
  }
  var combiningMarks = [
    ["\u0300", "\u0301", "\u0302", "\u0303", "\u0304", " "],
    ["\u0306", "\u0307", "\u0308", "\u0309", "\u030A", "\u030C"]
  ];
  var forcedMoreKeys = {
    "q": [["1"]],
    "w": [["2"]],
    "e": [["\u0113", "\xEA", "\xEB"], ["\xE8", " 3", "\xE9"]],
    "r": [["4"]],
    "t": [["5"]],
    "y": [["6", ">"]],
    "u": [["\u016B", "\xFC", "\xF9"], ["\xFB", " 7", "\xFA"]],
    "i": [["\xEC", "\xEF", "\u012B"], ["\xEE", " 8", "\xED"]],
    "o": [[" ", "\xF5", "\u014D", "\xF8", "\u0153"], ["\xF2", "\xF6", "\xF4", "\xF3", " 9"]],
    "p": [["0"]],
    "a": ["\xE4 \xE6 \xE3 \xE5 \u0101".split(" "), "@ [] \xE0 \xE1 \xE2".split(" ")],
    "s": ["# \xDF".split(" ")],
    "d": [["$"]],
    "f": [["%"]],
    "g": [["&", "|"]],
    "h": [["\u2014", " -", "\u2013", "_"]],
    "j": [["+", "="]],
    "k": [["<", "{", " (", "["]],
    "l": [[">", "}", "]", " )"]],
    "z": combiningMarks,
    "x": [['"']],
    "c": combiningMarks,
    "v": [[":"]],
    "b": [[";"]],
    "n": combiningMarks,
    "m": [["?", "/"]],
    ".": [`& % + " - : ' @`.split(" "), [";", "/", "(", ")", "#", "!", " ,", "?"]]
  };
  function selectorMatchesMoreKeysBox(selector, layout) {
    const filtered = selector.filter((v) => v.token !== "morekeysbox");
    if (filtered.length == selector.length) return false;
    const onlyLayouts = filtered.filter((v) => v.token === "layout");
    if (onlyLayouts.length !== filtered.length) return false;
    for (const v of onlyLayouts) {
      if (!v.fn) continue;
      if (!v.fn(void 0, layout)) return false;
    }
    return true;
  }
  function buildMoreKeysLayout(key, layout) {
    const tableForKey = forcedMoreKeys[key.label] ?? combiningMarks;
    const moreKeysBoxWidth = layout.mostCommonKeyWidth * Math.max(...tableForKey.map((v) => v.length));
    const moreKeysBoxHeight = layout.mostCommonKeyHeight * tableForKey.length;
    const moreKeysBoxY = key.y - moreKeysBoxHeight;
    let moreKeysBoxX = key.drawX;
    let pressedColumn = tableForKey[tableForKey.length - 1].findIndex((v) => v !== " " && v.startsWith(" "));
    if (pressedColumn > 0) {
      moreKeysBoxX -= layout.mostCommonKeyWidth * pressedColumn;
    } else {
      pressedColumn = 0;
    }
    while (moreKeysBoxX + moreKeysBoxWidth > layout.width) {
      moreKeysBoxX -= layout.mostCommonKeyWidth;
      pressedColumn += 1;
    }
    const drawBox = (ctx, backgrounds, theme) => {
      let boxDrawn = false;
      for (const v of backgrounds) {
        if (selectorMatchesMoreKeysBox(v[0], layout)) {
          drawNinePatch(ctx, v[1], moreKeysBoxX, moreKeysBoxY, moreKeysBoxWidth, moreKeysBoxHeight);
          boxDrawn = true;
          break;
        }
      }
      if (!boxDrawn) {
        ctx.fillStyle = theme.colors.keyboardPress;
        ctx.beginPath();
        ctx.roundRect(
          moreKeysBoxX,
          moreKeysBoxY,
          moreKeysBoxWidth,
          moreKeysBoxHeight,
          dp(9, layout.density) * theme.options.roundedness
        );
        ctx.fill();
      }
    };
    let row = 0;
    const moreKeys = [];
    for (const line of tableForKey) {
      let column = 0;
      for (const mark of line) {
        const currentX = moreKeysBoxX + column * layout.mostCommonKeyWidth;
        const currentY = moreKeysBoxY + row * layout.mostCommonKeyHeight;
        const label = tableForKey === combiningMarks ? key.label + mark : mark.replaceAll(" ", "");
        if (label !== "" && mark !== " ") {
          const moreKey = {
            hitbox: [currentX, currentY, currentX + layout.mostCommonKeyWidth, currentY + layout.mostCommonKeyHeight],
            drawX: currentX,
            y: currentY,
            x: currentX,
            width: layout.mostCommonKeyWidth,
            height: layout.mostCommonKeyHeight,
            verticalGap: 0,
            horizontalGap: 0,
            visualStyle: "MoreKey",
            iconId: "",
            labelFlags: 128,
            actionFlags: 0,
            label,
            hintLabel: "",
            pressed: column == pressedColumn && row == tableForKey.length - 1,
            // todo: is this a mistake in futo keyboard?
            row: column,
            column: row
          };
          moreKeys.push(moreKey);
        }
        column += 1;
      }
      row += 1;
    }
    const moreKeysLayout = structuredClone(layout);
    moreKeysLayout.keys = moreKeys;
    return {
      key,
      drawBox,
      layout: moreKeysLayout,
      drawX: moreKeysBoxX,
      y: moreKeysBoxY,
      width: moreKeysBoxWidth,
      height: moreKeysBoxHeight
    };
  }
  function render({ store, ctx, theme, currBgs, currIcons, layout, previewSelector }) {
    ctx.clearRect(0, 0, layout.width, layout.height);
    ctx.fillStyle = forceAlpha(theme.colors.keyboardSurface, 1);
    ctx.fillRect(0, 0, layout.width, layout.height);
    if (theme.assets.background.image) {
      const backgroundAsset = store.store[theme.assets.background.image];
      const img = backgroundAsset.runtime?.img;
      if (backgroundAsset && img) {
        const bgWidth = img.width;
        const bgHeight = img.height;
        const data = backgroundAsset.data;
        const rect = {
          left: data.cropping.left * bgWidth,
          top: data.cropping.top * bgHeight,
          width: (data.cropping.right - data.cropping.left) * bgWidth,
          height: (data.cropping.bottom - data.cropping.top) * bgHeight
        };
        const canvasScale = Math.max(layout.width / rect.width, layout.height / rect.height);
        const offsetX = (-rect.left - rect.width / 2 + layout.width / 2 / canvasScale) * canvasScale;
        const offsetY = (-rect.top - rect.height / 2 + layout.height / 2 / canvasScale) * canvasScale;
        ctx.drawImage(
          img,
          0,
          0,
          bgWidth,
          bgHeight,
          offsetX,
          offsetY,
          bgWidth * canvasScale,
          bgHeight * canvasScale
        );
        const fs = forceAlpha(theme.colors.keyboardSurface, 1 - theme.assets.background.opacity);
        ctx.fillStyle = fs;
        ctx.fillRect(0, 0, layout.width, layout.height);
      }
    }
    renderActionBar(store, ctx, theme, layout, currIcons);
    const hintCol = null;
    const layers = /* @__PURE__ */ new Set([0]);
    for (const v of currBgs) {
      const layer = v[0].map((v2) => v2.layer).filter((v2) => v2 !== void 0)[0];
      if (layer !== void 0) {
        layers.add(layer);
      }
    }
    const layerList = [...layers];
    layerList.sort();
    const renderLayout = (layout2) => {
      for (const layer of layerList) {
        const bgs = currBgs.filter((v) => {
          const bgLayer = v[0].map((v2) => v2.layer).filter((v2) => v2 !== void 0)[0];
          return bgLayer === layer || layer === 0 && bgLayer === void 0;
        });
        for (const key of layout2.keys) {
          let x = key.drawX;
          let y = key.y;
          let w = key.width;
          let h = key.height;
          let fgCol = void 0;
          let padding = void 0;
          for (const v of bgs) {
            if (matchesKey(v[0], key, layout2)) {
              const gap = v[1].gap;
              if (gap && (gap.left !== 1 || gap.right !== 1 || gap.top !== 1 || gap.bottom !== 1)) {
                x = key.x + key.horizontalGap / 2 * gap.left;
                w = key.width - key.horizontalGap / 2 * (gap.left + gap.right - 2);
                y = key.y + key.verticalGap / 2 * (gap.top - 1);
                h = key.height - key.verticalGap / 2 * (gap.top + gap.bottom - 2);
              }
              drawNinePatch(ctx, v[1], x, y, w, h);
              fgCol = v[1].foreground;
              padding = v[1].padding;
              break;
            }
          }
          if (fgCol === void 0 && layer === 0) {
            fgCol = drawFallbackBackground(ctx, key, theme, layout2);
          }
          if (fgCol !== void 0 && HEXtoRGB(fgCol).a != 0) {
            drawKeyForeground(store, ctx, currIcons, key, fgCol, hintCol, 0, layout2, padding, theme.options, x, y, w, h);
          }
        }
      }
    };
    renderLayout(layout);
    for (const key of layout.pressedKeys) {
      if ((key.actionFlags & 2) === 2) continue;
      let bgDrawn = false;
      for (const v of currBgs) {
        const popupless = v[0].filter((v2) => v2.token != "popup");
        const isPopup = v[0].length != popupless.length;
        if (!isPopup) continue;
        if (matchesKey(popupless, key, layout)) {
          drawNinePatch(ctx, v[1], key.drawX, key.y - key.height, key.width, key.height * 2);
          drawKeyForeground(
            store,
            ctx,
            currIcons,
            key,
            v[1].foreground,
            hintCol,
            -key.height * 9 / 10,
            layout,
            void 0,
            theme.options,
            key.drawX,
            key.y,
            key.width,
            key.height
          );
          bgDrawn = true;
          break;
        }
      }
      if (!bgDrawn) {
        const fgColor = drawFallbackPopup(ctx, theme, key, layout, key.drawX, key.y - key.height, key.width, key.height * 2);
        drawKeyForeground(
          store,
          ctx,
          currIcons,
          key,
          fgColor,
          hintCol,
          -key.height * 9 / 10,
          layout,
          void 0,
          theme.options,
          key.drawX,
          key.y,
          key.width,
          key.height
        );
      }
    }
    const layouts = [layout];
    if (layout.moreKeys) {
      layout.moreKeys.drawBox(ctx, currBgs, theme);
      renderLayout(layout.moreKeys.layout);
      layouts.push(layout.moreKeys.layout);
    }
    if (previewSelector) {
      const parsed = parseQualifiers(previewSelector);
      if (parsed) {
        for (const layout2 of layouts) {
          for (const key of layout2.keys) {
            if (matchesKey(parsed, key, layout2)) {
              drawQualifierHighlight(ctx, key, layout2);
            }
          }
        }
        if (layout.moreKeys && selectorMatchesMoreKeysBox(parsed, layout)) {
          drawQualifierHighlight(ctx, layout.moreKeys, layout);
        }
      }
    }
  }
  var LARGE_LETTER_RATIO = 0.9;
  var LETTER_RATIO = 0.66;
  var LABEL_RATIO = 0.34;
  var HINT_LABEL_RATIO = 0.3;
  function enrichLayout(layout) {
    if (layout.actionBar !== true) {
      const actionBarHeight = dp(44, layout.density);
      const actionBarRenderableHeight = dp(40, layout.density);
      layout.actionBar = true;
      layout.actionBarHeight = actionBarRenderableHeight;
      layout.height += actionBarHeight;
      layout.keys.forEach((v) => {
        v.y += actionBarHeight;
      });
    }
    if (layout.drawXCorrected !== true) {
      layout.drawXCorrected = true;
      layout.keys.forEach((v) => {
        v.drawX = v.x + v.horizontalGap / 2;
      });
    }
    if (layout.hitboxAdded !== true) {
      layout.hitboxAdded = true;
      layout.keys.forEach((v) => {
        v.hitbox = [v.x, v.y, v.x + v.width + v.horizontalGap, v.y + v.height + v.verticalGap];
      });
    }
    if (layout.pressedKeys === void 0) {
      layout.pressedKeys = [];
    }
    if (layout.mostCommonKeyWidth === void 0 || layout.mostCommonKeyHeight === void 0 || layout.verticalGap === void 0) {
      const lastRow = Math.max(...layout.keys.map((v) => v.row));
      const minWidthLastRow = Math.min(...layout.keys.filter((v) => v.row === lastRow).map((v) => v.width));
      const minWidthFirstRow = Math.min(...layout.keys.filter((v) => v.row === 0).map((v) => v.width));
      let mostCommonKey;
      if (minWidthFirstRow < minWidthLastRow) {
        mostCommonKey = layout.keys.find((v) => v.row === 0 && v.width === minWidthFirstRow);
      } else {
        mostCommonKey = layout.keys.find((v) => v.row === lastRow && v.width === minWidthLastRow);
      }
      mostCommonKey = mostCommonKey ?? layout.keys.find((v) => v.visualStyle === "Normal") ?? layout.keys[0];
      layout.mostCommonKeyWidth = mostCommonKey.width;
      layout.mostCommonKeyHeight = mostCommonKey.height;
      layout.verticalGap = mostCommonKey.verticalGap;
    }
    if (layout.keySizes === void 0) {
      const dim = Math.min(layout.mostCommonKeyHeight - layout.verticalGap, layout.mostCommonKeyWidth);
      layout.keySizes = {
        largeLetter: dim * LARGE_LETTER_RATIO,
        letter: dim * LETTER_RATIO,
        label: dim * LABEL_RATIO,
        hintLabel: dim * HINT_LABEL_RATIO
      };
    }
    return layout;
  }
  var styleElement = document.createElement("style");
  function initRenderContext(refresh2) {
    return {
      backgrounds: [],
      icons: [],
      refresh: refresh2,
      registeredInput: false,
      theme: void 0,
      onmousedown: void 0,
      onmouseup: void 0,
      prevPressTimeout: void 0
    };
  }
  function renderContextDetectKey(rc, canvas, layout, normX, normY) {
    const x = normX * canvas.width;
    const y = normY * canvas.height;
    const layout2 = enrichLayout(layout);
    if (layout2.moreKeys) {
      for (const key of layout2.moreKeys.layout.keys) {
        if (key.hitbox[0] < x && key.hitbox[2] > x && key.hitbox[1] < y && key.hitbox[3] > y) {
          return key;
        }
      }
    }
    for (const key of layout2.keys) {
      if (key.hitbox[0] < x && key.hitbox[2] > x && key.hitbox[1] < y && key.hitbox[3] > y) {
        return key;
      }
    }
    return void 0;
  }
  function registerCanvasInput(rc, canvas, layout) {
    rc.onmousedown = (normX, normY) => {
      clearTimeout(rc.prevPressTimeout);
      layout.moreKeys = void 0;
      const key = renderContextDetectKey(rc, canvas, layout, normX, normY);
      if (key) {
        key.pressed = true;
        layout.pressedKeys.push(key);
      }
      rc.refresh();
      if (key && key.label in forcedMoreKeys) {
        rc.prevPressTimeout = setTimeout(() => {
          if (layout.pressedKeys.length === 1 && layout.pressedKeys[0] === key && key.pressed === true) {
            key.pressed = false;
            layout.pressedKeys.length = 0;
            layout.moreKeys = buildMoreKeysLayout(key, layout);
            rc.refresh();
          }
        }, 750);
      }
    };
    rc.onmouseup = () => {
      for (const key of layout.pressedKeys) {
        key.pressed = false;
      }
      layout.pressedKeys.length = 0;
      rc.refresh();
    };
  }
  function renderContextGetDetectedKeyInfo(rc, canvas, layout, theme, normX, normY) {
    if (!rc.assetStore) return void 0;
    const key = renderContextDetectKey(rc, canvas, layout, normX, normY);
    if (!key) return void 0;
    const result = {
      key,
      selectors: suggestQualifiersForKey(layout, key),
      bgMatches: [],
      iconMatches: [],
      background: "",
      foreground: "",
      backgroundAsset: void 0
    };
    for (const { selector, asset } of theme.assets.key) {
      const qualifiers = parseQualifiers(selector);
      if (matchesKey(qualifiers, key, layout)) {
        result.bgMatches.push({ selector, asset });
      }
    }
    for (const { selector, asset } of theme.assets.icon) {
      const qualifiers = parseQualifiers(selector);
      if (matchesKey(qualifiers, key, layout)) {
        result.iconMatches.push({ selector, asset });
      }
    }
    if (result.bgMatches.length > 0) {
      const { asset } = result.bgMatches[0];
      const obj = rc.assetStore.store[asset];
      const bgTint = getEffectiveBackgroundTint(rc.theme, obj, true);
      const fgTint = getEffectiveForegroundTint(rc.theme, obj, true);
      result.background = `Asset ${rc.assetStore.store[asset].meta.name} ${bgTint.toLowerCase() !== "#ffffff" ? "\xD7 its background tint " + bgTint : ""}`;
      result.foreground = `Foreground color of asset ${rc.assetStore.store[asset].meta.name} (${fgTint})`;
      result.backgroundAsset = asset;
    } else {
      const style = lookupFillStyles(key, theme, false);
      result.background = style.background;
      result.foreground = style.foreground;
    }
    return result;
  }
  function updateRenderContext(rc, assetStore, ctx, canvas, theme, layout) {
    rc.assetStore = assetStore;
    const elayout = enrichLayout(layout);
    rc.theme = theme;
    canvas.width = layout.width;
    canvas.height = layout.height;
    if (!rc.onmouseup) {
      registerCanvasInput(rc, canvas, elayout);
    }
    const density = layout.density;
    rc.backgrounds.length = 0;
    rc.icons.length = 0;
    for (const { selector, asset } of theme.assets.key) {
      const qualifiers = parseQualifiers(selector);
      const img = rc.assetStore.store[asset];
      if (qualifiers && img) {
        const ninepatch = createNinePatch(theme, img, density);
        if (ninepatch) rc.backgrounds.push([qualifiers, ninepatch]);
      }
    }
    for (const { selector, asset } of theme.assets.icon) {
      const qualifiers = parseQualifiers(selector);
      const img = rc.assetStore.store[asset];
      if (qualifiers && img) {
        rc.icons.push([qualifiers, asset]);
      }
    }
    const DEFAULT_ICONS2 = {
      "shift_key": "icons/shift.svg",
      "delete_key": "icons/delete.svg",
      "space_key": "icons/space.svg",
      "space_key_for_number_layout": "icons/space_2.svg",
      "enter_key": "icons/enter.svg",
      "action_emoji": "icons/emoji.svg",
      "chevron_right": "icons/chevron_right.svg",
      "mic_fill": "icons/mic_fill.svg",
      "action_switch_language": "icons/globe.svg",
      "action_left": "icons/arrow-left.svg",
      "action_right": "icons/arrow-right.svg",
      "action_undo": "icons/undo.svg",
      "numpad": "icons/numpad.svg"
    };
    for (const [k, _v] of Object.entries(DEFAULT_ICONS2)) {
      const qualifiers = [{ token: "DEFAULT_ICONS", fn: (_key, _kb) => true }, { token: "icon", fn: (key, _kb) => key.iconId == k }];
      rc.icons.push([qualifiers, k]);
    }
    return loadRenderContextFont(rc).then((v) => {
      if (v) rc.refresh();
    });
  }
  async function loadRenderContextFont(rc) {
    const theme = rc.theme;
    const urlFont = rc.assetStore.store[theme.assets.font ?? ""]?.runtime?.url ?? robotoUrl;
    if (rc.loadingFont !== urlFont) {
      rc.loadingFont = urlFont;
      styleElement.textContent = `
		@font-face {
			font-family: "theme-font";
			src: url(${urlFont}) format("truetype");
		}
		`;
      if (!styleElement.parentElement) document.head.appendChild(styleElement);
      await document.fonts.load('1em "theme-font"');
      return true;
    }
    return false;
  }
  function drawRenderContext(rc, ctx, canvas, layout, selectorBeingPreviewed) {
    render({ store: rc.assetStore, ctx, currBgs: rc.backgrounds, currIcons: rc.icons, layout: enrichLayout(layout), theme: rc.theme, previewSelector: selectorBeingPreviewed });
  }

  // src/material/render.js
  function rr(ctx, x, y, w, h, r) {
    ctx.beginPath();
    ctx.moveTo(x + r, y);
    ctx.lineTo(x + w - r, y);
    ctx.quadraticCurveTo(x + w, y, x + w, y + r);
    ctx.lineTo(x + w, y + h - r);
    ctx.quadraticCurveTo(x + w, y + h, x + w - r, y + h);
    ctx.lineTo(x + r, y + h);
    ctx.quadraticCurveTo(x, y + h, x, y + h - r);
    ctx.lineTo(x, y + r);
    ctx.quadraticCurveTo(x, y, x + r, y);
    ctx.closePath();
  }
  function drawMaterialColorDemo(colors, ctx, W, H) {
    ctx.fillStyle = "#FFFFFF";
    ctx.fillRect(0, 0, W, H);
    ctx.fillStyle = colors.background;
    ctx.fillRect(0, 0, W, H);
    ctx.fillStyle = colors.onBackground;
    ctx.font = "bold 16px sans-serif";
    ctx.textAlign = "left";
    ctx.textBaseline = "top";
    ctx.fillText("M3 color preview. Make sure everything is readable and has adequate contrast!", 16, 12);
    const margin = 16;
    const gap = 12;
    const top = 44;
    const cols = 4;
    const rows = 3;
    const cw = (W - margin * 2 - gap * (cols - 1)) / cols;
    const ch = (H - top - margin - gap * (rows - 1)) / rows;
    function cell(c, r, wc, hc) {
      return {
        x: margin + c * (cw + gap),
        y: top + r * (ch + gap),
        w: (wc || 1) * cw + (wc > 1 ? (wc - 1) * gap : 0),
        h: (hc || 1) * ch + (hc > 1 ? (hc - 1) * gap : 0)
      };
    }
    let p = cell(0, 0);
    rr(ctx, p.x, p.y, p.w, p.h, 12);
    ctx.fillStyle = colors.primaryContainer;
    ctx.fill();
    ctx.fillStyle = colors.onPrimaryContainer;
    ctx.font = "bold 11px sans-serif";
    ctx.textAlign = "left";
    ctx.textBaseline = "top";
    ctx.fillText("primaryContainer", p.x + 10, p.y + 8);
    ctx.font = "11px sans-serif";
    ctx.fillText("Lorem ipsum dolor sit amet", p.x + 10, p.y + 26);
    rr(ctx, p.x + 10, p.y + p.h - 32, p.w - 20, 24, 12);
    ctx.fillStyle = colors.primary;
    ctx.fill();
    ctx.fillStyle = colors.onPrimary;
    ctx.textAlign = "center";
    ctx.textBaseline = "middle";
    ctx.font = "12px sans-serif";
    ctx.fillText("primary / onPrimary", p.x + p.w / 2, p.y + p.h - 20);
    p = cell(1, 0);
    rr(ctx, p.x, p.y, p.w, p.h, 12);
    ctx.fillStyle = colors.secondaryContainer;
    ctx.fill();
    ctx.fillStyle = colors.onSecondaryContainer;
    ctx.font = "bold 11px sans-serif";
    ctx.textAlign = "left";
    ctx.textBaseline = "top";
    ctx.fillText("secondaryContainer", p.x + 10, p.y + 8);
    ctx.font = "11px sans-serif";
    ctx.fillText("Lorem ipsum dolor sit amet", p.x + 10, p.y + 26);
    rr(ctx, p.x + 10, p.y + p.h - 32, p.w - 20, 24, 12);
    ctx.fillStyle = colors.secondary;
    ctx.fill();
    ctx.fillStyle = colors.onSecondary;
    ctx.textAlign = "center";
    ctx.textBaseline = "middle";
    ctx.font = "12px sans-serif";
    ctx.fillText("secondary / onSecondary", p.x + p.w / 2, p.y + p.h - 20);
    p = cell(2, 0);
    rr(ctx, p.x, p.y, p.w, p.h, 12);
    ctx.fillStyle = colors.tertiaryContainer;
    ctx.fill();
    ctx.fillStyle = colors.onTertiaryContainer;
    ctx.font = "bold 11px sans-serif";
    ctx.textAlign = "left";
    ctx.textBaseline = "top";
    ctx.fillText("tertiaryContainer", p.x + 10, p.y + 8);
    ctx.font = "11px sans-serif";
    ctx.fillText("Lorem ipsum dolor sit amet", p.x + 10, p.y + 26);
    rr(ctx, p.x + 10, p.y + p.h - 32, p.w - 20, 24, 12);
    ctx.fillStyle = colors.tertiary;
    ctx.fill();
    ctx.fillStyle = colors.onTertiary;
    ctx.textAlign = "center";
    ctx.textBaseline = "middle";
    ctx.font = "12px sans-serif";
    ctx.fillText("tertiary / onTertiary", p.x + p.w / 2, p.y + p.h - 20);
    p = cell(3, 0);
    rr(ctx, p.x, p.y, p.w, p.h, 12);
    ctx.fillStyle = colors.errorContainer;
    ctx.fill();
    ctx.fillStyle = colors.onErrorContainer;
    ctx.font = "bold 11px sans-serif";
    ctx.textAlign = "left";
    ctx.textBaseline = "top";
    ctx.fillText("errorContainer", p.x + 10, p.y + 8);
    ctx.font = "11px sans-serif";
    ctx.fillText("Lorem ipsum dolor sit amet", p.x + 10, p.y + 26);
    rr(ctx, p.x + 10, p.y + p.h - 32, p.w - 20, 24, 12);
    ctx.fillStyle = colors.error;
    ctx.fill();
    ctx.fillStyle = colors.onError;
    ctx.textAlign = "center";
    ctx.textBaseline = "middle";
    ctx.font = "12px sans-serif";
    ctx.fillText("error / onError", p.x + p.w / 2, p.y + p.h - 20);
    p = cell(0, 1);
    rr(ctx, p.x, p.y, p.w, p.h, 12);
    ctx.fillStyle = colors.surface;
    ctx.fill();
    ctx.fillStyle = colors.onSurface;
    ctx.font = "bold 11px sans-serif";
    ctx.textAlign = "left";
    ctx.textBaseline = "top";
    ctx.fillText("surface", p.x + 10, p.y + 8);
    ctx.font = "11px sans-serif";
    ctx.fillText("Lorem ipsum dolor sit amet", p.x + 10, p.y + 26);
    rr(ctx, p.x + 10, p.y + p.h - 40, p.w - 20, 28, 8);
    ctx.fillStyle = colors.surfaceVariant;
    ctx.fill();
    ctx.fillStyle = colors.onSurfaceVariant;
    ctx.textAlign = "center";
    ctx.textBaseline = "middle";
    ctx.font = "11px sans-serif";
    ctx.fillText("surfaceVariant / onSurfaceVariant", p.x + p.w / 2, p.y + p.h - 26);
    rr(ctx, p.x + p.w / 2, p.y + 50, p.w / 2 - 10, p.h - 60, 8);
    ctx.fillStyle = colors.scrim;
    ctx.globalAlpha = 0.5;
    ctx.fill();
    ctx.globalAlpha = 1;
    ctx.fillStyle = colors.onSurface;
    ctx.fillText("scrim 0.5", p.x + p.w / 2 + (p.w / 2 - 10) / 2, p.y + 50 + (p.h - 60) / 2);
    p = cell(1, 1);
    rr(ctx, p.x, p.y, p.w, p.h, 12);
    ctx.fillStyle = colors.inverseSurface;
    ctx.fill();
    ctx.fillStyle = colors.inverseOnSurface;
    ctx.font = "bold 11px sans-serif";
    ctx.textAlign = "left";
    ctx.textBaseline = "top";
    ctx.fillText("inverseSurface", p.x + 10, p.y + 8);
    ctx.font = "11px sans-serif";
    ctx.fillText("Lorem ipsum dolor sit amet", p.x + 10, p.y + 26);
    rr(ctx, p.x + 10, p.y + p.h - 32, p.w - 20, 24, 12);
    ctx.fillStyle = colors.inversePrimary;
    ctx.fill();
    ctx.fillStyle = colors.onPrimaryContainer;
    ctx.textAlign = "center";
    ctx.textBaseline = "middle";
    ctx.font = "12px sans-serif";
    ctx.fillText("inversePrimary", p.x + p.w / 2, p.y + p.h - 20);
    p = cell(2, 1);
    rr(ctx, p.x, p.y, p.w, p.h, 12);
    ctx.fillStyle = colors.background;
    ctx.fill();
    rr(ctx, p.x, p.y, p.w, p.h, 12);
    ctx.strokeStyle = colors.outline;
    ctx.lineWidth = 1;
    ctx.stroke();
    ctx.fillStyle = colors.onBackground;
    ctx.font = "bold 11px sans-serif";
    ctx.textAlign = "left";
    ctx.textBaseline = "top";
    ctx.fillText("1px outlined background", p.x + 10, p.y + 8);
    ctx.font = "11px sans-serif";
    ctx.fillText("Lorem ipsum dolor sit amet", p.x + 10, p.y + 26);
    ctx.fillStyle = colors.surfaceTint;
    ctx.globalAlpha = 0.1;
    ctx.beginPath();
    rr(ctx, p.x + 10, p.y + p.h - 32, p.w - 20, 24, 12);
    ctx.fill();
    ctx.globalAlpha = 1;
    ctx.fillStyle = colors.surfaceTint;
    ctx.textAlign = "center";
    ctx.textBaseline = "middle";
    ctx.font = "11px sans-serif";
    ctx.fillText("surfaceTint", p.x + p.w / 2, p.y + p.h - 20);
    p = cell(3, 1);
    rr(ctx, p.x, p.y, p.w, p.h, 12);
    ctx.fillStyle = colors.surfaceDim;
    ctx.fill();
    ctx.fillStyle = colors.onSurface;
    ctx.font = "bold 11px sans-serif";
    ctx.textAlign = "left";
    ctx.textBaseline = "top";
    ctx.fillText("surfaceDim", p.x + 10, p.y + 8);
    ctx.font = "11px sans-serif";
    ctx.fillText("Lorem ipsum dolor sit amet", p.x + 10, p.y + 26);
    rr(ctx, p.x + 10, p.y + p.h - 32, p.w - 20, 24, 12);
    ctx.fillStyle = colors.surfaceBright;
    ctx.fill();
    ctx.fillStyle = colors.onSurface;
    ctx.textAlign = "center";
    ctx.textBaseline = "middle";
    ctx.font = "12px sans-serif";
    ctx.fillText("surfaceBright", p.x + p.w / 2, p.y + p.h - 20);
    p = cell(0, 2, 2, 1);
    rr(ctx, p.x, p.y, p.w, p.h, 12);
    ctx.fillStyle = colors.surfaceContainerLowest;
    ctx.fill();
    ctx.fillStyle = colors.onSurfaceVariant;
    ctx.font = "bold 11px sans-serif";
    ctx.textAlign = "left";
    ctx.textBaseline = "top";
    ctx.fillText("surfaceContainerLowest", p.x + 10, p.y + 8);
    const barH = (p.h - 48) / 4;
    const bars = [
      { c: colors.surfaceContainerLow, t: "surfaceContainerLow" },
      { c: colors.surfaceContainer, t: "surfaceContainer" },
      { c: colors.surfaceContainerHigh, t: "surfaceContainerHigh" },
      { c: colors.surfaceContainerHighest, t: "surfaceContainerHighest" }
    ];
    bars.forEach((b, i) => {
      const by = p.y + 28 + i * (barH + 4);
      rr(ctx, p.x + 10, by, p.w - 20, barH, 6);
      ctx.fillStyle = b.c;
      ctx.fill();
      ctx.fillStyle = colors.onSurfaceVariant;
      ctx.textAlign = "left";
      ctx.textBaseline = "middle";
      ctx.font = "11px sans-serif";
      ctx.fillText(b.t, p.x + 20, by + barH / 2);
    });
    p = cell(2, 2);
    rr(ctx, p.x, p.y, p.w, p.h, 12);
    ctx.fillStyle = colors.surfaceContainer;
    ctx.fill();
    rr(ctx, p.x, p.y, p.w, p.h, 12);
    ctx.strokeStyle = colors.outline;
    ctx.lineWidth = 2;
    ctx.stroke();
    ctx.fillStyle = colors.onSurface;
    ctx.font = "bold 11px sans-serif";
    ctx.textAlign = "left";
    ctx.textBaseline = "top";
    ctx.fillText("2px outlined surfaceContainer", p.x + 10, p.y + 8);
    ctx.font = "11px sans-serif";
    ctx.fillText("Lorem ipsum dolor sit amet", p.x + 10, p.y + 26);
    ctx.strokeStyle = colors.outlineVariant;
    ctx.lineWidth = 1;
    ctx.beginPath();
    ctx.moveTo(p.x + 10, p.y + p.h / 2);
    ctx.lineTo(p.x + p.w - 10, p.y + p.h / 2);
    ctx.stroke();
    ctx.fillStyle = colors.onSurfaceVariant;
    ctx.textAlign = "center";
    ctx.textBaseline = "middle";
    ctx.font = "11px sans-serif";
    ctx.fillText("outlineVariant", p.x + p.w / 2, p.y + p.h / 2 + 12);
    p = cell(3, 2);
    rr(ctx, p.x, p.y, p.w, p.h, 12);
    ctx.fillStyle = colors.surface;
    ctx.fill();
    ctx.fillStyle = colors.onSurface;
    ctx.font = "bold 11px sans-serif";
    ctx.textAlign = "left";
    ctx.textBaseline = "top";
    ctx.fillText("surface + scrim", p.x + 10, p.y + 8);
    ctx.font = "11px sans-serif";
    ctx.fillText("Lorem ipsum dolor sit amet", p.x + 10, p.y + 26);
    rr(ctx, p.x + 10, p.y + p.h - 60, p.w - 20, 50, 8);
    ctx.fillStyle = colors.scrim;
    ctx.globalAlpha = 0.5;
    ctx.fill();
    ctx.globalAlpha = 1;
    ctx.fillStyle = colors.onSurface;
    ctx.textAlign = "center";
    ctx.textBaseline = "middle";
    ctx.font = "11px sans-serif";
    ctx.fillText("scrim 0.5", p.x + p.w / 2, p.y + p.h - 35);
  }

  // src/windows/KeyInfoWindow.jsx
  var dom = void 0;
  var activeKey = void 0;
  function keyInfoWindowContents() {
    dom = /* @__PURE__ */ ui_default.quickh("div", { style: "width: 400px; max-height: 700px; overflow: scroll; padding: 8px;" });
    return dom;
  }
  function displayKeyInfo(keyInfo) {
    WindowWrapper_default.spawn(KeyInfoWindow);
    activeKey = keyInfo;
    workcanvas_default.previewSelector(keyInfo.selectors[keyInfo.selectors.length - 1]);
    const key = activeKey.key;
    dom.replaceChildren(/* @__PURE__ */ ui_default.quickh("div", null, /* @__PURE__ */ ui_default.quickh("section", { className: "key-info-section" }, /* @__PURE__ */ ui_default.quickh("h2", null, "Key info"), /* @__PURE__ */ ui_default.quickh("div", null, /* @__PURE__ */ ui_default.quickh("div", { className: "key-info-detail-item" }, /* @__PURE__ */ ui_default.quickh("span", { className: "key-info-detail-label" }, "Visual style"), /* @__PURE__ */ ui_default.quickh("span", { className: "key-info-detail-value" }, key.visualStyle)), /* @__PURE__ */ ui_default.quickh("div", { className: "key-info-detail-item" }, /* @__PURE__ */ ui_default.quickh("span", { className: "key-info-detail-label" }, "Row"), /* @__PURE__ */ ui_default.quickh("span", { className: "key-info-detail-value" }, key.row)), /* @__PURE__ */ ui_default.quickh("div", { className: "key-info-detail-item" }, /* @__PURE__ */ ui_default.quickh("span", { className: "key-info-detail-label" }, "Column"), /* @__PURE__ */ ui_default.quickh("span", { className: "key-info-detail-value" }, key.column)), /* @__PURE__ */ ui_default.quickh("div", { className: "key-info-detail-item" }, /* @__PURE__ */ ui_default.quickh("span", { className: "key-info-detail-label" }, "Label"), /* @__PURE__ */ ui_default.quickh("span", { className: "key-info-detail-value" }, key.label)), /* @__PURE__ */ ui_default.quickh("div", { className: "key-info-detail-item" }, /* @__PURE__ */ ui_default.quickh("span", { className: "key-info-detail-label" }, "Icon"), /* @__PURE__ */ ui_default.quickh("span", { className: "key-info-detail-value" }, key.iconId)), /* @__PURE__ */ ui_default.quickh("div", { className: "key-info-detail-item" }, /* @__PURE__ */ ui_default.quickh("span", { className: "key-info-detail-label" }, "Code"), /* @__PURE__ */ ui_default.quickh("span", { className: "key-info-detail-value" }, key.code)))), /* @__PURE__ */ ui_default.quickh("section", { className: "key-info-section" }, /* @__PURE__ */ ui_default.quickh("h2", null, "Matched background matchrules"), /* @__PURE__ */ ui_default.quickh("p", { className: "key-info-hint" }, activeKey.bgMatches.length > 1 ? "Only first one per layer applies" : activeKey.bgMatches.length > 0 ? "" : "No matchrules match this key."), /* @__PURE__ */ ui_default.quickh("div", { className: "file-list" }, activeKey.bgMatches.map((v) => /* @__PURE__ */ ui_default.quickh("div", { className: "file compact" }, /* @__PURE__ */ ui_default.quickh("img", { src: assets_default.store[v.asset].runtime.preview }), /* @__PURE__ */ ui_default.quickh("p", null, v.selector))))), /* @__PURE__ */ ui_default.quickh("section", { className: "key-info-section" }, /* @__PURE__ */ ui_default.quickh("h2", null, "Matched icon matchrules"), /* @__PURE__ */ ui_default.quickh("p", { className: "key-info-hint" }, activeKey.iconMatches.length > 1 ? "Only first one applies" : activeKey.iconMatches.length > 0 ? "" : "No matchrules match this key."), /* @__PURE__ */ ui_default.quickh("div", { className: "file-list" }, activeKey.iconMatches.map((v) => /* @__PURE__ */ ui_default.quickh("div", { className: "file compact" }, /* @__PURE__ */ ui_default.quickh("img", { src: assets_default.store[v.asset].runtime.preview }), /* @__PURE__ */ ui_default.quickh("p", null, v.selector))))), /* @__PURE__ */ ui_default.quickh("section", { className: "key-info-section" }, /* @__PURE__ */ ui_default.quickh("h2", null, "Color sources"), /* @__PURE__ */ ui_default.quickh("div", null, /* @__PURE__ */ ui_default.quickh("div", { className: "key-info-detail-item" }, /* @__PURE__ */ ui_default.quickh("span", { className: "key-info-detail-label" }, "Background"), /* @__PURE__ */ ui_default.quickh("span", { className: "key-info-detail-value" }, activeKey.background)), /* @__PURE__ */ ui_default.quickh("div", { className: "key-info-detail-item" }, /* @__PURE__ */ ui_default.quickh("span", { className: "key-info-detail-label" }, "Foreground"), /* @__PURE__ */ ui_default.quickh("span", { className: "key-info-detail-value" }, activeKey.foreground)), activeKey.backgroundAsset ? /* @__PURE__ */ ui_default.quickh("button", { onclick: () => {
      workcanvas_default.editAsset(activeKey.backgroundAsset);
      workcanvas_default.previewSelector("");
      WindowWrapper_default.close(KeyInfoWindow);
    } }, "Edit asset") : void 0)), /* @__PURE__ */ ui_default.quickh("section", { className: "key-info-section" }, /* @__PURE__ */ ui_default.quickh("h2", null, "Add matchrule?"), /* @__PURE__ */ ui_default.quickh("p", { className: "key-info-hint" }, "There are a lot of possible matchrules, these are just a few examples. You can remix them after adding."), /* @__PURE__ */ ui_default.quickh("div", { className: "file-list" }, activeKey.selectors.map((v) => /* @__PURE__ */ ui_default.quickh(
      "div",
      {
        className: "file compact selectable",
        onmouseenter: () => workcanvas_default.previewSelector(v),
        onmouseleave: () => workcanvas_default.previewSelector(""),
        onclick: () => {
          const kind = v.includes("icon") ? "icon" : "background";
          insertNewMatchrule(kind, 0, v);
          workcanvas_default.previewSelector("");
          WindowWrapper_default.close(KeyInfoWindow);
        }
      },
      /* @__PURE__ */ ui_default.quickh("p", null, v),
      /* @__PURE__ */ ui_default.quickh("div", { style: "flex:1" }),
      ui_default.iconEl("plus")
    ))))));
  }
  var KeyInfoWindow = {
    name: "Inspect Key",
    persist: true,
    contents: keyInfoWindowContents
  };

  // src/panels/workcanvas.jsx
  function makeMaterialTabObject() {
    const result = {
      tab: "material",
      name: "Color Preview",
      off: new OffscreenCanvas(1200, 500),
      canClose: false
    };
    return result;
  }
  function makeKeyboardTabObject(name, layout) {
    const result = {
      tab: "keyboard",
      name,
      layout,
      off: new OffscreenCanvas(1, 1),
      canClose: false
    };
    result.ctx = result.off.getContext("2d");
    return result;
  }
  var WorkCanvas = {
    ev: event_default.makeEventBus(),
    build: makeWorkCanvas,
    currentTab: 0,
    tabs: [],
    //[],
    grid: true,
    zoom: 1,
    pan: [0, 0],
    resetZoom,
    toggleGrid,
    increaseZoom: zoom,
    editAsset,
    changeAdjustTo,
    update: updateWorkCanvas,
    reset: () => {
      WorkCanvas.tabs = [];
      setCurrentTab(0);
      WorkCanvas.zoom = 1;
      WorkCanvas.pan = [0, 0];
    },
    addDefaultTabs: () => {
      WorkCanvas.tabs.push(makeKeyboardTabObject("QWERTY", layouts_default["QWERTY"]));
      WorkCanvas.tabs.push(makeKeyboardTabObject("Landscape", layouts_default["Landscape QWERTY Split"]));
      WorkCanvas.tabs.push(makeKeyboardTabObject("Japanese", layouts_default["Japanese 12-Key"]));
      WorkCanvas.tabs.push(makeKeyboardTabObject("Symbols", layouts_default.Symbols));
      WorkCanvas.tabs.push(makeKeyboardTabObject("Numpad", layouts_default.Numpad));
      WorkCanvas.tabs.push(makeKeyboardTabObject("Phone", layouts_default.Phone));
      WorkCanvas.tabs.push(makeMaterialTabObject());
      updateTabButtons();
      refreshCanvas("default");
    },
    selectorBeingPreviewed: "",
    previewSelector: (to) => {
      if (to.trim() === WorkCanvas.selectorBeingPreviewed) return;
      WorkCanvas.selectorBeingPreviewed = to.trim();
      refreshCanvas("selector preview");
    },
    copy: () => {
      const tab = getCurrentTabObj();
      if (!tab) return;
      if (!tab.off) return;
      tab.off.convertToBlob({ type: "image/png" }).then((blob) => {
        navigator.clipboard.write([new ClipboardItem({ "image/png": blob })]).then(() => {
          console.log("Copied");
        });
      });
    }
  };
  function getCurrentTabObj() {
    const tab = WorkCanvas.currentTab;
    if (tab >= 0 && tab < WorkCanvas.tabs.length) {
      return WorkCanvas.tabs[tab];
    } else {
      return null;
    }
  }
  function getCurrentAsset() {
    const tab = getCurrentTabObj();
    if (tab === null) return null;
    const name = tab.assetFname;
    if (name === void 0) return null;
    const obj = assets_default.store[name];
    if (obj === void 0) return null;
    return obj;
  }
  function setCurrentTab(i) {
    WorkCanvas.selectorBeingPreviewed = "";
    const oldObj = getCurrentTabObj();
    if (oldObj !== null) {
      oldObj.zoom = WorkCanvas.zoom;
      oldObj.pan = [...WorkCanvas.pan];
    }
    WorkCanvas.currentTab = i;
    const newObj = getCurrentTabObj();
    if (newObj !== null) {
      WorkCanvas.zoom = newObj.zoom ?? 1;
      WorkCanvas.pan = newObj.pan ?? [0, 0];
      state_default.setCurrentEditingAsset(newObj.assetFname);
    } else {
      state_default.setCurrentEditingAsset(void 0);
    }
    updateTabButtons();
  }
  function editAsset(fname) {
    const existingTab = WorkCanvas.tabs.filter((v) => v.assetFname === fname);
    if (existingTab.length !== 0) {
      setCurrentTab(WorkCanvas.tabs.indexOf(existingTab[0]));
      TabbedPanels.config.setTab("Asset");
      return;
    }
    const asset = assets_default.store[fname];
    const obj = {
      tab: "asset",
      name: asset.meta.name,
      off: asset.runtime.img,
      assetFname: fname,
      onImgLoaded: (fname2) => {
        if (fname2 === fname) {
          obj.off = assets_default.store[fname]?.runtime?.img;
          delete obj.offtex;
          refreshCanvas("img loaded");
        }
      }
    };
    WorkCanvas.tabs.push(obj);
    setCurrentTab(WorkCanvas.tabs.length - 1);
    state_default.ev.listen(assets_default.EV_IMG_LOADED, obj.onImgLoaded);
    TabbedPanels.config.setTab("Asset");
  }
  function updateWorkCanvas() {
  }
  function deepEqual(obj1, obj2) {
    if (obj1 === obj2)
      return true;
    if (isPrimitive(obj1) && isPrimitive(obj2))
      return obj1 === obj2;
    if (Object.keys(obj1).length !== Object.keys(obj2).length)
      return false;
    for (let key in obj1) {
      if (!(key in obj2)) return false;
      if (!deepEqual(obj1[key], obj2[key])) return false;
    }
    return true;
  }
  function isPrimitive(obj) {
    return obj !== Object(obj);
  }
  function refreshCanvas(reason) {
    const gl = WorkCanvas.ctx;
    const w = WorkCanvas.el.width;
    const h = WorkCanvas.el.height;
    const tab = getCurrentTabObj();
    if (tab === null || tab.tab === "asset" && tab.off === void 0) {
      gl.viewport(0, 0, w, h);
      gl.clearColor(0.062, 0.062, 0.062, 1);
      gl.clear(gl.COLOR_BUFFER_BIT);
      return;
    }
    if (tab.offtex === void 0) {
      tab.offtex = gl.createTexture();
      gl.bindTexture(gl.TEXTURE_2D, tab.offtex);
      gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, tab.off);
    }
    if (WorkCanvas.prog === void 0) {
      const compile = (kind, src) => {
        const shader = gl.createShader(kind);
        gl.shaderSource(shader, src);
        gl.compileShader(shader);
        return shader;
      };
      const prog = gl.createProgram();
      gl.attachShader(prog, compile(gl.VERTEX_SHADER, `
		attribute vec2 a;
		varying vec2 vUV;
		void main(){
		  gl_Position=vec4(a,0,1);
		  vUV=(a+1.)*.5;
		  vUV.y = 1.-vUV.y;
		}`));
      gl.attachShader(prog, compile(gl.FRAGMENT_SHADER, `
		precision highp float;
		uniform sampler2D tex;
		uniform sampler2D tex6;
		uniform vec3 uTex6OffsetScaleAlpha;
		uniform vec2 px;
		varying vec2 vUV;
		uniform vec2 uCanvasSize, uOffSize;
		uniform vec2 uScale, uTrans;
		uniform vec2 uMajorStart, uMajorEnd;
		uniform vec3 uMajorColor;
		uniform vec2 uMinorStart;
		uniform bool uGrid;
		void main(){
		  highp vec2 uv=vUV;

		  uv = uv * (uCanvasSize/uOffSize);
		  uv = uv + (1.0/2.0) - (uCanvasSize/uOffSize/2.0);
		  uv = (uv - 0.5) * uScale + 0.5 + uTrans;// / (uCanvasSize/uOffSize);
		  uv += 0.5 / uOffSize;

		  vec2 pixel = floor((vUV * uCanvasSize + uTrans / uScale * uOffSize) / 4.0);
		  float isDark = mod(pixel.x + pixel.y, 2.0);
		  float gc = mix(0.15, 1.0-0.15, isDark);
		  
		  if(uv.x>=0.0 && uv.y>=0.0 && uv.x<=1.0 && uv.y<=1.0) {
			gl_FragColor=texture2D(tex,uv);
			
			if(uGrid && uScale.x < 0.075) {
				vec2 pixMod = mod(uv * uOffSize, 1.0);
				//vec2 pixModC = mod(vUV * uCanvasSize + uTrans / uScale * uOffSize, 10.0) / 10.0;

				if(pixMod.x < uScale.x || pixMod.y < uScale.y) {
					gl_FragColor = vec4(gc, gc, gc, 1.0);
				}
			}
			
			vec2 gc = vUV * uCanvasSize / 8.0;
			float component = 0.8 + 0.15 * mod(floor(gc.x) + floor(gc.y), 2.0);
			gl_FragColor = mix(gl_FragColor, vec4(component, component, component, 1.0), 1.0-gl_FragColor.a);
		  } else {
			gl_FragColor=vec4(0.062, 0.062, 0.062, 1.0);
		  }

		  vec2 uv6 = (uv - uTex6OffsetScaleAlpha.x) / uTex6OffsetScaleAlpha.y;
		  if(uTex6OffsetScaleAlpha.y > 0.0 && uv6.x >= 0.0 && uv6.y >= 0.0 && uv6.x <= 1.0 && uv6.y <= 1.0) {
			vec4 col6 = texture2D(tex6, uv6);
			gl_FragColor = mix(gl_FragColor, vec4(col6.xyz, 1.0), col6.a * uTex6OffsetScaleAlpha.z);
		  }
		
		  vec4 majorColor = vec4(uMajorColor.xyz * gc, 1.0);
		  vec4 minorColor = vec4(gc, gc, gc, 1.0);

		  vec2 majorStartOffset = (uv - uMajorStart) * uOffSize;
		  vec2 majorEndOffset = (uv - uMajorEnd) * uOffSize;
		  vec2 minorStartOffset = (uv - uMinorStart) * uOffSize;

		  if(uMajorStart.x > -10.0)
		  if(
		  		(majorStartOffset.x > 0.0 && majorStartOffset.x < uScale.x) ||
				(majorEndOffset.x > 0.0 && majorEndOffset.x < uScale.x) ||
				(majorStartOffset.y > 0.0 && majorStartOffset.y < uScale.y) ||
				(majorEndOffset.y > 0.0 && majorEndOffset.y < uScale.y)
		  ) {
		 	  gl_FragColor = majorColor;
		  }

		  if(uMinorStart.x > -10.0)
		  if(
		  		(minorStartOffset.x > 0.0 && minorStartOffset.x < uScale.x) ||
				(minorStartOffset.y > 0.0 && minorStartOffset.y < uScale.y)
		  ) {
		 	  gl_FragColor = mix(gl_FragColor, minorColor, 0.5);
		  }

		}`));
      gl.linkProgram(prog);
      gl.useProgram(prog);
      WorkCanvas.prog = prog;
      WorkCanvas.u = {};
      ["tex", "tex6", "uTex6OffsetScaleAlpha", "uCanvasSize", "uOffSize", "uScale", "uTrans", "uGrid", "uMajorStart", "uMajorEnd", "uMajorColor", "uMinorStart"].forEach((v) => {
        WorkCanvas.u[v] = gl.getUniformLocation(prog, v);
      });
    }
    if (WorkCanvas.quad === void 0) {
      gl.bindBuffer(gl.ARRAY_BUFFER, gl.createBuffer());
      gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([1, 1, -1, 1, -1, -1, -1, -1, 1, -1, 1, 1]), gl.STATIC_DRAW);
      gl.enableVertexAttribArray(0);
      gl.vertexAttribPointer(0, 2, gl.FLOAT, false, 0, 0);
      WorkCanvas.quad = true;
    }
    let needsRender = reason !== "control" && reason !== "resize" && reason !== "mousemoved";
    if (tab.tab === "keyboard") {
      if (tab.render === void 0) {
        tab.render = initRenderContext(() => {
          WorkCanvas.ev.emit("refresh", "renderer");
        });
        needsRender = true;
      }
      if (needsRender && state_default.isProjectLoaded) {
        updateRenderContext(tab.render, assets_default, tab.ctx, tab.off, state_default.theme, tab.layout);
        drawRenderContext(tab.render, tab.ctx, tab.off, tab.layout, WorkCanvas.selectorBeingPreviewed);
        console.log("needs render", reason);
      }
    } else if (tab.tab === "material") {
      if (tab.ctx === void 0) tab.ctx = tab.off.getContext("2d");
      drawMaterialColorDemo(state_default.theme.colors, tab.ctx, tab.off.width, tab.off.height);
    }
    gl.uniform2f(WorkCanvas.u.uMajorStart, -20, -2);
    gl.uniform2f(WorkCanvas.u.uMajorEnd, -20, -2);
    gl.uniform2f(WorkCanvas.u.uMinorStart, -20, -2);
    if (tab.tab === "asset" && tab.assetFname !== void 0 && assets_default.store[tab.assetFname] !== void 0 && assets_default.store[tab.assetFname].data[cropTargetProperty] !== void 0) {
      const obj2 = assets_default.store[tab.assetFname];
      const colors = {
        "slicing": [1, 0, 0],
        "padding": [0, 0, 1],
        "cropping": [0, 1, 0],
        "gap": [1, 0, 1]
      };
      const color = colors[cropTargetProperty] ?? [0, 1, 1];
      gl.uniform3f(WorkCanvas.u.uMajorColor, color[0], color[1], color[2]);
      const rect = obj2.data[cropTargetProperty];
      const rect2 = transformCropRect(rect);
      gl.uniform2f(WorkCanvas.u.uMajorStart, rect2.left, rect2.top);
      gl.uniform2f(WorkCanvas.u.uMajorEnd, rect2.right, rect2.bottom);
      if (reason === "mousemoved")
        gl.uniform2f(WorkCanvas.u.uMinorStart, WorkCanvas.mouseNorm?.[0] ?? -20, WorkCanvas.mouseNorm?.[1] ?? -20);
    }
    gl.viewport(0, 0, w, h);
    gl.clearColor(1, 0, 1, 1);
    gl.clear(gl.COLOR_BUFFER_BIT);
    const scale = 1 / WorkCanvas.zoom;
    const panX = WorkCanvas.pan[0];
    const panY = WorkCanvas.pan[1];
    gl.activeTexture(gl.TEXTURE0);
    gl.bindTexture(gl.TEXTURE_2D, tab.offtex);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, scale < 0.25 ? gl.NEAREST : gl.LINEAR);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, tab.off);
    gl.uniform1i(WorkCanvas.u.tex, 0);
    gl.uniform1i(WorkCanvas.u.uGrid, WorkCanvas.grid ? 1 : 0);
    gl.uniform3f(WorkCanvas.u.uTex6OffsetScaleAlpha, 0, 0, 0);
    const obj = getCurrentAsset();
    if (obj && obj.meta.kind === "background" && WorkCanvas.zoom < 1.5) {
      const canSkipReRender = tab.tex6 !== void 0 && tab.tex6data !== void 0 && deepEqual(obj.data, tab.tex6data);
      if (!canSkipReRender) {
        tab.tex6 = document.createElement("canvas");
        tab.tex6.width = tab.off.width * 6;
        tab.tex6.height = tab.off.height * 6;
        const ctx = tab.tex6.getContext("2d");
        ctx.clearRect(0, 0, tab.off.width * 6, tab.off.height * 6);
        const ninepatch = createNinePatch(state_default.theme, obj, obj.data.targetDensity);
        drawNinePatch(ctx, ninepatch, tab.off.width, 0, tab.off.width * 5, tab.off.height);
        drawNinePatch(ctx, ninepatch, 0, tab.off.height, tab.off.width, tab.off.height * 5);
        drawNinePatch(ctx, ninepatch, tab.off.width, tab.off.height, tab.off.width * 5, tab.off.height * 5);
        ctx.textAlign = "center";
        ctx.textBaseline = "middle";
        ctx.font = `${tab.off.height * 0.25}px theme-font`;
        ctx.fillStyle = getEffectiveForegroundTint(state_default.theme, obj);
        ctx.fillText("9-slice stretch preview", tab.off.width * 3.5, tab.off.height * 0.5);
        ctx.fillText("Tall", tab.off.width * 0.5, tab.off.height * 3.5);
        ctx.fillText("Big and wide", tab.off.width * 3.5, tab.off.height * 3.5);
        tab.tex6data = structuredClone(obj.data);
      }
      tab.offtex6 = tab.offtex6 ?? gl.createTexture();
      gl.activeTexture(gl.TEXTURE1);
      gl.bindTexture(gl.TEXTURE_2D, tab.offtex6);
      gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, tab.tex6);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
      gl.uniform1i(WorkCanvas.u.tex6, 1);
      const alpha = clamp((1.5 - WorkCanvas.zoom) * 1.75, 0, 1);
      gl.uniform3f(WorkCanvas.u.uTex6OffsetScaleAlpha, 0, 6, alpha);
    }
    gl.uniform2f(WorkCanvas.u.uScale, scale, scale);
    gl.uniform2f(WorkCanvas.u.uTrans, panX, panY);
    gl.uniform2f(WorkCanvas.u.uCanvasSize, w, h);
    gl.uniform2f(WorkCanvas.u.uOffSize, tab.off.width, tab.off.height);
    gl.drawArrays(gl.TRIANGLES, 0, 6);
    ui_default.id.wcZoomPercent.innerText = Math.round(WorkCanvas.zoom * 100) + "%";
    ui_default.id.wcGridToggle.className = WorkCanvas.grid ? "active" : "inactive";
  }
  function closeTab(idx) {
    const tab = WorkCanvas.tabs[idx];
    if (tab.onImgLoaded !== void 0) {
      state_default.ev.unlisten(assets_default.EV_IMG_LOADED, tab.onImgLoaded);
    }
    WorkCanvas.tabs.splice(idx, 1);
    if (WorkCanvas.currentTab === idx && idx > 0) {
      setCurrentTab(WorkCanvas.currentTab - 1);
    }
    updateTabButtons();
  }
  function updateTabButtons() {
    const el = ui_default.id.wcTabSwitcher;
    el.replaceChildren(...WorkCanvas.tabs.map((v, i) => {
      const active = WorkCanvas.currentTab === i;
      const className = "tabbutton " + (active ? "active" : "");
      return /* @__PURE__ */ ui_default.quickh("div", { className, onclick: (_e) => {
        setCurrentTab(i);
      } }, v.assetFname ? assets_default.store[v.assetFname].meta.name : v.name, " ", active && v.canClose !== false && /* @__PURE__ */ ui_default.quickh("button", { onclick: (e) => {
        e.stopPropagation();
        closeTab(i);
      } }, ui_default.iconEl("xmark")));
    }));
    if (WorkCanvas.el) WorkCanvas.ev.emit("refresh", "tab");
  }
  function clamp(v, m, M) {
    return Math.min(M, Math.max(m, v));
  }
  function zoom(value) {
    if (value == 0) return;
    const minZoom = 0.1;
    const maxZoom = Math.min(WorkCanvas.el.width, WorkCanvas.el.height) / 3;
    let scale = Math.pow(1.1, Math.abs(value));
    if (value > 0) scale = 1 / scale;
    let newZoom = clamp(WorkCanvas.zoom * scale, minZoom, maxZoom);
    const snappableValues = [0.5, 1, 2, 5, 10, 20, 50, 100];
    for (let z2 of snappableValues) {
      if (WorkCanvas.zoom < z2 && newZoom > z2 || WorkCanvas.zoom > z2 && newZoom < z2) {
        newZoom = z2;
        break;
      }
    }
    WorkCanvas.zoom = newZoom;
    WorkCanvas.ev.emit("refresh", "control");
  }
  function resetZoom() {
    WorkCanvas.pan = [0, 0];
    WorkCanvas.zoom = 1;
    WorkCanvas.ev.emit("refresh", "refresh");
  }
  function toggleGrid() {
    WorkCanvas.grid = !WorkCanvas.grid;
    WorkCanvas.ev.emit("refresh", "control");
  }
  var panPrevX = -1;
  var panPrevY = -1;
  function pointerPan(ev, mode) {
    if (mode === 0) {
      panPrevX = ev.clientX;
      panPrevY = ev.clientY;
    } else if (mode === 2) {
      panPrevX = -1;
      panPrevY = -1;
    } else if (panPrevX != -1 && panPrevY != -1) {
      const tab = getCurrentTabObj();
      if (tab === null) return;
      const off = tab.off;
      if (off === void 0 || off.width == 1) return;
      const deltaX = (ev.clientX - panPrevX) / off.width / WorkCanvas.zoom;
      const deltaY = (ev.clientY - panPrevY) / off.height / WorkCanvas.zoom;
      panPrevX = ev.clientX;
      panPrevY = ev.clientY;
      WorkCanvas.pan = [
        clamp(WorkCanvas.pan[0] - deltaX, -1, 1),
        clamp(WorkCanvas.pan[1] - deltaY, -1, 1)
      ];
      WorkCanvas.ev.emit("refresh", "control");
    }
  }
  var zoomStartZoom = void 0;
  var zoomStartX = -1;
  var zoomStartY = -1;
  function pointerZoom(ev, mode) {
    if (mode === 0) {
      zoomStartX = ev.clientX;
      zoomStartY = ev.clientY;
      zoomStartZoom = WorkCanvas.zoom;
    } else if (mode === 2) {
      zoomStartX = -1;
      zoomStartY = -1;
    } else if (zoomStartX != -1 && zoomStartY != -1) {
      const tab = getCurrentTabObj();
      if (tab === null) return;
      const off = tab.off;
      if (off === void 0 || off.width == 1) return;
      const deltaY = (ev.clientY - zoomStartY) / off.height;
      const delta = deltaY;
      WorkCanvas.zoom = zoomStartZoom * (1 + delta);
      WorkCanvas.ev.emit("refresh", "control");
    }
  }
  function eventToNormXY(ev) {
    const tab = getCurrentTabObj();
    if (tab === null) return null;
    const subcanvasWidth = tab.off.width * WorkCanvas.zoom;
    const subcanvasHeight = tab.off.height * WorkCanvas.zoom;
    const workCanvasRect = WorkCanvas.el.getBoundingClientRect();
    const x = ev.clientX - workCanvasRect.left;
    const y = ev.clientY - workCanvasRect.top;
    const subcanvasLeft = workCanvasRect.width / 2 - subcanvasWidth * (WorkCanvas.pan[0] + 0.5);
    const subcanvasTop = workCanvasRect.height / 2 - subcanvasHeight * (WorkCanvas.pan[1] + 0.5);
    const normX = (x - subcanvasLeft) / subcanvasWidth;
    const normY = (y - subcanvasTop) / subcanvasHeight;
    return [normX, normY];
  }
  function pointerInteract(ev, mode) {
    const tab = getCurrentTabObj();
    if (tab !== null && tab.render !== void 0) {
      const [x, y] = eventToNormXY(ev);
      tab.render.onmouseup();
      if (mode !== 2) {
        tab.render.onmousedown(x, y);
      }
    }
  }
  var cropTargetProperty = "slicing";
  function changeAdjustTo(to) {
    cropTargetProperty = to;
    tools_default.setTool("crop");
    refreshCanvas("adjustChanged");
  }
  function getXYGapRatio() {
    const obj = getCurrentAsset();
    if (!obj) return void 0;
    const xGapDp = 4;
    const yGapDp = 8;
    const xGapPx = xGapDp * (obj.data.targetDensity / 160);
    const yGapPx = yGapDp * (obj.data.targetDensity / 160);
    const xGapRatio = xGapPx / obj.runtime.img.width;
    const yGapRatio = yGapPx / obj.runtime.img.height;
    return [xGapRatio, yGapRatio];
  }
  function transformCropRect(rect, inverse) {
    const rect2 = { ...rect };
    if (inverse !== true) {
      if (cropTargetProperty === "padding") {
        rect2.right = 1 - rect2.right;
        rect2.bottom = 1 - rect2.bottom;
      } else if (cropTargetProperty === "gap") {
        const [xg, yg] = getXYGapRatio();
        rect2.left = -xg * rect2.left;
        rect2.top = -yg * rect2.top;
        rect2.right = 1 + xg * rect2.right;
        rect2.bottom = 1 + yg * rect2.bottom;
      }
    } else {
      if (cropTargetProperty === "padding") {
        rect2.right = 1 - rect2.right;
        rect2.bottom = 1 - rect2.bottom;
      } else if (cropTargetProperty === "gap") {
        const [xg, yg] = getXYGapRatio();
        rect2.left = rect2.left / -xg;
        rect2.top = rect2.top / -yg;
        rect2.right = (rect2.right - 1) / xg;
        rect2.bottom = (rect2.bottom - 1) / yg;
      }
    }
    return rect2;
  }
  function isInRangeForActiveCrop(norm) {
    if (cropTargetProperty !== "gap") {
      return !(norm[0] < -0.25 || norm[0] > 1.25 || norm[1] < -0.25 || norm[1] > 1.25);
    } else {
      return true;
    }
  }
  var cropStart = void 0;
  var cropAsset = void 0;
  var cropAssetCopy = void 0;
  var updatedCrop = false;
  function pointerCrop(ev, mode) {
    if (mode === 0) {
      const asset = getCurrentAsset();
      if (asset === null) return;
      if (asset.data?.[cropTargetProperty]?.left === void 0) return;
      const start = eventToNormXY(ev);
      if (!isInRangeForActiveCrop(start)) return;
      cropAsset = asset;
      cropAssetCopy = structuredClone(asset.data);
      cropStart = start;
      updatedCrop = false;
    } else if (cropStart !== void 0) {
      const cropEnd = eventToNormXY(ev);
      if (cropStart[0] === cropEnd[0] && cropStart[1] === cropEnd[1]) return;
      cropAsset.data[cropTargetProperty].left = Math.min(cropStart[0], cropEnd[0]);
      cropAsset.data[cropTargetProperty].top = Math.min(cropStart[1], cropEnd[1]);
      cropAsset.data[cropTargetProperty].right = Math.max(cropStart[0], cropEnd[0]);
      cropAsset.data[cropTargetProperty].bottom = Math.max(cropStart[1], cropEnd[1]);
      cropAsset.data[cropTargetProperty] = transformCropRect(cropAsset.data[cropTargetProperty], true);
      const needClamping = cropTargetProperty !== "gap";
      if (needClamping) {
        cropAsset.data[cropTargetProperty].left = clamp(cropAsset.data[cropTargetProperty].left, 0, 1);
        cropAsset.data[cropTargetProperty].top = clamp(cropAsset.data[cropTargetProperty].top, 0, 1);
        cropAsset.data[cropTargetProperty].right = clamp(cropAsset.data[cropTargetProperty].right, 0, 1);
        cropAsset.data[cropTargetProperty].bottom = clamp(cropAsset.data[cropTargetProperty].bottom, 0, 1);
      }
      WorkCanvas.ev.emit("refresh", "crop");
      updatedCrop = true;
    }
    if (mode === 2) {
      const asset = cropAsset;
      if (asset !== void 0 && updatedCrop) {
        const endState = structuredClone(asset.data);
        const startState = structuredClone(cropAssetCopy);
        const prop = cropTargetProperty;
        state_default.execute(`Set asset ${cropTargetProperty}`, () => {
          asset.data[prop] = { ...endState[prop] };
        }, () => {
          asset.data[prop] = { ...startState[prop] };
        }, state_default.EV_ASSET_EDITED);
      }
      cropAssetCopy = void 0;
      cropAsset = void 0;
      cropStart = void 0;
    }
  }
  function pointerInspect(ev, mode) {
    if (mode === 2) {
      const pos = eventToNormXY(ev);
      const tab = getCurrentTabObj();
      if (!tab) return;
      if (tab.tab !== "keyboard") return;
      const info = renderContextGetDetectedKeyInfo(tab.render, tab.off, tab.layout, state_default.theme, pos[0], pos[1]);
      if (!info) return;
      displayKeyInfo(info);
    }
  }
  var toolMappings = {
    pan: pointerPan,
    zoom: pointerZoom,
    crop: pointerCrop,
    interact: pointerInteract,
    inspect: pointerInspect
  };
  function canvasPointer(ev, mode) {
    if (WorkCanvas.tabs.length === 0) return;
    ev.preventDefault();
    const method = toolMappings[tools_default.activeTool];
    if (method !== void 0) method(ev, mode);
  }
  function makeWorkCanvas() {
    WorkCanvas.ev.listen("refresh", refreshCanvas);
    state_default.ev.listen(state_default.EV_LOADED, () => {
      refreshCanvas("loaded");
    });
    state_default.ev.listen(assets_default.EV_IMG_LOADED, () => {
      refreshCanvas("assetLoaded");
    });
    state_default.ev.listen(state_default.EV_ASSET_EDITED, () => {
      refreshCanvas("assetEdited");
    });
    state_default.ev.listen(state_default.EV_RESET, () => {
      WorkCanvas.reset();
      WorkCanvas.addDefaultTabs();
    });
    return /* @__PURE__ */ ui_default.quickh("div", { className: "workcanvas" }, /* @__PURE__ */ ui_default.quickh("div", { className: "tab-switcher", id: "wcTabSwitcher", oncreate: (_el) => updateTabButtons() }), /* @__PURE__ */ ui_default.quickh("div", { className: "content", oncreate: (el) => {
      new ResizeObserver(() => {
        const workcanvas = WorkCanvas.el;
        workcanvas.width = workcanvas.parentElement.offsetWidth;
        workcanvas.height = workcanvas.parentElement.offsetHeight;
        WorkCanvas.ev.emit("refresh", "resize");
      }).observe(el);
    }, style: "position: relative;" }, /* @__PURE__ */ ui_default.quickh(
      "canvas",
      {
        id: "workcanvas",
        style: "position: absolute",
        oncreate: (el) => {
          WorkCanvas.el = el;
          WorkCanvas.ctx = el.getContext("webgl");
        },
        detectPointer: canvasPointer,
        onmousemove: (ev) => {
          if (tools_default.activeTool === "crop") {
            WorkCanvas.mouseNorm = eventToNormXY(ev);
            if (!isInRangeForActiveCrop(WorkCanvas.mouseNorm)) {
              WorkCanvas.mouseNorm = [-20, -2];
            }
            refreshCanvas("mousemoved");
          }
        },
        onwheel: (e) => {
          zoom(e.deltaY / 200);
          e.preventDefault();
        }
      }
    ), /* @__PURE__ */ ui_default.quickh("div", { className: "controls" }, /* @__PURE__ */ ui_default.quickh("button", { title: ui_default.tooltipFor("view.reset"), onclick: resetZoom }, ui_default.iconEl("rotate-left")), "\xA0|\xA0", /* @__PURE__ */ ui_default.quickh("button", { title: ui_default.tooltipFor("view.out"), onclick: (_e) => {
      zoom(1);
    } }, ui_default.iconEl("minus")), "\xA0", /* @__PURE__ */ ui_default.quickh("span", { id: "wcZoomPercent" }, "100%"), "\xA0", /* @__PURE__ */ ui_default.quickh("button", { title: ui_default.tooltipFor("view.in"), onclick: (_e) => {
      zoom(-1);
    } }, ui_default.iconEl("plus")), "\xA0|\xA0", /* @__PURE__ */ ui_default.quickh("button", { title: ui_default.tooltipFor("view.grid"), id: "wcGridToggle", onclick: toggleGrid }, ui_default.iconEl("border-all")))));
  }
  var workcanvas_default = WorkCanvas;
  globalThis.WorkCanvas = WorkCanvas;

  // node_modules/@material/material-color-utilities/utils/math_utils.js
  function signum(num) {
    if (num < 0) {
      return -1;
    } else if (num === 0) {
      return 0;
    } else {
      return 1;
    }
  }
  function lerp(start, stop, amount) {
    return (1 - amount) * start + amount * stop;
  }
  function clampInt(min, max, input) {
    if (input < min) {
      return min;
    } else if (input > max) {
      return max;
    }
    return input;
  }
  function clampDouble(min, max, input) {
    if (input < min) {
      return min;
    } else if (input > max) {
      return max;
    }
    return input;
  }
  function sanitizeDegreesInt(degrees) {
    degrees = degrees % 360;
    if (degrees < 0) {
      degrees = degrees + 360;
    }
    return degrees;
  }
  function sanitizeDegreesDouble(degrees) {
    degrees = degrees % 360;
    if (degrees < 0) {
      degrees = degrees + 360;
    }
    return degrees;
  }
  function differenceDegrees(a, b) {
    return 180 - Math.abs(Math.abs(a - b) - 180);
  }
  function matrixMultiply(row, matrix) {
    const a = row[0] * matrix[0][0] + row[1] * matrix[0][1] + row[2] * matrix[0][2];
    const b = row[0] * matrix[1][0] + row[1] * matrix[1][1] + row[2] * matrix[1][2];
    const c = row[0] * matrix[2][0] + row[1] * matrix[2][1] + row[2] * matrix[2][2];
    return [a, b, c];
  }

  // node_modules/@material/material-color-utilities/utils/color_utils.js
  var SRGB_TO_XYZ = [
    [0.41233895, 0.35762064, 0.18051042],
    [0.2126, 0.7152, 0.0722],
    [0.01932141, 0.11916382, 0.95034478]
  ];
  var XYZ_TO_SRGB = [
    [
      3.2413774792388685,
      -1.5376652402851851,
      -0.49885366846268053
    ],
    [
      -0.9691452513005321,
      1.8758853451067872,
      0.04156585616912061
    ],
    [
      0.05562093689691305,
      -0.20395524564742123,
      1.0571799111220335
    ]
  ];
  var WHITE_POINT_D65 = [95.047, 100, 108.883];
  function argbFromRgb(red, green, blue) {
    return (255 << 24 | (red & 255) << 16 | (green & 255) << 8 | blue & 255) >>> 0;
  }
  function argbFromLinrgb(linrgb) {
    const r = delinearized(linrgb[0]);
    const g = delinearized(linrgb[1]);
    const b = delinearized(linrgb[2]);
    return argbFromRgb(r, g, b);
  }
  function redFromArgb(argb) {
    return argb >> 16 & 255;
  }
  function greenFromArgb(argb) {
    return argb >> 8 & 255;
  }
  function blueFromArgb(argb) {
    return argb & 255;
  }
  function argbFromXyz(x, y, z2) {
    const matrix = XYZ_TO_SRGB;
    const linearR = matrix[0][0] * x + matrix[0][1] * y + matrix[0][2] * z2;
    const linearG = matrix[1][0] * x + matrix[1][1] * y + matrix[1][2] * z2;
    const linearB = matrix[2][0] * x + matrix[2][1] * y + matrix[2][2] * z2;
    const r = delinearized(linearR);
    const g = delinearized(linearG);
    const b = delinearized(linearB);
    return argbFromRgb(r, g, b);
  }
  function xyzFromArgb(argb) {
    const r = linearized(redFromArgb(argb));
    const g = linearized(greenFromArgb(argb));
    const b = linearized(blueFromArgb(argb));
    return matrixMultiply([r, g, b], SRGB_TO_XYZ);
  }
  function labFromArgb(argb) {
    const linearR = linearized(redFromArgb(argb));
    const linearG = linearized(greenFromArgb(argb));
    const linearB = linearized(blueFromArgb(argb));
    const matrix = SRGB_TO_XYZ;
    const x = matrix[0][0] * linearR + matrix[0][1] * linearG + matrix[0][2] * linearB;
    const y = matrix[1][0] * linearR + matrix[1][1] * linearG + matrix[1][2] * linearB;
    const z2 = matrix[2][0] * linearR + matrix[2][1] * linearG + matrix[2][2] * linearB;
    const whitePoint = WHITE_POINT_D65;
    const xNormalized = x / whitePoint[0];
    const yNormalized = y / whitePoint[1];
    const zNormalized = z2 / whitePoint[2];
    const fx = labF(xNormalized);
    const fy = labF(yNormalized);
    const fz = labF(zNormalized);
    const l = 116 * fy - 16;
    const a = 500 * (fx - fy);
    const b = 200 * (fy - fz);
    return [l, a, b];
  }
  function argbFromLstar(lstar) {
    const y = yFromLstar(lstar);
    const component = delinearized(y);
    return argbFromRgb(component, component, component);
  }
  function lstarFromArgb(argb) {
    const y = xyzFromArgb(argb)[1];
    return 116 * labF(y / 100) - 16;
  }
  function yFromLstar(lstar) {
    return 100 * labInvf((lstar + 16) / 116);
  }
  function lstarFromY(y) {
    return labF(y / 100) * 116 - 16;
  }
  function linearized(rgbComponent) {
    const normalized = rgbComponent / 255;
    if (normalized <= 0.040449936) {
      return normalized / 12.92 * 100;
    } else {
      return Math.pow((normalized + 0.055) / 1.055, 2.4) * 100;
    }
  }
  function delinearized(rgbComponent) {
    const normalized = rgbComponent / 100;
    let delinearized2 = 0;
    if (normalized <= 31308e-7) {
      delinearized2 = normalized * 12.92;
    } else {
      delinearized2 = 1.055 * Math.pow(normalized, 1 / 2.4) - 0.055;
    }
    return clampInt(0, 255, Math.round(delinearized2 * 255));
  }
  function whitePointD65() {
    return WHITE_POINT_D65;
  }
  function labF(t) {
    const e = 216 / 24389;
    const kappa = 24389 / 27;
    if (t > e) {
      return Math.pow(t, 1 / 3);
    } else {
      return (kappa * t + 16) / 116;
    }
  }
  function labInvf(ft) {
    const e = 216 / 24389;
    const kappa = 24389 / 27;
    const ft3 = ft * ft * ft;
    if (ft3 > e) {
      return ft3;
    } else {
      return (116 * ft - 16) / kappa;
    }
  }

  // node_modules/@material/material-color-utilities/hct/viewing_conditions.js
  var ViewingConditions = class _ViewingConditions {
    /**
     * Create ViewingConditions from a simple, physically relevant, set of
     * parameters.
     *
     * @param whitePoint White point, measured in the XYZ color space.
     *     default = D65, or sunny day afternoon
     * @param adaptingLuminance The luminance of the adapting field. Informally,
     *     how bright it is in the room where the color is viewed. Can be
     *     calculated from lux by multiplying lux by 0.0586. default = 11.72,
     *     or 200 lux.
     * @param backgroundLstar The lightness of the area surrounding the color.
     *     measured by L* in L*a*b*. default = 50.0
     * @param surround A general description of the lighting surrounding the
     *     color. 0 is pitch dark, like watching a movie in a theater. 1.0 is a
     *     dimly light room, like watching TV at home at night. 2.0 means there
     *     is no difference between the lighting on the color and around it.
     *     default = 2.0
     * @param discountingIlluminant Whether the eye accounts for the tint of the
     *     ambient lighting, such as knowing an apple is still red in green light.
     *     default = false, the eye does not perform this process on
     *       self-luminous objects like displays.
     */
    static make(whitePoint = whitePointD65(), adaptingLuminance = 200 / Math.PI * yFromLstar(50) / 100, backgroundLstar = 50, surround = 2, discountingIlluminant = false) {
      const xyz = whitePoint;
      const rW = xyz[0] * 0.401288 + xyz[1] * 0.650173 + xyz[2] * -0.051461;
      const gW = xyz[0] * -0.250268 + xyz[1] * 1.204414 + xyz[2] * 0.045854;
      const bW = xyz[0] * -2079e-6 + xyz[1] * 0.048952 + xyz[2] * 0.953127;
      const f = 0.8 + surround / 10;
      const c = f >= 0.9 ? lerp(0.59, 0.69, (f - 0.9) * 10) : lerp(0.525, 0.59, (f - 0.8) * 10);
      let d = discountingIlluminant ? 1 : f * (1 - 1 / 3.6 * Math.exp((-adaptingLuminance - 42) / 92));
      d = d > 1 ? 1 : d < 0 ? 0 : d;
      const nc = f;
      const rgbD = [
        d * (100 / rW) + 1 - d,
        d * (100 / gW) + 1 - d,
        d * (100 / bW) + 1 - d
      ];
      const k = 1 / (5 * adaptingLuminance + 1);
      const k4 = k * k * k * k;
      const k4F = 1 - k4;
      const fl = k4 * adaptingLuminance + 0.1 * k4F * k4F * Math.cbrt(5 * adaptingLuminance);
      const n = yFromLstar(backgroundLstar) / whitePoint[1];
      const z2 = 1.48 + Math.sqrt(n);
      const nbb = 0.725 / Math.pow(n, 0.2);
      const ncb = nbb;
      const rgbAFactors = [
        Math.pow(fl * rgbD[0] * rW / 100, 0.42),
        Math.pow(fl * rgbD[1] * gW / 100, 0.42),
        Math.pow(fl * rgbD[2] * bW / 100, 0.42)
      ];
      const rgbA = [
        400 * rgbAFactors[0] / (rgbAFactors[0] + 27.13),
        400 * rgbAFactors[1] / (rgbAFactors[1] + 27.13),
        400 * rgbAFactors[2] / (rgbAFactors[2] + 27.13)
      ];
      const aw = (2 * rgbA[0] + rgbA[1] + 0.05 * rgbA[2]) * nbb;
      return new _ViewingConditions(n, aw, nbb, ncb, c, nc, rgbD, fl, Math.pow(fl, 0.25), z2);
    }
    /**
     * Parameters are intermediate values of the CAM16 conversion process. Their
     * names are shorthand for technical color science terminology, this class
     * would not benefit from documenting them individually. A brief overview
     * is available in the CAM16 specification, and a complete overview requires
     * a color science textbook, such as Fairchild's Color Appearance Models.
     */
    constructor(n, aw, nbb, ncb, c, nc, rgbD, fl, fLRoot, z2) {
      this.n = n;
      this.aw = aw;
      this.nbb = nbb;
      this.ncb = ncb;
      this.c = c;
      this.nc = nc;
      this.rgbD = rgbD;
      this.fl = fl;
      this.fLRoot = fLRoot;
      this.z = z2;
    }
  };
  ViewingConditions.DEFAULT = ViewingConditions.make();

  // node_modules/@material/material-color-utilities/hct/cam16.js
  var Cam16 = class _Cam16 {
    /**
     * All of the CAM16 dimensions can be calculated from 3 of the dimensions, in
     * the following combinations:
     *      -  {j or q} and {c, m, or s} and hue
     *      - jstar, astar, bstar
     * Prefer using a static method that constructs from 3 of those dimensions.
     * This constructor is intended for those methods to use to return all
     * possible dimensions.
     *
     * @param hue
     * @param chroma informally, colorfulness / color intensity. like saturation
     *     in HSL, except perceptually accurate.
     * @param j lightness
     * @param q brightness; ratio of lightness to white point's lightness
     * @param m colorfulness
     * @param s saturation; ratio of chroma to white point's chroma
     * @param jstar CAM16-UCS J coordinate
     * @param astar CAM16-UCS a coordinate
     * @param bstar CAM16-UCS b coordinate
     */
    constructor(hue, chroma, j, q, m, s, jstar, astar, bstar) {
      this.hue = hue;
      this.chroma = chroma;
      this.j = j;
      this.q = q;
      this.m = m;
      this.s = s;
      this.jstar = jstar;
      this.astar = astar;
      this.bstar = bstar;
    }
    /**
     * CAM16 instances also have coordinates in the CAM16-UCS space, called J*,
     * a*, b*, or jstar, astar, bstar in code. CAM16-UCS is included in the CAM16
     * specification, and is used to measure distances between colors.
     */
    distance(other) {
      const dJ = this.jstar - other.jstar;
      const dA = this.astar - other.astar;
      const dB = this.bstar - other.bstar;
      const dEPrime = Math.sqrt(dJ * dJ + dA * dA + dB * dB);
      const dE = 1.41 * Math.pow(dEPrime, 0.63);
      return dE;
    }
    /**
     * @param argb ARGB representation of a color.
     * @return CAM16 color, assuming the color was viewed in default viewing
     *     conditions.
     */
    static fromInt(argb) {
      return _Cam16.fromIntInViewingConditions(argb, ViewingConditions.DEFAULT);
    }
    /**
     * @param argb ARGB representation of a color.
     * @param viewingConditions Information about the environment where the color
     *     was observed.
     * @return CAM16 color.
     */
    static fromIntInViewingConditions(argb, viewingConditions) {
      const red = (argb & 16711680) >> 16;
      const green = (argb & 65280) >> 8;
      const blue = argb & 255;
      const redL = linearized(red);
      const greenL = linearized(green);
      const blueL = linearized(blue);
      const x = 0.41233895 * redL + 0.35762064 * greenL + 0.18051042 * blueL;
      const y = 0.2126 * redL + 0.7152 * greenL + 0.0722 * blueL;
      const z2 = 0.01932141 * redL + 0.11916382 * greenL + 0.95034478 * blueL;
      const rC = 0.401288 * x + 0.650173 * y - 0.051461 * z2;
      const gC = -0.250268 * x + 1.204414 * y + 0.045854 * z2;
      const bC = -2079e-6 * x + 0.048952 * y + 0.953127 * z2;
      const rD = viewingConditions.rgbD[0] * rC;
      const gD = viewingConditions.rgbD[1] * gC;
      const bD = viewingConditions.rgbD[2] * bC;
      const rAF = Math.pow(viewingConditions.fl * Math.abs(rD) / 100, 0.42);
      const gAF = Math.pow(viewingConditions.fl * Math.abs(gD) / 100, 0.42);
      const bAF = Math.pow(viewingConditions.fl * Math.abs(bD) / 100, 0.42);
      const rA = signum(rD) * 400 * rAF / (rAF + 27.13);
      const gA = signum(gD) * 400 * gAF / (gAF + 27.13);
      const bA = signum(bD) * 400 * bAF / (bAF + 27.13);
      const a = (11 * rA + -12 * gA + bA) / 11;
      const b = (rA + gA - 2 * bA) / 9;
      const u = (20 * rA + 20 * gA + 21 * bA) / 20;
      const p2 = (40 * rA + 20 * gA + bA) / 20;
      const atan2 = Math.atan2(b, a);
      const atanDegrees = atan2 * 180 / Math.PI;
      const hue = sanitizeDegreesDouble(atanDegrees);
      const hueRadians = hue * Math.PI / 180;
      const ac = p2 * viewingConditions.nbb;
      const j = 100 * Math.pow(ac / viewingConditions.aw, viewingConditions.c * viewingConditions.z);
      const q = 4 / viewingConditions.c * Math.sqrt(j / 100) * (viewingConditions.aw + 4) * viewingConditions.fLRoot;
      const huePrime = hue < 20.14 ? hue + 360 : hue;
      const eHue = 0.25 * (Math.cos(huePrime * Math.PI / 180 + 2) + 3.8);
      const p1 = 5e4 / 13 * eHue * viewingConditions.nc * viewingConditions.ncb;
      const t = p1 * Math.sqrt(a * a + b * b) / (u + 0.305);
      const alpha = Math.pow(t, 0.9) * Math.pow(1.64 - Math.pow(0.29, viewingConditions.n), 0.73);
      const c = alpha * Math.sqrt(j / 100);
      const m = c * viewingConditions.fLRoot;
      const s = 50 * Math.sqrt(alpha * viewingConditions.c / (viewingConditions.aw + 4));
      const jstar = (1 + 100 * 7e-3) * j / (1 + 7e-3 * j);
      const mstar = 1 / 0.0228 * Math.log(1 + 0.0228 * m);
      const astar = mstar * Math.cos(hueRadians);
      const bstar = mstar * Math.sin(hueRadians);
      return new _Cam16(hue, c, j, q, m, s, jstar, astar, bstar);
    }
    /**
     * @param j CAM16 lightness
     * @param c CAM16 chroma
     * @param h CAM16 hue
     */
    static fromJch(j, c, h) {
      return _Cam16.fromJchInViewingConditions(j, c, h, ViewingConditions.DEFAULT);
    }
    /**
     * @param j CAM16 lightness
     * @param c CAM16 chroma
     * @param h CAM16 hue
     * @param viewingConditions Information about the environment where the color
     *     was observed.
     */
    static fromJchInViewingConditions(j, c, h, viewingConditions) {
      const q = 4 / viewingConditions.c * Math.sqrt(j / 100) * (viewingConditions.aw + 4) * viewingConditions.fLRoot;
      const m = c * viewingConditions.fLRoot;
      const alpha = c / Math.sqrt(j / 100);
      const s = 50 * Math.sqrt(alpha * viewingConditions.c / (viewingConditions.aw + 4));
      const hueRadians = h * Math.PI / 180;
      const jstar = (1 + 100 * 7e-3) * j / (1 + 7e-3 * j);
      const mstar = 1 / 0.0228 * Math.log(1 + 0.0228 * m);
      const astar = mstar * Math.cos(hueRadians);
      const bstar = mstar * Math.sin(hueRadians);
      return new _Cam16(h, c, j, q, m, s, jstar, astar, bstar);
    }
    /**
     * @param jstar CAM16-UCS lightness.
     * @param astar CAM16-UCS a dimension. Like a* in L*a*b*, it is a Cartesian
     *     coordinate on the Y axis.
     * @param bstar CAM16-UCS b dimension. Like a* in L*a*b*, it is a Cartesian
     *     coordinate on the X axis.
     */
    static fromUcs(jstar, astar, bstar) {
      return _Cam16.fromUcsInViewingConditions(jstar, astar, bstar, ViewingConditions.DEFAULT);
    }
    /**
     * @param jstar CAM16-UCS lightness.
     * @param astar CAM16-UCS a dimension. Like a* in L*a*b*, it is a Cartesian
     *     coordinate on the Y axis.
     * @param bstar CAM16-UCS b dimension. Like a* in L*a*b*, it is a Cartesian
     *     coordinate on the X axis.
     * @param viewingConditions Information about the environment where the color
     *     was observed.
     */
    static fromUcsInViewingConditions(jstar, astar, bstar, viewingConditions) {
      const a = astar;
      const b = bstar;
      const m = Math.sqrt(a * a + b * b);
      const M = (Math.exp(m * 0.0228) - 1) / 0.0228;
      const c = M / viewingConditions.fLRoot;
      let h = Math.atan2(b, a) * (180 / Math.PI);
      if (h < 0) {
        h += 360;
      }
      const j = jstar / (1 - (jstar - 100) * 7e-3);
      return _Cam16.fromJchInViewingConditions(j, c, h, viewingConditions);
    }
    /**
     *  @return ARGB representation of color, assuming the color was viewed in
     *     default viewing conditions, which are near-identical to the default
     *     viewing conditions for sRGB.
     */
    toInt() {
      return this.viewed(ViewingConditions.DEFAULT);
    }
    /**
     * @param viewingConditions Information about the environment where the color
     *     will be viewed.
     * @return ARGB representation of color
     */
    viewed(viewingConditions) {
      const alpha = this.chroma === 0 || this.j === 0 ? 0 : this.chroma / Math.sqrt(this.j / 100);
      const t = Math.pow(alpha / Math.pow(1.64 - Math.pow(0.29, viewingConditions.n), 0.73), 1 / 0.9);
      const hRad = this.hue * Math.PI / 180;
      const eHue = 0.25 * (Math.cos(hRad + 2) + 3.8);
      const ac = viewingConditions.aw * Math.pow(this.j / 100, 1 / viewingConditions.c / viewingConditions.z);
      const p1 = eHue * (5e4 / 13) * viewingConditions.nc * viewingConditions.ncb;
      const p2 = ac / viewingConditions.nbb;
      const hSin = Math.sin(hRad);
      const hCos = Math.cos(hRad);
      const gamma = 23 * (p2 + 0.305) * t / (23 * p1 + 11 * t * hCos + 108 * t * hSin);
      const a = gamma * hCos;
      const b = gamma * hSin;
      const rA = (460 * p2 + 451 * a + 288 * b) / 1403;
      const gA = (460 * p2 - 891 * a - 261 * b) / 1403;
      const bA = (460 * p2 - 220 * a - 6300 * b) / 1403;
      const rCBase = Math.max(0, 27.13 * Math.abs(rA) / (400 - Math.abs(rA)));
      const rC = signum(rA) * (100 / viewingConditions.fl) * Math.pow(rCBase, 1 / 0.42);
      const gCBase = Math.max(0, 27.13 * Math.abs(gA) / (400 - Math.abs(gA)));
      const gC = signum(gA) * (100 / viewingConditions.fl) * Math.pow(gCBase, 1 / 0.42);
      const bCBase = Math.max(0, 27.13 * Math.abs(bA) / (400 - Math.abs(bA)));
      const bC = signum(bA) * (100 / viewingConditions.fl) * Math.pow(bCBase, 1 / 0.42);
      const rF = rC / viewingConditions.rgbD[0];
      const gF = gC / viewingConditions.rgbD[1];
      const bF = bC / viewingConditions.rgbD[2];
      const x = 1.86206786 * rF - 1.01125463 * gF + 0.14918677 * bF;
      const y = 0.38752654 * rF + 0.62144744 * gF - 897398e-8 * bF;
      const z2 = -0.0158415 * rF - 0.03412294 * gF + 1.04996444 * bF;
      const argb = argbFromXyz(x, y, z2);
      return argb;
    }
    /// Given color expressed in XYZ and viewed in [viewingConditions], convert to
    /// CAM16.
    static fromXyzInViewingConditions(x, y, z2, viewingConditions) {
      const rC = 0.401288 * x + 0.650173 * y - 0.051461 * z2;
      const gC = -0.250268 * x + 1.204414 * y + 0.045854 * z2;
      const bC = -2079e-6 * x + 0.048952 * y + 0.953127 * z2;
      const rD = viewingConditions.rgbD[0] * rC;
      const gD = viewingConditions.rgbD[1] * gC;
      const bD = viewingConditions.rgbD[2] * bC;
      const rAF = Math.pow(viewingConditions.fl * Math.abs(rD) / 100, 0.42);
      const gAF = Math.pow(viewingConditions.fl * Math.abs(gD) / 100, 0.42);
      const bAF = Math.pow(viewingConditions.fl * Math.abs(bD) / 100, 0.42);
      const rA = signum(rD) * 400 * rAF / (rAF + 27.13);
      const gA = signum(gD) * 400 * gAF / (gAF + 27.13);
      const bA = signum(bD) * 400 * bAF / (bAF + 27.13);
      const a = (11 * rA + -12 * gA + bA) / 11;
      const b = (rA + gA - 2 * bA) / 9;
      const u = (20 * rA + 20 * gA + 21 * bA) / 20;
      const p2 = (40 * rA + 20 * gA + bA) / 20;
      const atan2 = Math.atan2(b, a);
      const atanDegrees = atan2 * 180 / Math.PI;
      const hue = atanDegrees < 0 ? atanDegrees + 360 : atanDegrees >= 360 ? atanDegrees - 360 : atanDegrees;
      const hueRadians = hue * Math.PI / 180;
      const ac = p2 * viewingConditions.nbb;
      const J = 100 * Math.pow(ac / viewingConditions.aw, viewingConditions.c * viewingConditions.z);
      const Q = 4 / viewingConditions.c * Math.sqrt(J / 100) * (viewingConditions.aw + 4) * viewingConditions.fLRoot;
      const huePrime = hue < 20.14 ? hue + 360 : hue;
      const eHue = 1 / 4 * (Math.cos(huePrime * Math.PI / 180 + 2) + 3.8);
      const p1 = 5e4 / 13 * eHue * viewingConditions.nc * viewingConditions.ncb;
      const t = p1 * Math.sqrt(a * a + b * b) / (u + 0.305);
      const alpha = Math.pow(t, 0.9) * Math.pow(1.64 - Math.pow(0.29, viewingConditions.n), 0.73);
      const C = alpha * Math.sqrt(J / 100);
      const M = C * viewingConditions.fLRoot;
      const s = 50 * Math.sqrt(alpha * viewingConditions.c / (viewingConditions.aw + 4));
      const jstar = (1 + 100 * 7e-3) * J / (1 + 7e-3 * J);
      const mstar = Math.log(1 + 0.0228 * M) / 0.0228;
      const astar = mstar * Math.cos(hueRadians);
      const bstar = mstar * Math.sin(hueRadians);
      return new _Cam16(hue, C, J, Q, M, s, jstar, astar, bstar);
    }
    /// XYZ representation of CAM16 seen in [viewingConditions].
    xyzInViewingConditions(viewingConditions) {
      const alpha = this.chroma === 0 || this.j === 0 ? 0 : this.chroma / Math.sqrt(this.j / 100);
      const t = Math.pow(alpha / Math.pow(1.64 - Math.pow(0.29, viewingConditions.n), 0.73), 1 / 0.9);
      const hRad = this.hue * Math.PI / 180;
      const eHue = 0.25 * (Math.cos(hRad + 2) + 3.8);
      const ac = viewingConditions.aw * Math.pow(this.j / 100, 1 / viewingConditions.c / viewingConditions.z);
      const p1 = eHue * (5e4 / 13) * viewingConditions.nc * viewingConditions.ncb;
      const p2 = ac / viewingConditions.nbb;
      const hSin = Math.sin(hRad);
      const hCos = Math.cos(hRad);
      const gamma = 23 * (p2 + 0.305) * t / (23 * p1 + 11 * t * hCos + 108 * t * hSin);
      const a = gamma * hCos;
      const b = gamma * hSin;
      const rA = (460 * p2 + 451 * a + 288 * b) / 1403;
      const gA = (460 * p2 - 891 * a - 261 * b) / 1403;
      const bA = (460 * p2 - 220 * a - 6300 * b) / 1403;
      const rCBase = Math.max(0, 27.13 * Math.abs(rA) / (400 - Math.abs(rA)));
      const rC = signum(rA) * (100 / viewingConditions.fl) * Math.pow(rCBase, 1 / 0.42);
      const gCBase = Math.max(0, 27.13 * Math.abs(gA) / (400 - Math.abs(gA)));
      const gC = signum(gA) * (100 / viewingConditions.fl) * Math.pow(gCBase, 1 / 0.42);
      const bCBase = Math.max(0, 27.13 * Math.abs(bA) / (400 - Math.abs(bA)));
      const bC = signum(bA) * (100 / viewingConditions.fl) * Math.pow(bCBase, 1 / 0.42);
      const rF = rC / viewingConditions.rgbD[0];
      const gF = gC / viewingConditions.rgbD[1];
      const bF = bC / viewingConditions.rgbD[2];
      const x = 1.86206786 * rF - 1.01125463 * gF + 0.14918677 * bF;
      const y = 0.38752654 * rF + 0.62144744 * gF - 897398e-8 * bF;
      const z2 = -0.0158415 * rF - 0.03412294 * gF + 1.04996444 * bF;
      return [x, y, z2];
    }
  };

  // node_modules/@material/material-color-utilities/hct/hct_solver.js
  var HctSolver = class _HctSolver {
    /**
     * Sanitizes a small enough angle in radians.
     *
     * @param angle An angle in radians; must not deviate too much
     * from 0.
     * @return A coterminal angle between 0 and 2pi.
     */
    static sanitizeRadians(angle) {
      return (angle + Math.PI * 8) % (Math.PI * 2);
    }
    /**
     * Delinearizes an RGB component, returning a floating-point
     * number.
     *
     * @param rgbComponent 0.0 <= rgb_component <= 100.0, represents
     * linear R/G/B channel
     * @return 0.0 <= output <= 255.0, color channel converted to
     * regular RGB space
     */
    static trueDelinearized(rgbComponent) {
      const normalized = rgbComponent / 100;
      let delinearized2 = 0;
      if (normalized <= 31308e-7) {
        delinearized2 = normalized * 12.92;
      } else {
        delinearized2 = 1.055 * Math.pow(normalized, 1 / 2.4) - 0.055;
      }
      return delinearized2 * 255;
    }
    static chromaticAdaptation(component) {
      const af = Math.pow(Math.abs(component), 0.42);
      return signum(component) * 400 * af / (af + 27.13);
    }
    /**
     * Returns the hue of a linear RGB color in CAM16.
     *
     * @param linrgb The linear RGB coordinates of a color.
     * @return The hue of the color in CAM16, in radians.
     */
    static hueOf(linrgb) {
      const scaledDiscount = matrixMultiply(linrgb, _HctSolver.SCALED_DISCOUNT_FROM_LINRGB);
      const rA = _HctSolver.chromaticAdaptation(scaledDiscount[0]);
      const gA = _HctSolver.chromaticAdaptation(scaledDiscount[1]);
      const bA = _HctSolver.chromaticAdaptation(scaledDiscount[2]);
      const a = (11 * rA + -12 * gA + bA) / 11;
      const b = (rA + gA - 2 * bA) / 9;
      return Math.atan2(b, a);
    }
    static areInCyclicOrder(a, b, c) {
      const deltaAB = _HctSolver.sanitizeRadians(b - a);
      const deltaAC = _HctSolver.sanitizeRadians(c - a);
      return deltaAB < deltaAC;
    }
    /**
     * Solves the lerp equation.
     *
     * @param source The starting number.
     * @param mid The number in the middle.
     * @param target The ending number.
     * @return A number t such that lerp(source, target, t) = mid.
     */
    static intercept(source, mid, target) {
      return (mid - source) / (target - source);
    }
    static lerpPoint(source, t, target) {
      return [
        source[0] + (target[0] - source[0]) * t,
        source[1] + (target[1] - source[1]) * t,
        source[2] + (target[2] - source[2]) * t
      ];
    }
    /**
     * Intersects a segment with a plane.
     *
     * @param source The coordinates of point A.
     * @param coordinate The R-, G-, or B-coordinate of the plane.
     * @param target The coordinates of point B.
     * @param axis The axis the plane is perpendicular with. (0: R, 1:
     * G, 2: B)
     * @return The intersection point of the segment AB with the plane
     * R=coordinate, G=coordinate, or B=coordinate
     */
    static setCoordinate(source, coordinate, target, axis) {
      const t = _HctSolver.intercept(source[axis], coordinate, target[axis]);
      return _HctSolver.lerpPoint(source, t, target);
    }
    static isBounded(x) {
      return 0 <= x && x <= 100;
    }
    /**
     * Returns the nth possible vertex of the polygonal intersection.
     *
     * @param y The Y value of the plane.
     * @param n The zero-based index of the point. 0 <= n <= 11.
     * @return The nth possible vertex of the polygonal intersection
     * of the y plane and the RGB cube, in linear RGB coordinates, if
     * it exists. If this possible vertex lies outside of the cube,
     * [-1.0, -1.0, -1.0] is returned.
     */
    static nthVertex(y, n) {
      const kR = _HctSolver.Y_FROM_LINRGB[0];
      const kG = _HctSolver.Y_FROM_LINRGB[1];
      const kB = _HctSolver.Y_FROM_LINRGB[2];
      const coordA = n % 4 <= 1 ? 0 : 100;
      const coordB = n % 2 === 0 ? 0 : 100;
      if (n < 4) {
        const g = coordA;
        const b = coordB;
        const r = (y - g * kG - b * kB) / kR;
        if (_HctSolver.isBounded(r)) {
          return [r, g, b];
        } else {
          return [-1, -1, -1];
        }
      } else if (n < 8) {
        const b = coordA;
        const r = coordB;
        const g = (y - r * kR - b * kB) / kG;
        if (_HctSolver.isBounded(g)) {
          return [r, g, b];
        } else {
          return [-1, -1, -1];
        }
      } else {
        const r = coordA;
        const g = coordB;
        const b = (y - r * kR - g * kG) / kB;
        if (_HctSolver.isBounded(b)) {
          return [r, g, b];
        } else {
          return [-1, -1, -1];
        }
      }
    }
    /**
     * Finds the segment containing the desired color.
     *
     * @param y The Y value of the color.
     * @param targetHue The hue of the color.
     * @return A list of two sets of linear RGB coordinates, each
     * corresponding to an endpoint of the segment containing the
     * desired color.
     */
    static bisectToSegment(y, targetHue) {
      let left = [-1, -1, -1];
      let right = left;
      let leftHue = 0;
      let rightHue = 0;
      let initialized = false;
      let uncut = true;
      for (let n = 0; n < 12; n++) {
        const mid = _HctSolver.nthVertex(y, n);
        if (mid[0] < 0) {
          continue;
        }
        const midHue = _HctSolver.hueOf(mid);
        if (!initialized) {
          left = mid;
          right = mid;
          leftHue = midHue;
          rightHue = midHue;
          initialized = true;
          continue;
        }
        if (uncut || _HctSolver.areInCyclicOrder(leftHue, midHue, rightHue)) {
          uncut = false;
          if (_HctSolver.areInCyclicOrder(leftHue, targetHue, midHue)) {
            right = mid;
            rightHue = midHue;
          } else {
            left = mid;
            leftHue = midHue;
          }
        }
      }
      return [left, right];
    }
    static midpoint(a, b) {
      return [
        (a[0] + b[0]) / 2,
        (a[1] + b[1]) / 2,
        (a[2] + b[2]) / 2
      ];
    }
    static criticalPlaneBelow(x) {
      return Math.floor(x - 0.5);
    }
    static criticalPlaneAbove(x) {
      return Math.ceil(x - 0.5);
    }
    /**
     * Finds a color with the given Y and hue on the boundary of the
     * cube.
     *
     * @param y The Y value of the color.
     * @param targetHue The hue of the color.
     * @return The desired color, in linear RGB coordinates.
     */
    static bisectToLimit(y, targetHue) {
      const segment = _HctSolver.bisectToSegment(y, targetHue);
      let left = segment[0];
      let leftHue = _HctSolver.hueOf(left);
      let right = segment[1];
      for (let axis = 0; axis < 3; axis++) {
        if (left[axis] !== right[axis]) {
          let lPlane = -1;
          let rPlane = 255;
          if (left[axis] < right[axis]) {
            lPlane = _HctSolver.criticalPlaneBelow(_HctSolver.trueDelinearized(left[axis]));
            rPlane = _HctSolver.criticalPlaneAbove(_HctSolver.trueDelinearized(right[axis]));
          } else {
            lPlane = _HctSolver.criticalPlaneAbove(_HctSolver.trueDelinearized(left[axis]));
            rPlane = _HctSolver.criticalPlaneBelow(_HctSolver.trueDelinearized(right[axis]));
          }
          for (let i = 0; i < 8; i++) {
            if (Math.abs(rPlane - lPlane) <= 1) {
              break;
            } else {
              const mPlane = Math.floor((lPlane + rPlane) / 2);
              const midPlaneCoordinate = _HctSolver.CRITICAL_PLANES[mPlane];
              const mid = _HctSolver.setCoordinate(left, midPlaneCoordinate, right, axis);
              const midHue = _HctSolver.hueOf(mid);
              if (_HctSolver.areInCyclicOrder(leftHue, targetHue, midHue)) {
                right = mid;
                rPlane = mPlane;
              } else {
                left = mid;
                leftHue = midHue;
                lPlane = mPlane;
              }
            }
          }
        }
      }
      return _HctSolver.midpoint(left, right);
    }
    static inverseChromaticAdaptation(adapted) {
      const adaptedAbs = Math.abs(adapted);
      const base = Math.max(0, 27.13 * adaptedAbs / (400 - adaptedAbs));
      return signum(adapted) * Math.pow(base, 1 / 0.42);
    }
    /**
     * Finds a color with the given hue, chroma, and Y.
     *
     * @param hueRadians The desired hue in radians.
     * @param chroma The desired chroma.
     * @param y The desired Y.
     * @return The desired color as a hexadecimal integer, if found; 0
     * otherwise.
     */
    static findResultByJ(hueRadians, chroma, y) {
      let j = Math.sqrt(y) * 11;
      const viewingConditions = ViewingConditions.DEFAULT;
      const tInnerCoeff = 1 / Math.pow(1.64 - Math.pow(0.29, viewingConditions.n), 0.73);
      const eHue = 0.25 * (Math.cos(hueRadians + 2) + 3.8);
      const p1 = eHue * (5e4 / 13) * viewingConditions.nc * viewingConditions.ncb;
      const hSin = Math.sin(hueRadians);
      const hCos = Math.cos(hueRadians);
      for (let iterationRound = 0; iterationRound < 5; iterationRound++) {
        const jNormalized = j / 100;
        const alpha = chroma === 0 || j === 0 ? 0 : chroma / Math.sqrt(jNormalized);
        const t = Math.pow(alpha * tInnerCoeff, 1 / 0.9);
        const ac = viewingConditions.aw * Math.pow(jNormalized, 1 / viewingConditions.c / viewingConditions.z);
        const p2 = ac / viewingConditions.nbb;
        const gamma = 23 * (p2 + 0.305) * t / (23 * p1 + 11 * t * hCos + 108 * t * hSin);
        const a = gamma * hCos;
        const b = gamma * hSin;
        const rA = (460 * p2 + 451 * a + 288 * b) / 1403;
        const gA = (460 * p2 - 891 * a - 261 * b) / 1403;
        const bA = (460 * p2 - 220 * a - 6300 * b) / 1403;
        const rCScaled = _HctSolver.inverseChromaticAdaptation(rA);
        const gCScaled = _HctSolver.inverseChromaticAdaptation(gA);
        const bCScaled = _HctSolver.inverseChromaticAdaptation(bA);
        const linrgb = matrixMultiply([rCScaled, gCScaled, bCScaled], _HctSolver.LINRGB_FROM_SCALED_DISCOUNT);
        if (linrgb[0] < 0 || linrgb[1] < 0 || linrgb[2] < 0) {
          return 0;
        }
        const kR = _HctSolver.Y_FROM_LINRGB[0];
        const kG = _HctSolver.Y_FROM_LINRGB[1];
        const kB = _HctSolver.Y_FROM_LINRGB[2];
        const fnj = kR * linrgb[0] + kG * linrgb[1] + kB * linrgb[2];
        if (fnj <= 0) {
          return 0;
        }
        if (iterationRound === 4 || Math.abs(fnj - y) < 2e-3) {
          if (linrgb[0] > 100.01 || linrgb[1] > 100.01 || linrgb[2] > 100.01) {
            return 0;
          }
          return argbFromLinrgb(linrgb);
        }
        j = j - (fnj - y) * j / (2 * fnj);
      }
      return 0;
    }
    /**
     * Finds an sRGB color with the given hue, chroma, and L*, if
     * possible.
     *
     * @param hueDegrees The desired hue, in degrees.
     * @param chroma The desired chroma.
     * @param lstar The desired L*.
     * @return A hexadecimal representing the sRGB color. The color
     * has sufficiently close hue, chroma, and L* to the desired
     * values, if possible; otherwise, the hue and L* will be
     * sufficiently close, and chroma will be maximized.
     */
    static solveToInt(hueDegrees, chroma, lstar) {
      if (chroma < 1e-4 || lstar < 1e-4 || lstar > 99.9999) {
        return argbFromLstar(lstar);
      }
      hueDegrees = sanitizeDegreesDouble(hueDegrees);
      const hueRadians = hueDegrees / 180 * Math.PI;
      const y = yFromLstar(lstar);
      const exactAnswer = _HctSolver.findResultByJ(hueRadians, chroma, y);
      if (exactAnswer !== 0) {
        return exactAnswer;
      }
      const linrgb = _HctSolver.bisectToLimit(y, hueRadians);
      return argbFromLinrgb(linrgb);
    }
    /**
     * Finds an sRGB color with the given hue, chroma, and L*, if
     * possible.
     *
     * @param hueDegrees The desired hue, in degrees.
     * @param chroma The desired chroma.
     * @param lstar The desired L*.
     * @return An CAM16 object representing the sRGB color. The color
     * has sufficiently close hue, chroma, and L* to the desired
     * values, if possible; otherwise, the hue and L* will be
     * sufficiently close, and chroma will be maximized.
     */
    static solveToCam(hueDegrees, chroma, lstar) {
      return Cam16.fromInt(_HctSolver.solveToInt(hueDegrees, chroma, lstar));
    }
  };
  HctSolver.SCALED_DISCOUNT_FROM_LINRGB = [
    [
      0.001200833568784504,
      0.002389694492170889,
      2795742885861124e-19
    ],
    [
      5891086651375999e-19,
      0.0029785502573438758,
      3270666104008398e-19
    ],
    [
      10146692491640572e-20,
      5364214359186694e-19,
      0.0032979401770712076
    ]
  ];
  HctSolver.LINRGB_FROM_SCALED_DISCOUNT = [
    [
      1373.2198709594231,
      -1100.4251190754821,
      -7.278681089101213
    ],
    [
      -271.815969077903,
      559.6580465940733,
      -32.46047482791194
    ],
    [
      1.9622899599665666,
      -57.173814538844006,
      308.7233197812385
    ]
  ];
  HctSolver.Y_FROM_LINRGB = [0.2126, 0.7152, 0.0722];
  HctSolver.CRITICAL_PLANES = [
    0.015176349177441876,
    0.045529047532325624,
    0.07588174588720938,
    0.10623444424209313,
    0.13658714259697685,
    0.16693984095186062,
    0.19729253930674434,
    0.2276452376616281,
    0.2579979360165119,
    0.28835063437139563,
    0.3188300904430532,
    0.350925934958123,
    0.3848314933096426,
    0.42057480301049466,
    0.458183274052838,
    0.4976837250274023,
    0.5391024159806381,
    0.5824650784040898,
    0.6277969426914107,
    0.6751227633498623,
    0.7244668422128921,
    0.775853049866786,
    0.829304845476233,
    0.8848452951698498,
    0.942497089126609,
    1.0022825574869039,
    1.0642236851973577,
    1.1283421258858297,
    1.1946592148522128,
    1.2631959812511864,
    1.3339731595349034,
    1.407011200216447,
    1.4823302800086415,
    1.5599503113873272,
    1.6398909516233677,
    1.7221716113234105,
    1.8068114625156377,
    1.8938294463134073,
    1.9832442801866852,
    2.075074464868551,
    2.1693382909216234,
    2.2660538449872063,
    2.36523901573795,
    2.4669114995532007,
    2.5710888059345764,
    2.6777882626779785,
    2.7870270208169257,
    2.898822059350997,
    3.0131901897720907,
    3.1301480604002863,
    3.2497121605402226,
    3.3718988244681087,
    3.4967242352587946,
    3.624204428461639,
    3.754355295633311,
    3.887192587735158,
    4.022731918402185,
    4.160988767090289,
    4.301978482107941,
    4.445716283538092,
    4.592217266055746,
    4.741496401646282,
    4.893568542229298,
    5.048448422192488,
    5.20615066083972,
    5.3666897647573375,
    5.5300801301023865,
    5.696336044816294,
    5.865471690767354,
    6.037501145825082,
    6.212438385869475,
    6.390297286737924,
    6.571091626112461,
    6.7548350853498045,
    6.941541251256611,
    7.131223617812143,
    7.323895587840543,
    7.5195704746346665,
    7.7182615035334345,
    7.919981813454504,
    8.124744458384042,
    8.332562408825165,
    8.543448553206703,
    8.757415699253682,
    8.974476575321063,
    9.194643831691977,
    9.417930041841839,
    9.644347703669503,
    9.873909240696694,
    10.106627003236781,
    10.342513269534024,
    10.58158024687427,
    10.8238400726681,
    11.069304815507364,
    11.317986476196008,
    11.569896988756009,
    11.825048221409341,
    12.083451977536606,
    12.345119996613247,
    12.610063955123938,
    12.878295467455942,
    13.149826086772048,
    13.42466730586372,
    13.702830557985108,
    13.984327217668513,
    14.269168601521828,
    14.55736596900856,
    14.848930523210871,
    15.143873411576273,
    15.44220572664832,
    15.743938506781891,
    16.04908273684337,
    16.35764934889634,
    16.66964922287304,
    16.985093187232053,
    17.30399201960269,
    17.62635644741625,
    17.95219714852476,
    18.281524751807332,
    18.614349837764564,
    18.95068293910138,
    19.290534541298456,
    19.633915083172692,
    19.98083495742689,
    20.331304511189067,
    20.685334046541502,
    21.042933821039977,
    21.404114048223256,
    21.76888489811322,
    22.137256497705877,
    22.50923893145328,
    22.884842241736916,
    23.264076429332462,
    23.6469514538663,
    24.033477234264016,
    24.42366364919083,
    24.817520537484558,
    25.21505769858089,
    25.61628489293138,
    26.021211842414342,
    26.429848230738664,
    26.842203703840827,
    27.258287870275353,
    27.678110301598522,
    28.10168053274597,
    28.529008062403893,
    28.96010235337422,
    29.39497283293396,
    29.83362889318845,
    30.276079891419332,
    30.722335150426627,
    31.172403958865512,
    31.62629557157785,
    32.08401920991837,
    32.54558406207592,
    33.010999283389665,
    33.4802739966603,
    33.953417292456834,
    34.430438229418264,
    34.911345834551085,
    35.39614910352207,
    35.88485700094671,
    36.37747846067349,
    36.87402238606382,
    37.37449765026789,
    37.87891309649659,
    38.38727753828926,
    38.89959975977785,
    39.41588851594697,
    39.93615253289054,
    40.460400508064545,
    40.98864111053629,
    41.520882981230194,
    42.05713473317016,
    42.597404951718396,
    43.141702194811224,
    43.6900349931913,
    44.24241185063697,
    44.798841244188324,
    45.35933162437017,
    45.92389141541209,
    46.49252901546552,
    47.065252796817916,
    47.64207110610409,
    48.22299226451468,
    48.808024568002054,
    49.3971762874833,
    49.9904556690408,
    50.587870934119984,
    51.189430279724725,
    51.79514187861014,
    52.40501387947288,
    53.0190544071392,
    53.637271562750364,
    54.259673423945976,
    54.88626804504493,
    55.517063457223934,
    56.15206766869424,
    56.79128866487574,
    57.43473440856916,
    58.08241284012621,
    58.734331877617365,
    59.39049941699807,
    60.05092333227251,
    60.715611475655585,
    61.38457167773311,
    62.057811747619894,
    62.7353394731159,
    63.417162620860914,
    64.10328893648692,
    64.79372614476921,
    65.48848194977529,
    66.18756403501224,
    66.89098006357258,
    67.59873767827808,
    68.31084450182222,
    69.02730813691093,
    69.74813616640164,
    70.47333615344107,
    71.20291564160104,
    71.93688215501312,
    72.67524319850172,
    73.41800625771542,
    74.16517879925733,
    74.9167682708136,
    75.67278210128072,
    76.43322770089146,
    77.1981124613393,
    77.96744375590167,
    78.74122893956174,
    79.51947534912904,
    80.30219030335869,
    81.08938110306934,
    81.88105503125999,
    82.67721935322541,
    83.4778813166706,
    84.28304815182372,
    85.09272707154808,
    85.90692527145302,
    86.72564993000343,
    87.54890820862819,
    88.3767072518277,
    89.2090541872801,
    90.04595612594655,
    90.88742016217518,
    91.73345337380438,
    92.58406282226491,
    93.43925555268066,
    94.29903859396902,
    95.16341895893969,
    96.03240364439274,
    96.9059996312159,
    97.78421388448044,
    98.6670533535366,
    99.55452497210776
  ];

  // node_modules/@material/material-color-utilities/hct/hct.js
  var Hct = class _Hct {
    static from(hue, chroma, tone) {
      return new _Hct(HctSolver.solveToInt(hue, chroma, tone));
    }
    /**
     * @param argb ARGB representation of a color.
     * @return HCT representation of a color in default viewing conditions
     */
    static fromInt(argb) {
      return new _Hct(argb);
    }
    toInt() {
      return this.argb;
    }
    /**
     * A number, in degrees, representing ex. red, orange, yellow, etc.
     * Ranges from 0 <= hue < 360.
     */
    get hue() {
      return this.internalHue;
    }
    /**
     * @param newHue 0 <= newHue < 360; invalid values are corrected.
     * Chroma may decrease because chroma has a different maximum for any given
     * hue and tone.
     */
    set hue(newHue) {
      this.setInternalState(HctSolver.solveToInt(newHue, this.internalChroma, this.internalTone));
    }
    get chroma() {
      return this.internalChroma;
    }
    /**
     * @param newChroma 0 <= newChroma < ?
     * Chroma may decrease because chroma has a different maximum for any given
     * hue and tone.
     */
    set chroma(newChroma) {
      this.setInternalState(HctSolver.solveToInt(this.internalHue, newChroma, this.internalTone));
    }
    /** Lightness. Ranges from 0 to 100. */
    get tone() {
      return this.internalTone;
    }
    /**
     * @param newTone 0 <= newTone <= 100; invalid valids are corrected.
     * Chroma may decrease because chroma has a different maximum for any given
     * hue and tone.
     */
    set tone(newTone) {
      this.setInternalState(HctSolver.solveToInt(this.internalHue, this.internalChroma, newTone));
    }
    /** Sets a property of the Hct object. */
    setValue(propertyName, value) {
      this[propertyName] = value;
    }
    toString() {
      return `HCT(${this.hue.toFixed(0)}, ${this.chroma.toFixed(0)}, ${this.tone.toFixed(0)})`;
    }
    static isBlue(hue) {
      return hue >= 250 && hue < 270;
    }
    static isYellow(hue) {
      return hue >= 105 && hue < 125;
    }
    static isCyan(hue) {
      return hue >= 170 && hue < 207;
    }
    constructor(argb) {
      this.argb = argb;
      const cam = Cam16.fromInt(argb);
      this.internalHue = cam.hue;
      this.internalChroma = cam.chroma;
      this.internalTone = lstarFromArgb(argb);
      this.argb = argb;
    }
    setInternalState(argb) {
      const cam = Cam16.fromInt(argb);
      this.internalHue = cam.hue;
      this.internalChroma = cam.chroma;
      this.internalTone = lstarFromArgb(argb);
      this.argb = argb;
    }
    /**
     * Translates a color into different [ViewingConditions].
     *
     * Colors change appearance. They look different with lights on versus off,
     * the same color, as in hex code, on white looks different when on black.
     * This is called color relativity, most famously explicated by Josef Albers
     * in Interaction of Color.
     *
     * In color science, color appearance models can account for this and
     * calculate the appearance of a color in different settings. HCT is based on
     * CAM16, a color appearance model, and uses it to make these calculations.
     *
     * See [ViewingConditions.make] for parameters affecting color appearance.
     */
    inViewingConditions(vc) {
      const cam = Cam16.fromInt(this.toInt());
      const viewedInVc = cam.xyzInViewingConditions(vc);
      const recastInVc = Cam16.fromXyzInViewingConditions(viewedInVc[0], viewedInVc[1], viewedInVc[2], ViewingConditions.make());
      const recastHct = _Hct.from(recastInVc.hue, recastInVc.chroma, lstarFromY(viewedInVc[1]));
      return recastHct;
    }
  };

  // node_modules/@material/material-color-utilities/contrast/contrast.js
  var Contrast = class _Contrast {
    /**
     * Returns a contrast ratio, which ranges from 1 to 21.
     *
     * @param toneA Tone between 0 and 100. Values outside will be clamped.
     * @param toneB Tone between 0 and 100. Values outside will be clamped.
     */
    static ratioOfTones(toneA, toneB) {
      toneA = clampDouble(0, 100, toneA);
      toneB = clampDouble(0, 100, toneB);
      return _Contrast.ratioOfYs(yFromLstar(toneA), yFromLstar(toneB));
    }
    static ratioOfYs(y1, y2) {
      const lighter = y1 > y2 ? y1 : y2;
      const darker = lighter === y2 ? y1 : y2;
      return (lighter + 5) / (darker + 5);
    }
    /**
     * Returns a tone >= tone parameter that ensures ratio parameter.
     * Return value is between 0 and 100.
     * Returns -1 if ratio cannot be achieved with tone parameter.
     *
     * @param tone Tone return value must contrast with.
     * Range is 0 to 100. Invalid values will result in -1 being returned.
     * @param ratio Contrast ratio of return value and tone.
     * Range is 1 to 21, invalid values have undefined behavior.
     */
    static lighter(tone, ratio) {
      if (tone < 0 || tone > 100) {
        return -1;
      }
      const darkY = yFromLstar(tone);
      const lightY = ratio * (darkY + 5) - 5;
      const realContrast = _Contrast.ratioOfYs(lightY, darkY);
      const delta = Math.abs(realContrast - ratio);
      if (realContrast < ratio && delta > 0.04) {
        return -1;
      }
      const returnValue = lstarFromY(lightY) + 0.4;
      if (returnValue < 0 || returnValue > 100) {
        return -1;
      }
      return returnValue;
    }
    /**
     * Returns a tone <= tone parameter that ensures ratio parameter.
     * Return value is between 0 and 100.
     * Returns -1 if ratio cannot be achieved with tone parameter.
     *
     * @param tone Tone return value must contrast with.
     * Range is 0 to 100. Invalid values will result in -1 being returned.
     * @param ratio Contrast ratio of return value and tone.
     * Range is 1 to 21, invalid values have undefined behavior.
     */
    static darker(tone, ratio) {
      if (tone < 0 || tone > 100) {
        return -1;
      }
      const lightY = yFromLstar(tone);
      const darkY = (lightY + 5) / ratio - 5;
      const realContrast = _Contrast.ratioOfYs(lightY, darkY);
      const delta = Math.abs(realContrast - ratio);
      if (realContrast < ratio && delta > 0.04) {
        return -1;
      }
      const returnValue = lstarFromY(darkY) - 0.4;
      if (returnValue < 0 || returnValue > 100) {
        return -1;
      }
      return returnValue;
    }
    /**
     * Returns a tone >= tone parameter that ensures ratio parameter.
     * Return value is between 0 and 100.
     * Returns 100 if ratio cannot be achieved with tone parameter.
     *
     * This method is unsafe because the returned value is guaranteed to be in
     * bounds for tone, i.e. between 0 and 100. However, that value may not reach
     * the ratio with tone. For example, there is no color lighter than T100.
     *
     * @param tone Tone return value must contrast with.
     * Range is 0 to 100. Invalid values will result in 100 being returned.
     * @param ratio Desired contrast ratio of return value and tone parameter.
     * Range is 1 to 21, invalid values have undefined behavior.
     */
    static lighterUnsafe(tone, ratio) {
      const lighterSafe = _Contrast.lighter(tone, ratio);
      return lighterSafe < 0 ? 100 : lighterSafe;
    }
    /**
     * Returns a tone >= tone parameter that ensures ratio parameter.
     * Return value is between 0 and 100.
     * Returns 100 if ratio cannot be achieved with tone parameter.
     *
     * This method is unsafe because the returned value is guaranteed to be in
     * bounds for tone, i.e. between 0 and 100. However, that value may not reach
     * the [ratio with [tone]. For example, there is no color darker than T0.
     *
     * @param tone Tone return value must contrast with.
     * Range is 0 to 100. Invalid values will result in 0 being returned.
     * @param ratio Desired contrast ratio of return value and tone parameter.
     * Range is 1 to 21, invalid values have undefined behavior.
     */
    static darkerUnsafe(tone, ratio) {
      const darkerSafe = _Contrast.darker(tone, ratio);
      return darkerSafe < 0 ? 0 : darkerSafe;
    }
  };

  // node_modules/@material/material-color-utilities/dislike/dislike_analyzer.js
  var DislikeAnalyzer = class _DislikeAnalyzer {
    /**
     * Returns true if a color is disliked.
     *
     * @param hct A color to be judged.
     * @return Whether the color is disliked.
     *
     * Disliked is defined as a dark yellow-green that is not neutral.
     */
    static isDisliked(hct) {
      const huePasses = Math.round(hct.hue) >= 90 && Math.round(hct.hue) <= 111;
      const chromaPasses = Math.round(hct.chroma) > 16;
      const tonePasses = Math.round(hct.tone) < 65;
      return huePasses && chromaPasses && tonePasses;
    }
    /**
     * If a color is disliked, lighten it to make it likable.
     *
     * @param hct A color to be judged.
     * @return A new color if the original color is disliked, or the original
     *   color if it is acceptable.
     */
    static fixIfDisliked(hct) {
      if (_DislikeAnalyzer.isDisliked(hct)) {
        return Hct.from(hct.hue, hct.chroma, 70);
      }
      return hct;
    }
  };

  // node_modules/@material/material-color-utilities/dynamiccolor/dynamic_color.js
  function validateExtendedColor(originalColor, specVersion, extendedColor) {
    if (originalColor.name !== extendedColor.name) {
      throw new Error(`Attempting to extend color ${originalColor.name} with color ${extendedColor.name} of different name for spec version ${specVersion}.`);
    }
    if (originalColor.isBackground !== extendedColor.isBackground) {
      throw new Error(`Attempting to extend color ${originalColor.name} as a ${originalColor.isBackground ? "background" : "foreground"} with color ${extendedColor.name} as a ${extendedColor.isBackground ? "background" : "foreground"} for spec version ${specVersion}.`);
    }
  }
  function extendSpecVersion(originlColor, specVersion, extendedColor) {
    validateExtendedColor(originlColor, specVersion, extendedColor);
    return DynamicColor.fromPalette({
      name: originlColor.name,
      palette: (s) => s.specVersion === specVersion ? extendedColor.palette(s) : originlColor.palette(s),
      tone: (s) => s.specVersion === specVersion ? extendedColor.tone(s) : originlColor.tone(s),
      isBackground: originlColor.isBackground,
      chromaMultiplier: (s) => {
        const chromaMultiplier = s.specVersion === specVersion ? extendedColor.chromaMultiplier : originlColor.chromaMultiplier;
        return chromaMultiplier !== void 0 ? chromaMultiplier(s) : 1;
      },
      background: (s) => {
        const background = s.specVersion === specVersion ? extendedColor.background : originlColor.background;
        return background !== void 0 ? background(s) : void 0;
      },
      secondBackground: (s) => {
        const secondBackground = s.specVersion === specVersion ? extendedColor.secondBackground : originlColor.secondBackground;
        return secondBackground !== void 0 ? secondBackground(s) : void 0;
      },
      contrastCurve: (s) => {
        const contrastCurve = s.specVersion === specVersion ? extendedColor.contrastCurve : originlColor.contrastCurve;
        return contrastCurve !== void 0 ? contrastCurve(s) : void 0;
      },
      toneDeltaPair: (s) => {
        const toneDeltaPair = s.specVersion === specVersion ? extendedColor.toneDeltaPair : originlColor.toneDeltaPair;
        return toneDeltaPair !== void 0 ? toneDeltaPair(s) : void 0;
      }
    });
  }
  var DynamicColor = class _DynamicColor {
    /**
     * Create a DynamicColor defined by a TonalPalette and HCT tone.
     *
     * @param args Functions with DynamicScheme as input. Must provide a palette
     *     and tone. May provide a background DynamicColor and ToneDeltaPair.
     */
    static fromPalette(args) {
      return new _DynamicColor(args.name ?? "", args.palette, args.tone ?? _DynamicColor.getInitialToneFromBackground(args.background), args.isBackground ?? false, args.chromaMultiplier, args.background, args.secondBackground, args.contrastCurve, args.toneDeltaPair);
    }
    static getInitialToneFromBackground(background) {
      if (background === void 0) {
        return (s) => 50;
      }
      return (s) => background(s) ? background(s).getTone(s) : 50;
    }
    /**
     * The base constructor for DynamicColor.
     *
     * _Strongly_ prefer using one of the convenience constructors. This class is
     * arguably too flexible to ensure it can support any scenario. Functional
     * arguments allow  overriding without risks that come with subclasses.
     *
     * For example, the default behavior of adjust tone at max contrast
     * to be at a 7.0 ratio with its background is principled and
     * matches accessibility guidance. That does not mean it's the desired
     * approach for _every_ design system, and every color pairing,
     * always, in every case.
     *
     * @param name The name of the dynamic color. Defaults to empty.
     * @param palette Function that provides a TonalPalette given DynamicScheme. A
     *     TonalPalette is defined by a hue and chroma, so this replaces the need
     *     to specify hue/chroma. By providing a tonal palette, when contrast
     *     adjustments are made, intended chroma can be preserved.
     * @param tone Function that provides a tone, given a DynamicScheme.
     * @param isBackground Whether this dynamic color is a background, with some
     *     other color as the foreground. Defaults to false.
     * @param chromaMultiplier A factor that multiplies the chroma for this color.
     * @param background The background of the dynamic color (as a function of a
     *     `DynamicScheme`), if it exists.
     * @param secondBackground A second background of the dynamic color (as a
     *     function of a `DynamicScheme`), if it exists.
     * @param contrastCurve A `ContrastCurve` object specifying how its contrast
     *     against its background should behave in various contrast levels
     *     options.
     * @param toneDeltaPair A `ToneDeltaPair` object specifying a tone delta
     *     constraint between two colors. One of them must be the color being
     *     constructed.
     */
    constructor(name, palette, tone, isBackground, chromaMultiplier, background, secondBackground, contrastCurve, toneDeltaPair) {
      this.name = name;
      this.palette = palette;
      this.tone = tone;
      this.isBackground = isBackground;
      this.chromaMultiplier = chromaMultiplier;
      this.background = background;
      this.secondBackground = secondBackground;
      this.contrastCurve = contrastCurve;
      this.toneDeltaPair = toneDeltaPair;
      this.hctCache = /* @__PURE__ */ new Map();
      if (!background && secondBackground) {
        throw new Error(`Color ${name} has secondBackgrounddefined, but background is not defined.`);
      }
      if (!background && contrastCurve) {
        throw new Error(`Color ${name} has contrastCurvedefined, but background is not defined.`);
      }
      if (background && !contrastCurve) {
        throw new Error(`Color ${name} has backgrounddefined, but contrastCurve is not defined.`);
      }
    }
    /**
     * Returns a deep copy of this DynamicColor.
     */
    clone() {
      return _DynamicColor.fromPalette({
        name: this.name,
        palette: this.palette,
        tone: this.tone,
        isBackground: this.isBackground,
        chromaMultiplier: this.chromaMultiplier,
        background: this.background,
        secondBackground: this.secondBackground,
        contrastCurve: this.contrastCurve,
        toneDeltaPair: this.toneDeltaPair
      });
    }
    /**
     * Clears the cache of HCT values for this color. For testing or debugging
     * purposes.
     */
    clearCache() {
      this.hctCache.clear();
    }
    /**
     * Returns a ARGB integer (i.e. a hex code).
     *
     * @param scheme Defines the conditions of the user interface, for example,
     *     whether or not it is dark mode or light mode, and what the desired
     *     contrast level is.
     */
    getArgb(scheme) {
      return this.getHct(scheme).toInt();
    }
    /**
     * Returns a color, expressed in the HCT color space, that this
     * DynamicColor is under the conditions in scheme.
     *
     * @param scheme Defines the conditions of the user interface, for example,
     *     whether or not it is dark mode or light mode, and what the desired
     *     contrast level is.
     */
    getHct(scheme) {
      const cachedAnswer = this.hctCache.get(scheme);
      if (cachedAnswer != null) {
        return cachedAnswer;
      }
      const answer = getSpec(scheme.specVersion).getHct(scheme, this);
      if (this.hctCache.size > 4) {
        this.hctCache.clear();
      }
      this.hctCache.set(scheme, answer);
      return answer;
    }
    /**
     * Returns a tone, T in the HCT color space, that this DynamicColor is under
     * the conditions in scheme.
     *
     * @param scheme Defines the conditions of the user interface, for example,
     *     whether or not it is dark mode or light mode, and what the desired
     *     contrast level is.
     */
    getTone(scheme) {
      return getSpec(scheme.specVersion).getTone(scheme, this);
    }
    /**
     * Given a background tone, finds a foreground tone, while ensuring they reach
     * a contrast ratio that is as close to [ratio] as possible.
     *
     * @param bgTone Tone in HCT. Range is 0 to 100, undefined behavior when it
     *     falls outside that range.
     * @param ratio The contrast ratio desired between bgTone and the return
     *     value.
     */
    static foregroundTone(bgTone, ratio) {
      const lighterTone = Contrast.lighterUnsafe(bgTone, ratio);
      const darkerTone = Contrast.darkerUnsafe(bgTone, ratio);
      const lighterRatio = Contrast.ratioOfTones(lighterTone, bgTone);
      const darkerRatio = Contrast.ratioOfTones(darkerTone, bgTone);
      const preferLighter = _DynamicColor.tonePrefersLightForeground(bgTone);
      if (preferLighter) {
        const negligibleDifference = Math.abs(lighterRatio - darkerRatio) < 0.1 && lighterRatio < ratio && darkerRatio < ratio;
        return lighterRatio >= ratio || lighterRatio >= darkerRatio || negligibleDifference ? lighterTone : darkerTone;
      } else {
        return darkerRatio >= ratio || darkerRatio >= lighterRatio ? darkerTone : lighterTone;
      }
    }
    /**
     * Returns whether [tone] prefers a light foreground.
     *
     * People prefer white foregrounds on ~T60-70. Observed over time, and also
     * by Andrew Somers during research for APCA.
     *
     * T60 used as to create the smallest discontinuity possible when skipping
     * down to T49 in order to ensure light foregrounds.
     * Since `tertiaryContainer` in dark monochrome scheme requires a tone of
     * 60, it should not be adjusted. Therefore, 60 is excluded here.
     */
    static tonePrefersLightForeground(tone) {
      return Math.round(tone) < 60;
    }
    /**
     * Returns whether [tone] can reach a contrast ratio of 4.5 with a lighter
     * color.
     */
    static toneAllowsLightForeground(tone) {
      return Math.round(tone) <= 49;
    }
    /**
     * Adjusts a tone such that white has 4.5 contrast, if the tone is
     * reasonably close to supporting it.
     */
    static enableLightForeground(tone) {
      if (_DynamicColor.tonePrefersLightForeground(tone) && !_DynamicColor.toneAllowsLightForeground(tone)) {
        return 49;
      }
      return tone;
    }
  };
  var ColorCalculationDelegateImpl2021 = class {
    getHct(scheme, color) {
      const tone = color.getTone(scheme);
      const palette = color.palette(scheme);
      return palette.getHct(tone);
    }
    getTone(scheme, color) {
      const decreasingContrast = scheme.contrastLevel < 0;
      const toneDeltaPair = color.toneDeltaPair ? color.toneDeltaPair(scheme) : void 0;
      if (toneDeltaPair) {
        const roleA = toneDeltaPair.roleA;
        const roleB = toneDeltaPair.roleB;
        const delta = toneDeltaPair.delta;
        const polarity = toneDeltaPair.polarity;
        const stayTogether = toneDeltaPair.stayTogether;
        const aIsNearer = polarity === "nearer" || polarity === "lighter" && !scheme.isDark || polarity === "darker" && scheme.isDark;
        const nearer = aIsNearer ? roleA : roleB;
        const farther = aIsNearer ? roleB : roleA;
        const amNearer = color.name === nearer.name;
        const expansionDir = scheme.isDark ? 1 : -1;
        let nTone = nearer.tone(scheme);
        let fTone = farther.tone(scheme);
        if (color.background && nearer.contrastCurve && farther.contrastCurve) {
          const bg = color.background(scheme);
          const nContrastCurve = nearer.contrastCurve(scheme);
          const fContrastCurve = farther.contrastCurve(scheme);
          if (bg && nContrastCurve && fContrastCurve) {
            const bgTone = bg.getTone(scheme);
            const nContrast = nContrastCurve.get(scheme.contrastLevel);
            const fContrast = fContrastCurve.get(scheme.contrastLevel);
            if (Contrast.ratioOfTones(bgTone, nTone) < nContrast) {
              nTone = DynamicColor.foregroundTone(bgTone, nContrast);
            }
            if (Contrast.ratioOfTones(bgTone, fTone) < fContrast) {
              fTone = DynamicColor.foregroundTone(bgTone, fContrast);
            }
            if (decreasingContrast) {
              nTone = DynamicColor.foregroundTone(bgTone, nContrast);
              fTone = DynamicColor.foregroundTone(bgTone, fContrast);
            }
          }
        }
        if ((fTone - nTone) * expansionDir < delta) {
          fTone = clampDouble(0, 100, nTone + delta * expansionDir);
          if ((fTone - nTone) * expansionDir >= delta) {
          } else {
            nTone = clampDouble(0, 100, fTone - delta * expansionDir);
          }
        }
        if (50 <= nTone && nTone < 60) {
          if (expansionDir > 0) {
            nTone = 60;
            fTone = Math.max(fTone, nTone + delta * expansionDir);
          } else {
            nTone = 49;
            fTone = Math.min(fTone, nTone + delta * expansionDir);
          }
        } else if (50 <= fTone && fTone < 60) {
          if (stayTogether) {
            if (expansionDir > 0) {
              nTone = 60;
              fTone = Math.max(fTone, nTone + delta * expansionDir);
            } else {
              nTone = 49;
              fTone = Math.min(fTone, nTone + delta * expansionDir);
            }
          } else {
            if (expansionDir > 0) {
              fTone = 60;
            } else {
              fTone = 49;
            }
          }
        }
        return amNearer ? nTone : fTone;
      } else {
        let answer = color.tone(scheme);
        if (color.background == void 0 || color.background(scheme) === void 0 || color.contrastCurve == void 0 || color.contrastCurve(scheme) === void 0) {
          return answer;
        }
        const bgTone = color.background(scheme).getTone(scheme);
        const desiredRatio = color.contrastCurve(scheme).get(scheme.contrastLevel);
        if (Contrast.ratioOfTones(bgTone, answer) >= desiredRatio) {
        } else {
          answer = DynamicColor.foregroundTone(bgTone, desiredRatio);
        }
        if (decreasingContrast) {
          answer = DynamicColor.foregroundTone(bgTone, desiredRatio);
        }
        if (color.isBackground && 50 <= answer && answer < 60) {
          if (Contrast.ratioOfTones(49, bgTone) >= desiredRatio) {
            answer = 49;
          } else {
            answer = 60;
          }
        }
        if (color.secondBackground == void 0 || color.secondBackground(scheme) === void 0) {
          return answer;
        }
        const [bg1, bg2] = [color.background, color.secondBackground];
        const [bgTone1, bgTone2] = [bg1(scheme).getTone(scheme), bg2(scheme).getTone(scheme)];
        const [upper, lower] = [Math.max(bgTone1, bgTone2), Math.min(bgTone1, bgTone2)];
        if (Contrast.ratioOfTones(upper, answer) >= desiredRatio && Contrast.ratioOfTones(lower, answer) >= desiredRatio) {
          return answer;
        }
        const lightOption = Contrast.lighter(upper, desiredRatio);
        const darkOption = Contrast.darker(lower, desiredRatio);
        const availables = [];
        if (lightOption !== -1)
          availables.push(lightOption);
        if (darkOption !== -1)
          availables.push(darkOption);
        const prefersLight = DynamicColor.tonePrefersLightForeground(bgTone1) || DynamicColor.tonePrefersLightForeground(bgTone2);
        if (prefersLight) {
          return lightOption < 0 ? 100 : lightOption;
        }
        if (availables.length === 1) {
          return availables[0];
        }
        return darkOption < 0 ? 0 : darkOption;
      }
    }
  };
  var ColorCalculationDelegateImpl2025 = class {
    getHct(scheme, color) {
      const palette = color.palette(scheme);
      const tone = color.getTone(scheme);
      const hue = palette.hue;
      const chroma = palette.chroma * (color.chromaMultiplier ? color.chromaMultiplier(scheme) : 1);
      return Hct.from(hue, chroma, tone);
    }
    getTone(scheme, color) {
      const toneDeltaPair = color.toneDeltaPair ? color.toneDeltaPair(scheme) : void 0;
      if (toneDeltaPair) {
        const roleA = toneDeltaPair.roleA;
        const roleB = toneDeltaPair.roleB;
        const polarity = toneDeltaPair.polarity;
        const constraint = toneDeltaPair.constraint;
        const absoluteDelta = polarity === "darker" || polarity === "relative_lighter" && scheme.isDark || polarity === "relative_darker" && !scheme.isDark ? -toneDeltaPair.delta : toneDeltaPair.delta;
        const amRoleA = color.name === roleA.name;
        const selfRole = amRoleA ? roleA : roleB;
        const refRole = amRoleA ? roleB : roleA;
        let selfTone = selfRole.tone(scheme);
        let refTone = refRole.getTone(scheme);
        const relativeDelta = absoluteDelta * (amRoleA ? 1 : -1);
        if (constraint === "exact") {
          selfTone = clampDouble(0, 100, refTone + relativeDelta);
        } else if (constraint === "nearer") {
          if (relativeDelta > 0) {
            selfTone = clampDouble(0, 100, clampDouble(refTone, refTone + relativeDelta, selfTone));
          } else {
            selfTone = clampDouble(0, 100, clampDouble(refTone + relativeDelta, refTone, selfTone));
          }
        } else if (constraint === "farther") {
          if (relativeDelta > 0) {
            selfTone = clampDouble(refTone + relativeDelta, 100, selfTone);
          } else {
            selfTone = clampDouble(0, refTone + relativeDelta, selfTone);
          }
        }
        if (color.background && color.contrastCurve) {
          const background = color.background(scheme);
          const contrastCurve = color.contrastCurve(scheme);
          if (background && contrastCurve) {
            const bgTone = background.getTone(scheme);
            const selfContrast = contrastCurve.get(scheme.contrastLevel);
            selfTone = Contrast.ratioOfTones(bgTone, selfTone) >= selfContrast && scheme.contrastLevel >= 0 ? selfTone : DynamicColor.foregroundTone(bgTone, selfContrast);
          }
        }
        if (color.isBackground && !color.name.endsWith("_fixed_dim")) {
          if (selfTone >= 57) {
            selfTone = clampDouble(65, 100, selfTone);
          } else {
            selfTone = clampDouble(0, 49, selfTone);
          }
        }
        return selfTone;
      } else {
        let answer = color.tone(scheme);
        if (color.background == void 0 || color.background(scheme) === void 0 || color.contrastCurve == void 0 || color.contrastCurve(scheme) === void 0) {
          return answer;
        }
        const bgTone = color.background(scheme).getTone(scheme);
        const desiredRatio = color.contrastCurve(scheme).get(scheme.contrastLevel);
        answer = Contrast.ratioOfTones(bgTone, answer) >= desiredRatio && scheme.contrastLevel >= 0 ? answer : DynamicColor.foregroundTone(bgTone, desiredRatio);
        if (color.isBackground && !color.name.endsWith("_fixed_dim")) {
          if (answer >= 57) {
            answer = clampDouble(65, 100, answer);
          } else {
            answer = clampDouble(0, 49, answer);
          }
        }
        if (color.secondBackground == void 0 || color.secondBackground(scheme) === void 0) {
          return answer;
        }
        const [bg1, bg2] = [color.background, color.secondBackground];
        const [bgTone1, bgTone2] = [bg1(scheme).getTone(scheme), bg2(scheme).getTone(scheme)];
        const [upper, lower] = [Math.max(bgTone1, bgTone2), Math.min(bgTone1, bgTone2)];
        if (Contrast.ratioOfTones(upper, answer) >= desiredRatio && Contrast.ratioOfTones(lower, answer) >= desiredRatio) {
          return answer;
        }
        const lightOption = Contrast.lighter(upper, desiredRatio);
        const darkOption = Contrast.darker(lower, desiredRatio);
        const availables = [];
        if (lightOption !== -1)
          availables.push(lightOption);
        if (darkOption !== -1)
          availables.push(darkOption);
        const prefersLight = DynamicColor.tonePrefersLightForeground(bgTone1) || DynamicColor.tonePrefersLightForeground(bgTone2);
        if (prefersLight) {
          return lightOption < 0 ? 100 : lightOption;
        }
        if (availables.length === 1) {
          return availables[0];
        }
        return darkOption < 0 ? 0 : darkOption;
      }
    }
  };
  var spec2021 = new ColorCalculationDelegateImpl2021();
  var spec2025 = new ColorCalculationDelegateImpl2025();
  function getSpec(specVersion) {
    return specVersion === "2025" ? spec2025 : spec2021;
  }

  // node_modules/@material/material-color-utilities/palettes/tonal_palette.js
  var TonalPalette = class _TonalPalette {
    /**
     * @param argb ARGB representation of a color
     * @return Tones matching that color's hue and chroma.
     */
    static fromInt(argb) {
      const hct = Hct.fromInt(argb);
      return _TonalPalette.fromHct(hct);
    }
    /**
     * @param hct Hct
     * @return Tones matching that color's hue and chroma.
     */
    static fromHct(hct) {
      return new _TonalPalette(hct.hue, hct.chroma, hct);
    }
    /**
     * @param hue HCT hue
     * @param chroma HCT chroma
     * @return Tones matching hue and chroma.
     */
    static fromHueAndChroma(hue, chroma) {
      const keyColor = new KeyColor(hue, chroma).create();
      return new _TonalPalette(hue, chroma, keyColor);
    }
    constructor(hue, chroma, keyColor) {
      this.hue = hue;
      this.chroma = chroma;
      this.keyColor = keyColor;
      this.cache = /* @__PURE__ */ new Map();
    }
    /**
     * @param tone HCT tone, measured from 0 to 100.
     * @return ARGB representation of a color with that tone.
     */
    tone(tone) {
      let argb = this.cache.get(tone);
      if (argb === void 0) {
        if (tone == 99 && Hct.isYellow(this.hue)) {
          argb = this.averageArgb(this.tone(98), this.tone(100));
        } else {
          argb = Hct.from(this.hue, this.chroma, tone).toInt();
        }
        this.cache.set(tone, argb);
      }
      return argb;
    }
    /**
     * @param tone HCT tone.
     * @return HCT representation of a color with that tone.
     */
    getHct(tone) {
      return Hct.fromInt(this.tone(tone));
    }
    averageArgb(argb1, argb2) {
      const red1 = argb1 >>> 16 & 255;
      const green1 = argb1 >>> 8 & 255;
      const blue1 = argb1 & 255;
      const red2 = argb2 >>> 16 & 255;
      const green2 = argb2 >>> 8 & 255;
      const blue2 = argb2 & 255;
      const red = Math.round((red1 + red2) / 2);
      const green = Math.round((green1 + green2) / 2);
      const blue = Math.round((blue1 + blue2) / 2);
      return (255 << 24 | (red & 255) << 16 | (green & 255) << 8 | blue & 255) >>> 0;
    }
  };
  var KeyColor = class {
    constructor(hue, requestedChroma) {
      this.hue = hue;
      this.requestedChroma = requestedChroma;
      this.chromaCache = /* @__PURE__ */ new Map();
      this.maxChromaValue = 200;
    }
    /**
     * Creates a key color from a [hue] and a [chroma].
     * The key color is the first tone, starting from T50, matching the given hue
     * and chroma.
     *
     * @return Key color [Hct]
     */
    create() {
      const pivotTone = 50;
      const toneStepSize = 1;
      const epsilon = 0.01;
      let lowerTone = 0;
      let upperTone = 100;
      while (lowerTone < upperTone) {
        const midTone = Math.floor((lowerTone + upperTone) / 2);
        const isAscending = this.maxChroma(midTone) < this.maxChroma(midTone + toneStepSize);
        const sufficientChroma = this.maxChroma(midTone) >= this.requestedChroma - epsilon;
        if (sufficientChroma) {
          if (Math.abs(lowerTone - pivotTone) < Math.abs(upperTone - pivotTone)) {
            upperTone = midTone;
          } else {
            if (lowerTone === midTone) {
              return Hct.from(this.hue, this.requestedChroma, lowerTone);
            }
            lowerTone = midTone;
          }
        } else {
          if (isAscending) {
            lowerTone = midTone + toneStepSize;
          } else {
            upperTone = midTone;
          }
        }
      }
      return Hct.from(this.hue, this.requestedChroma, lowerTone);
    }
    // Find the maximum chroma for a given tone
    maxChroma(tone) {
      if (this.chromaCache.has(tone)) {
        return this.chromaCache.get(tone);
      }
      const chroma = Hct.from(this.hue, this.maxChromaValue, tone).chroma;
      this.chromaCache.set(tone, chroma);
      return chroma;
    }
  };

  // node_modules/@material/material-color-utilities/temperature/temperature_cache.js
  var TemperatureCache = class _TemperatureCache {
    constructor(input) {
      this.input = input;
      this.hctsByTempCache = [];
      this.hctsByHueCache = [];
      this.tempsByHctCache = /* @__PURE__ */ new Map();
      this.inputRelativeTemperatureCache = -1;
      this.complementCache = null;
    }
    get hctsByTemp() {
      if (this.hctsByTempCache.length > 0) {
        return this.hctsByTempCache;
      }
      const hcts = this.hctsByHue.concat([this.input]);
      const temperaturesByHct = this.tempsByHct;
      hcts.sort((a, b) => temperaturesByHct.get(a) - temperaturesByHct.get(b));
      this.hctsByTempCache = hcts;
      return hcts;
    }
    get warmest() {
      return this.hctsByTemp[this.hctsByTemp.length - 1];
    }
    get coldest() {
      return this.hctsByTemp[0];
    }
    /**
     * A set of colors with differing hues, equidistant in temperature.
     *
     * In art, this is usually described as a set of 5 colors on a color wheel
     * divided into 12 sections. This method allows provision of either of those
     * values.
     *
     * Behavior is undefined when [count] or [divisions] is 0.
     * When divisions < count, colors repeat.
     *
     * [count] The number of colors to return, includes the input color.
     * [divisions] The number of divisions on the color wheel.
     */
    analogous(count = 5, divisions = 12) {
      const startHue = Math.round(this.input.hue);
      const startHct = this.hctsByHue[startHue];
      let lastTemp = this.relativeTemperature(startHct);
      const allColors = [startHct];
      let absoluteTotalTempDelta = 0;
      for (let i = 0; i < 360; i++) {
        const hue = sanitizeDegreesInt(startHue + i);
        const hct = this.hctsByHue[hue];
        const temp = this.relativeTemperature(hct);
        const tempDelta = Math.abs(temp - lastTemp);
        lastTemp = temp;
        absoluteTotalTempDelta += tempDelta;
      }
      let hueAddend = 1;
      const tempStep = absoluteTotalTempDelta / divisions;
      let totalTempDelta = 0;
      lastTemp = this.relativeTemperature(startHct);
      while (allColors.length < divisions) {
        const hue = sanitizeDegreesInt(startHue + hueAddend);
        const hct = this.hctsByHue[hue];
        const temp = this.relativeTemperature(hct);
        const tempDelta = Math.abs(temp - lastTemp);
        totalTempDelta += tempDelta;
        const desiredTotalTempDeltaForIndex = allColors.length * tempStep;
        let indexSatisfied = totalTempDelta >= desiredTotalTempDeltaForIndex;
        let indexAddend = 1;
        while (indexSatisfied && allColors.length < divisions) {
          allColors.push(hct);
          const desiredTotalTempDeltaForIndex2 = (allColors.length + indexAddend) * tempStep;
          indexSatisfied = totalTempDelta >= desiredTotalTempDeltaForIndex2;
          indexAddend++;
        }
        lastTemp = temp;
        hueAddend++;
        if (hueAddend > 360) {
          while (allColors.length < divisions) {
            allColors.push(hct);
          }
          break;
        }
      }
      const answers = [this.input];
      const increaseHueCount = Math.floor((count - 1) / 2);
      for (let i = 1; i < increaseHueCount + 1; i++) {
        let index = 0 - i;
        while (index < 0) {
          index = allColors.length + index;
        }
        if (index >= allColors.length) {
          index = index % allColors.length;
        }
        answers.splice(0, 0, allColors[index]);
      }
      const decreaseHueCount = count - increaseHueCount - 1;
      for (let i = 1; i < decreaseHueCount + 1; i++) {
        let index = i;
        while (index < 0) {
          index = allColors.length + index;
        }
        if (index >= allColors.length) {
          index = index % allColors.length;
        }
        answers.push(allColors[index]);
      }
      return answers;
    }
    /**
     * A color that complements the input color aesthetically.
     *
     * In art, this is usually described as being across the color wheel.
     * History of this shows intent as a color that is just as cool-warm as the
     * input color is warm-cool.
     */
    get complement() {
      if (this.complementCache != null) {
        return this.complementCache;
      }
      const coldestHue = this.coldest.hue;
      const coldestTemp = this.tempsByHct.get(this.coldest);
      const warmestHue = this.warmest.hue;
      const warmestTemp = this.tempsByHct.get(this.warmest);
      const range = warmestTemp - coldestTemp;
      const startHueIsColdestToWarmest = _TemperatureCache.isBetween(this.input.hue, coldestHue, warmestHue);
      const startHue = startHueIsColdestToWarmest ? warmestHue : coldestHue;
      const endHue = startHueIsColdestToWarmest ? coldestHue : warmestHue;
      const directionOfRotation = 1;
      let smallestError = 1e3;
      let answer = this.hctsByHue[Math.round(this.input.hue)];
      const complementRelativeTemp = 1 - this.inputRelativeTemperature;
      for (let hueAddend = 0; hueAddend <= 360; hueAddend += 1) {
        const hue = sanitizeDegreesDouble(startHue + directionOfRotation * hueAddend);
        if (!_TemperatureCache.isBetween(hue, startHue, endHue)) {
          continue;
        }
        const possibleAnswer = this.hctsByHue[Math.round(hue)];
        const relativeTemp = (this.tempsByHct.get(possibleAnswer) - coldestTemp) / range;
        const error = Math.abs(complementRelativeTemp - relativeTemp);
        if (error < smallestError) {
          smallestError = error;
          answer = possibleAnswer;
        }
      }
      this.complementCache = answer;
      return this.complementCache;
    }
    /**
     * Temperature relative to all colors with the same chroma and tone.
     * Value on a scale from 0 to 1.
     */
    relativeTemperature(hct) {
      const range = this.tempsByHct.get(this.warmest) - this.tempsByHct.get(this.coldest);
      const differenceFromColdest = this.tempsByHct.get(hct) - this.tempsByHct.get(this.coldest);
      if (range === 0) {
        return 0.5;
      }
      return differenceFromColdest / range;
    }
    /** Relative temperature of the input color. See [relativeTemperature]. */
    get inputRelativeTemperature() {
      if (this.inputRelativeTemperatureCache >= 0) {
        return this.inputRelativeTemperatureCache;
      }
      this.inputRelativeTemperatureCache = this.relativeTemperature(this.input);
      return this.inputRelativeTemperatureCache;
    }
    /** A Map with keys of HCTs in [hctsByTemp], values of raw temperature. */
    get tempsByHct() {
      if (this.tempsByHctCache.size > 0) {
        return this.tempsByHctCache;
      }
      const allHcts = this.hctsByHue.concat([this.input]);
      const temperaturesByHct = /* @__PURE__ */ new Map();
      for (const e of allHcts) {
        temperaturesByHct.set(e, _TemperatureCache.rawTemperature(e));
      }
      this.tempsByHctCache = temperaturesByHct;
      return temperaturesByHct;
    }
    /**
     * HCTs for all hues, with the same chroma/tone as the input.
     * Sorted ascending, hue 0 to 360.
     */
    get hctsByHue() {
      if (this.hctsByHueCache.length > 0) {
        return this.hctsByHueCache;
      }
      const hcts = [];
      for (let hue = 0; hue <= 360; hue += 1) {
        const colorAtHue = Hct.from(hue, this.input.chroma, this.input.tone);
        hcts.push(colorAtHue);
      }
      this.hctsByHueCache = hcts;
      return this.hctsByHueCache;
    }
    /** Determines if an angle is between two other angles, rotating clockwise. */
    static isBetween(angle, a, b) {
      if (a < b) {
        return a <= angle && angle <= b;
      }
      return a <= angle || angle <= b;
    }
    /**
     * Value representing cool-warm factor of a color.
     * Values below 0 are considered cool, above, warm.
     *
     * Color science has researched emotion and harmony, which art uses to select
     * colors. Warm-cool is the foundation of analogous and complementary colors.
     * See:
     * - Li-Chen Ou's Chapter 19 in Handbook of Color Psychology (2015).
     * - Josef Albers' Interaction of Color chapters 19 and 21.
     *
     * Implementation of Ou, Woodcock and Wright's algorithm, which uses
     * L*a*b* / LCH color space.
     * Return value has these properties:
     * - Values below 0 are cool, above 0 are warm.
     * - Lower bound: -0.52 - (chroma ^ 1.07 / 20). L*a*b* chroma is infinite.
     *   Assuming max of 130 chroma, -9.66.
     * - Upper bound: -0.52 + (chroma ^ 1.07 / 20). L*a*b* chroma is infinite.
     *   Assuming max of 130 chroma, 8.61.
     */
    static rawTemperature(color) {
      const lab = labFromArgb(color.toInt());
      const hue = sanitizeDegreesDouble(Math.atan2(lab[2], lab[1]) * 180 / Math.PI);
      const chroma = Math.sqrt(lab[1] * lab[1] + lab[2] * lab[2]);
      const temperature = -0.5 + 0.02 * Math.pow(chroma, 1.07) * Math.cos(sanitizeDegreesDouble(hue - 50) * Math.PI / 180);
      return temperature;
    }
  };

  // node_modules/@material/material-color-utilities/dynamiccolor/contrast_curve.js
  var ContrastCurve = class {
    /**
     * Creates a `ContrastCurve` object.
     *
     * @param low Value for contrast level -1.0
     * @param normal Value for contrast level 0.0
     * @param medium Value for contrast level 0.5
     * @param high Value for contrast level 1.0
     */
    constructor(low, normal, medium, high) {
      this.low = low;
      this.normal = normal;
      this.medium = medium;
      this.high = high;
    }
    /**
     * Returns the value at a given contrast level.
     *
     * @param contrastLevel The contrast level. 0.0 is the default (normal); -1.0
     *     is the lowest; 1.0 is the highest.
     * @return The value. For contrast ratios, a number between 1.0 and 21.0.
     */
    get(contrastLevel) {
      if (contrastLevel <= -1) {
        return this.low;
      } else if (contrastLevel < 0) {
        return lerp(this.low, this.normal, (contrastLevel - -1) / 1);
      } else if (contrastLevel < 0.5) {
        return lerp(this.normal, this.medium, (contrastLevel - 0) / 0.5);
      } else if (contrastLevel < 1) {
        return lerp(this.medium, this.high, (contrastLevel - 0.5) / 0.5);
      } else {
        return this.high;
      }
    }
  };

  // node_modules/@material/material-color-utilities/dynamiccolor/tone_delta_pair.js
  var ToneDeltaPair = class {
    /**
     * Documents a constraint in tone distance between two DynamicColors.
     *
     * The polarity is an adjective that describes "A", compared to "B".
     *
     * For instance, ToneDeltaPair(A, B, 15, 'darker', 'exact') states that
     * A's tone should be exactly 15 darker than B's.
     *
     * 'relative_darker' and 'relative_lighter' describes the tone adjustment
     * relative to the surface color trend (white in light mode; black in dark
     * mode). For instance, ToneDeltaPair(A, B, 10, 'relative_lighter',
     * 'farther') states that A should be at least 10 lighter than B in light
     * mode, and at least 10 darker than B in dark mode.
     *
     * @param roleA The first role in a pair.
     * @param roleB The second role in a pair.
     * @param delta Required difference between tones. Absolute value, negative
     * values have undefined behavior.
     * @param polarity The relative relation between tones of roleA and roleB,
     * as described above.
     * @param constraint How to fulfill the tone delta pair constraint.
     * @param stayTogether Whether these two roles should stay on the same side
     * of the "awkward zone" (T50-59). This is necessary for certain cases where
     * one role has two backgrounds.
     */
    constructor(roleA, roleB, delta, polarity, stayTogether, constraint) {
      this.roleA = roleA;
      this.roleB = roleB;
      this.delta = delta;
      this.polarity = polarity;
      this.stayTogether = stayTogether;
      this.constraint = constraint;
      this.constraint = constraint ?? "exact";
    }
  };

  // node_modules/@material/material-color-utilities/dynamiccolor/variant.js
  var Variant;
  (function(Variant2) {
    Variant2[Variant2["MONOCHROME"] = 0] = "MONOCHROME";
    Variant2[Variant2["NEUTRAL"] = 1] = "NEUTRAL";
    Variant2[Variant2["TONAL_SPOT"] = 2] = "TONAL_SPOT";
    Variant2[Variant2["VIBRANT"] = 3] = "VIBRANT";
    Variant2[Variant2["EXPRESSIVE"] = 4] = "EXPRESSIVE";
    Variant2[Variant2["FIDELITY"] = 5] = "FIDELITY";
    Variant2[Variant2["CONTENT"] = 6] = "CONTENT";
    Variant2[Variant2["RAINBOW"] = 7] = "RAINBOW";
    Variant2[Variant2["FRUIT_SALAD"] = 8] = "FRUIT_SALAD";
  })(Variant || (Variant = {}));

  // node_modules/@material/material-color-utilities/dynamiccolor/color_spec_2021.js
  function isFidelity(scheme) {
    return scheme.variant === Variant.FIDELITY || scheme.variant === Variant.CONTENT;
  }
  function isMonochrome(scheme) {
    return scheme.variant === Variant.MONOCHROME;
  }
  function findDesiredChromaByTone(hue, chroma, tone, byDecreasingTone) {
    let answer = tone;
    let closestToChroma = Hct.from(hue, chroma, tone);
    if (closestToChroma.chroma < chroma) {
      let chromaPeak = closestToChroma.chroma;
      while (closestToChroma.chroma < chroma) {
        answer += byDecreasingTone ? -1 : 1;
        const potentialSolution = Hct.from(hue, chroma, answer);
        if (chromaPeak > potentialSolution.chroma) {
          break;
        }
        if (Math.abs(potentialSolution.chroma - chroma) < 0.4) {
          break;
        }
        const potentialDelta = Math.abs(potentialSolution.chroma - chroma);
        const currentDelta = Math.abs(closestToChroma.chroma - chroma);
        if (potentialDelta < currentDelta) {
          closestToChroma = potentialSolution;
        }
        chromaPeak = Math.max(chromaPeak, potentialSolution.chroma);
      }
    }
    return answer;
  }
  var ColorSpecDelegateImpl2021 = class {
    ////////////////////////////////////////////////////////////////
    // Main Palettes                                              //
    ////////////////////////////////////////////////////////////////
    primaryPaletteKeyColor() {
      return DynamicColor.fromPalette({
        name: "primary_palette_key_color",
        palette: (s) => s.primaryPalette,
        tone: (s) => s.primaryPalette.keyColor.tone
      });
    }
    secondaryPaletteKeyColor() {
      return DynamicColor.fromPalette({
        name: "secondary_palette_key_color",
        palette: (s) => s.secondaryPalette,
        tone: (s) => s.secondaryPalette.keyColor.tone
      });
    }
    tertiaryPaletteKeyColor() {
      return DynamicColor.fromPalette({
        name: "tertiary_palette_key_color",
        palette: (s) => s.tertiaryPalette,
        tone: (s) => s.tertiaryPalette.keyColor.tone
      });
    }
    neutralPaletteKeyColor() {
      return DynamicColor.fromPalette({
        name: "neutral_palette_key_color",
        palette: (s) => s.neutralPalette,
        tone: (s) => s.neutralPalette.keyColor.tone
      });
    }
    neutralVariantPaletteKeyColor() {
      return DynamicColor.fromPalette({
        name: "neutral_variant_palette_key_color",
        palette: (s) => s.neutralVariantPalette,
        tone: (s) => s.neutralVariantPalette.keyColor.tone
      });
    }
    errorPaletteKeyColor() {
      return DynamicColor.fromPalette({
        name: "error_palette_key_color",
        palette: (s) => s.errorPalette,
        tone: (s) => s.errorPalette.keyColor.tone
      });
    }
    ////////////////////////////////////////////////////////////////
    // Surfaces [S]                                               //
    ////////////////////////////////////////////////////////////////
    background() {
      return DynamicColor.fromPalette({
        name: "background",
        palette: (s) => s.neutralPalette,
        tone: (s) => s.isDark ? 6 : 98,
        isBackground: true
      });
    }
    onBackground() {
      return DynamicColor.fromPalette({
        name: "on_background",
        palette: (s) => s.neutralPalette,
        tone: (s) => s.isDark ? 90 : 10,
        background: (s) => this.background(),
        contrastCurve: (s) => new ContrastCurve(3, 3, 4.5, 7)
      });
    }
    surface() {
      return DynamicColor.fromPalette({
        name: "surface",
        palette: (s) => s.neutralPalette,
        tone: (s) => s.isDark ? 6 : 98,
        isBackground: true
      });
    }
    surfaceDim() {
      return DynamicColor.fromPalette({
        name: "surface_dim",
        palette: (s) => s.neutralPalette,
        tone: (s) => s.isDark ? 6 : new ContrastCurve(87, 87, 80, 75).get(s.contrastLevel),
        isBackground: true
      });
    }
    surfaceBright() {
      return DynamicColor.fromPalette({
        name: "surface_bright",
        palette: (s) => s.neutralPalette,
        tone: (s) => s.isDark ? new ContrastCurve(24, 24, 29, 34).get(s.contrastLevel) : 98,
        isBackground: true
      });
    }
    surfaceContainerLowest() {
      return DynamicColor.fromPalette({
        name: "surface_container_lowest",
        palette: (s) => s.neutralPalette,
        tone: (s) => s.isDark ? new ContrastCurve(4, 4, 2, 0).get(s.contrastLevel) : 100,
        isBackground: true
      });
    }
    surfaceContainerLow() {
      return DynamicColor.fromPalette({
        name: "surface_container_low",
        palette: (s) => s.neutralPalette,
        tone: (s) => s.isDark ? new ContrastCurve(10, 10, 11, 12).get(s.contrastLevel) : new ContrastCurve(96, 96, 96, 95).get(s.contrastLevel),
        isBackground: true
      });
    }
    surfaceContainer() {
      return DynamicColor.fromPalette({
        name: "surface_container",
        palette: (s) => s.neutralPalette,
        tone: (s) => s.isDark ? new ContrastCurve(12, 12, 16, 20).get(s.contrastLevel) : new ContrastCurve(94, 94, 92, 90).get(s.contrastLevel),
        isBackground: true
      });
    }
    surfaceContainerHigh() {
      return DynamicColor.fromPalette({
        name: "surface_container_high",
        palette: (s) => s.neutralPalette,
        tone: (s) => s.isDark ? new ContrastCurve(17, 17, 21, 25).get(s.contrastLevel) : new ContrastCurve(92, 92, 88, 85).get(s.contrastLevel),
        isBackground: true
      });
    }
    surfaceContainerHighest() {
      return DynamicColor.fromPalette({
        name: "surface_container_highest",
        palette: (s) => s.neutralPalette,
        tone: (s) => s.isDark ? new ContrastCurve(22, 22, 26, 30).get(s.contrastLevel) : new ContrastCurve(90, 90, 84, 80).get(s.contrastLevel),
        isBackground: true
      });
    }
    onSurface() {
      return DynamicColor.fromPalette({
        name: "on_surface",
        palette: (s) => s.neutralPalette,
        tone: (s) => s.isDark ? 90 : 10,
        background: (s) => this.highestSurface(s),
        contrastCurve: (s) => new ContrastCurve(4.5, 7, 11, 21)
      });
    }
    surfaceVariant() {
      return DynamicColor.fromPalette({
        name: "surface_variant",
        palette: (s) => s.neutralVariantPalette,
        tone: (s) => s.isDark ? 30 : 90,
        isBackground: true
      });
    }
    onSurfaceVariant() {
      return DynamicColor.fromPalette({
        name: "on_surface_variant",
        palette: (s) => s.neutralVariantPalette,
        tone: (s) => s.isDark ? 80 : 30,
        background: (s) => this.highestSurface(s),
        contrastCurve: (s) => new ContrastCurve(3, 4.5, 7, 11)
      });
    }
    inverseSurface() {
      return DynamicColor.fromPalette({
        name: "inverse_surface",
        palette: (s) => s.neutralPalette,
        tone: (s) => s.isDark ? 90 : 20,
        isBackground: true
      });
    }
    inverseOnSurface() {
      return DynamicColor.fromPalette({
        name: "inverse_on_surface",
        palette: (s) => s.neutralPalette,
        tone: (s) => s.isDark ? 20 : 95,
        background: (s) => this.inverseSurface(),
        contrastCurve: (s) => new ContrastCurve(4.5, 7, 11, 21)
      });
    }
    outline() {
      return DynamicColor.fromPalette({
        name: "outline",
        palette: (s) => s.neutralVariantPalette,
        tone: (s) => s.isDark ? 60 : 50,
        background: (s) => this.highestSurface(s),
        contrastCurve: (s) => new ContrastCurve(1.5, 3, 4.5, 7)
      });
    }
    outlineVariant() {
      return DynamicColor.fromPalette({
        name: "outline_variant",
        palette: (s) => s.neutralVariantPalette,
        tone: (s) => s.isDark ? 30 : 80,
        background: (s) => this.highestSurface(s),
        contrastCurve: (s) => new ContrastCurve(1, 1, 3, 4.5)
      });
    }
    shadow() {
      return DynamicColor.fromPalette({
        name: "shadow",
        palette: (s) => s.neutralPalette,
        tone: (s) => 0
      });
    }
    scrim() {
      return DynamicColor.fromPalette({
        name: "scrim",
        palette: (s) => s.neutralPalette,
        tone: (s) => 0
      });
    }
    surfaceTint() {
      return DynamicColor.fromPalette({
        name: "surface_tint",
        palette: (s) => s.primaryPalette,
        tone: (s) => s.isDark ? 80 : 40,
        isBackground: true
      });
    }
    ////////////////////////////////////////////////////////////////
    // Primary [P].                                               //
    ////////////////////////////////////////////////////////////////
    primary() {
      return DynamicColor.fromPalette({
        name: "primary",
        palette: (s) => s.primaryPalette,
        tone: (s) => {
          if (isMonochrome(s)) {
            return s.isDark ? 100 : 0;
          }
          return s.isDark ? 80 : 40;
        },
        isBackground: true,
        background: (s) => this.highestSurface(s),
        contrastCurve: (s) => new ContrastCurve(3, 4.5, 7, 7),
        toneDeltaPair: (s) => new ToneDeltaPair(this.primaryContainer(), this.primary(), 10, "nearer", false)
      });
    }
    primaryDim() {
      return void 0;
    }
    onPrimary() {
      return DynamicColor.fromPalette({
        name: "on_primary",
        palette: (s) => s.primaryPalette,
        tone: (s) => {
          if (isMonochrome(s)) {
            return s.isDark ? 10 : 90;
          }
          return s.isDark ? 20 : 100;
        },
        background: (s) => this.primary(),
        contrastCurve: (s) => new ContrastCurve(4.5, 7, 11, 21)
      });
    }
    primaryContainer() {
      return DynamicColor.fromPalette({
        name: "primary_container",
        palette: (s) => s.primaryPalette,
        tone: (s) => {
          if (isFidelity(s)) {
            return s.sourceColorHct.tone;
          }
          if (isMonochrome(s)) {
            return s.isDark ? 85 : 25;
          }
          return s.isDark ? 30 : 90;
        },
        isBackground: true,
        background: (s) => this.highestSurface(s),
        contrastCurve: (s) => new ContrastCurve(1, 1, 3, 4.5),
        toneDeltaPair: (s) => new ToneDeltaPair(this.primaryContainer(), this.primary(), 10, "nearer", false)
      });
    }
    onPrimaryContainer() {
      return DynamicColor.fromPalette({
        name: "on_primary_container",
        palette: (s) => s.primaryPalette,
        tone: (s) => {
          if (isFidelity(s)) {
            return DynamicColor.foregroundTone(this.primaryContainer().tone(s), 4.5);
          }
          if (isMonochrome(s)) {
            return s.isDark ? 0 : 100;
          }
          return s.isDark ? 90 : 30;
        },
        background: (s) => this.primaryContainer(),
        contrastCurve: (s) => new ContrastCurve(3, 4.5, 7, 11)
      });
    }
    inversePrimary() {
      return DynamicColor.fromPalette({
        name: "inverse_primary",
        palette: (s) => s.primaryPalette,
        tone: (s) => s.isDark ? 40 : 80,
        background: (s) => this.inverseSurface(),
        contrastCurve: (s) => new ContrastCurve(3, 4.5, 7, 7)
      });
    }
    /////////////////////////////////////////////////////////////////
    // Secondary [Q].                                              //
    /////////////////////////////////////////////////////////////////
    secondary() {
      return DynamicColor.fromPalette({
        name: "secondary",
        palette: (s) => s.secondaryPalette,
        tone: (s) => s.isDark ? 80 : 40,
        isBackground: true,
        background: (s) => this.highestSurface(s),
        contrastCurve: (s) => new ContrastCurve(3, 4.5, 7, 7),
        toneDeltaPair: (s) => new ToneDeltaPair(this.secondaryContainer(), this.secondary(), 10, "nearer", false)
      });
    }
    secondaryDim() {
      return void 0;
    }
    onSecondary() {
      return DynamicColor.fromPalette({
        name: "on_secondary",
        palette: (s) => s.secondaryPalette,
        tone: (s) => {
          if (isMonochrome(s)) {
            return s.isDark ? 10 : 100;
          } else {
            return s.isDark ? 20 : 100;
          }
        },
        background: (s) => this.secondary(),
        contrastCurve: (s) => new ContrastCurve(4.5, 7, 11, 21)
      });
    }
    secondaryContainer() {
      return DynamicColor.fromPalette({
        name: "secondary_container",
        palette: (s) => s.secondaryPalette,
        tone: (s) => {
          const initialTone = s.isDark ? 30 : 90;
          if (isMonochrome(s)) {
            return s.isDark ? 30 : 85;
          }
          if (!isFidelity(s)) {
            return initialTone;
          }
          return findDesiredChromaByTone(s.secondaryPalette.hue, s.secondaryPalette.chroma, initialTone, s.isDark ? false : true);
        },
        isBackground: true,
        background: (s) => this.highestSurface(s),
        contrastCurve: (s) => new ContrastCurve(1, 1, 3, 4.5),
        toneDeltaPair: (s) => new ToneDeltaPair(this.secondaryContainer(), this.secondary(), 10, "nearer", false)
      });
    }
    onSecondaryContainer() {
      return DynamicColor.fromPalette({
        name: "on_secondary_container",
        palette: (s) => s.secondaryPalette,
        tone: (s) => {
          if (isMonochrome(s)) {
            return s.isDark ? 90 : 10;
          }
          if (!isFidelity(s)) {
            return s.isDark ? 90 : 30;
          }
          return DynamicColor.foregroundTone(this.secondaryContainer().tone(s), 4.5);
        },
        background: (s) => this.secondaryContainer(),
        contrastCurve: (s) => new ContrastCurve(3, 4.5, 7, 11)
      });
    }
    /////////////////////////////////////////////////////////////////
    // Tertiary [T].                                               //
    /////////////////////////////////////////////////////////////////
    tertiary() {
      return DynamicColor.fromPalette({
        name: "tertiary",
        palette: (s) => s.tertiaryPalette,
        tone: (s) => {
          if (isMonochrome(s)) {
            return s.isDark ? 90 : 25;
          }
          return s.isDark ? 80 : 40;
        },
        isBackground: true,
        background: (s) => this.highestSurface(s),
        contrastCurve: (s) => new ContrastCurve(3, 4.5, 7, 7),
        toneDeltaPair: (s) => new ToneDeltaPair(this.tertiaryContainer(), this.tertiary(), 10, "nearer", false)
      });
    }
    tertiaryDim() {
      return void 0;
    }
    onTertiary() {
      return DynamicColor.fromPalette({
        name: "on_tertiary",
        palette: (s) => s.tertiaryPalette,
        tone: (s) => {
          if (isMonochrome(s)) {
            return s.isDark ? 10 : 90;
          }
          return s.isDark ? 20 : 100;
        },
        background: (s) => this.tertiary(),
        contrastCurve: (s) => new ContrastCurve(4.5, 7, 11, 21)
      });
    }
    tertiaryContainer() {
      return DynamicColor.fromPalette({
        name: "tertiary_container",
        palette: (s) => s.tertiaryPalette,
        tone: (s) => {
          if (isMonochrome(s)) {
            return s.isDark ? 60 : 49;
          }
          if (!isFidelity(s)) {
            return s.isDark ? 30 : 90;
          }
          const proposedHct = s.tertiaryPalette.getHct(s.sourceColorHct.tone);
          return DislikeAnalyzer.fixIfDisliked(proposedHct).tone;
        },
        isBackground: true,
        background: (s) => this.highestSurface(s),
        contrastCurve: (s) => new ContrastCurve(1, 1, 3, 4.5),
        toneDeltaPair: (s) => new ToneDeltaPair(this.tertiaryContainer(), this.tertiary(), 10, "nearer", false)
      });
    }
    onTertiaryContainer() {
      return DynamicColor.fromPalette({
        name: "on_tertiary_container",
        palette: (s) => s.tertiaryPalette,
        tone: (s) => {
          if (isMonochrome(s)) {
            return s.isDark ? 0 : 100;
          }
          if (!isFidelity(s)) {
            return s.isDark ? 90 : 30;
          }
          return DynamicColor.foregroundTone(this.tertiaryContainer().tone(s), 4.5);
        },
        background: (s) => this.tertiaryContainer(),
        contrastCurve: (s) => new ContrastCurve(3, 4.5, 7, 11)
      });
    }
    //////////////////////////////////////////////////////////////////
    // Error [E].                                                   //
    //////////////////////////////////////////////////////////////////
    error() {
      return DynamicColor.fromPalette({
        name: "error",
        palette: (s) => s.errorPalette,
        tone: (s) => s.isDark ? 80 : 40,
        isBackground: true,
        background: (s) => this.highestSurface(s),
        contrastCurve: (s) => new ContrastCurve(3, 4.5, 7, 7),
        toneDeltaPair: (s) => new ToneDeltaPair(this.errorContainer(), this.error(), 10, "nearer", false)
      });
    }
    errorDim() {
      return void 0;
    }
    onError() {
      return DynamicColor.fromPalette({
        name: "on_error",
        palette: (s) => s.errorPalette,
        tone: (s) => s.isDark ? 20 : 100,
        background: (s) => this.error(),
        contrastCurve: (s) => new ContrastCurve(4.5, 7, 11, 21)
      });
    }
    errorContainer() {
      return DynamicColor.fromPalette({
        name: "error_container",
        palette: (s) => s.errorPalette,
        tone: (s) => s.isDark ? 30 : 90,
        isBackground: true,
        background: (s) => this.highestSurface(s),
        contrastCurve: (s) => new ContrastCurve(1, 1, 3, 4.5),
        toneDeltaPair: (s) => new ToneDeltaPair(this.errorContainer(), this.error(), 10, "nearer", false)
      });
    }
    onErrorContainer() {
      return DynamicColor.fromPalette({
        name: "on_error_container",
        palette: (s) => s.errorPalette,
        tone: (s) => {
          if (isMonochrome(s)) {
            return s.isDark ? 90 : 10;
          }
          return s.isDark ? 90 : 30;
        },
        background: (s) => this.errorContainer(),
        contrastCurve: (s) => new ContrastCurve(3, 4.5, 7, 11)
      });
    }
    //////////////////////////////////////////////////////////////////
    // Primary Fixed [PF]                                           //
    //////////////////////////////////////////////////////////////////
    primaryFixed() {
      return DynamicColor.fromPalette({
        name: "primary_fixed",
        palette: (s) => s.primaryPalette,
        tone: (s) => isMonochrome(s) ? 40 : 90,
        isBackground: true,
        background: (s) => this.highestSurface(s),
        contrastCurve: (s) => new ContrastCurve(1, 1, 3, 4.5),
        toneDeltaPair: (s) => new ToneDeltaPair(this.primaryFixed(), this.primaryFixedDim(), 10, "lighter", true)
      });
    }
    primaryFixedDim() {
      return DynamicColor.fromPalette({
        name: "primary_fixed_dim",
        palette: (s) => s.primaryPalette,
        tone: (s) => isMonochrome(s) ? 30 : 80,
        isBackground: true,
        background: (s) => this.highestSurface(s),
        contrastCurve: (s) => new ContrastCurve(1, 1, 3, 4.5),
        toneDeltaPair: (s) => new ToneDeltaPair(this.primaryFixed(), this.primaryFixedDim(), 10, "lighter", true)
      });
    }
    onPrimaryFixed() {
      return DynamicColor.fromPalette({
        name: "on_primary_fixed",
        palette: (s) => s.primaryPalette,
        tone: (s) => isMonochrome(s) ? 100 : 10,
        background: (s) => this.primaryFixedDim(),
        secondBackground: (s) => this.primaryFixed(),
        contrastCurve: (s) => new ContrastCurve(4.5, 7, 11, 21)
      });
    }
    onPrimaryFixedVariant() {
      return DynamicColor.fromPalette({
        name: "on_primary_fixed_variant",
        palette: (s) => s.primaryPalette,
        tone: (s) => isMonochrome(s) ? 90 : 30,
        background: (s) => this.primaryFixedDim(),
        secondBackground: (s) => this.primaryFixed(),
        contrastCurve: (s) => new ContrastCurve(3, 4.5, 7, 11)
      });
    }
    ///////////////////////////////////////////////////////////////////
    // Secondary Fixed [QF]                                          //
    ///////////////////////////////////////////////////////////////////
    secondaryFixed() {
      return DynamicColor.fromPalette({
        name: "secondary_fixed",
        palette: (s) => s.secondaryPalette,
        tone: (s) => isMonochrome(s) ? 80 : 90,
        isBackground: true,
        background: (s) => this.highestSurface(s),
        contrastCurve: (s) => new ContrastCurve(1, 1, 3, 4.5),
        toneDeltaPair: (s) => new ToneDeltaPair(this.secondaryFixed(), this.secondaryFixedDim(), 10, "lighter", true)
      });
    }
    secondaryFixedDim() {
      return DynamicColor.fromPalette({
        name: "secondary_fixed_dim",
        palette: (s) => s.secondaryPalette,
        tone: (s) => isMonochrome(s) ? 70 : 80,
        isBackground: true,
        background: (s) => this.highestSurface(s),
        contrastCurve: (s) => new ContrastCurve(1, 1, 3, 4.5),
        toneDeltaPair: (s) => new ToneDeltaPair(this.secondaryFixed(), this.secondaryFixedDim(), 10, "lighter", true)
      });
    }
    onSecondaryFixed() {
      return DynamicColor.fromPalette({
        name: "on_secondary_fixed",
        palette: (s) => s.secondaryPalette,
        tone: (s) => 10,
        background: (s) => this.secondaryFixedDim(),
        secondBackground: (s) => this.secondaryFixed(),
        contrastCurve: (s) => new ContrastCurve(4.5, 7, 11, 21)
      });
    }
    onSecondaryFixedVariant() {
      return DynamicColor.fromPalette({
        name: "on_secondary_fixed_variant",
        palette: (s) => s.secondaryPalette,
        tone: (s) => isMonochrome(s) ? 25 : 30,
        background: (s) => this.secondaryFixedDim(),
        secondBackground: (s) => this.secondaryFixed(),
        contrastCurve: (s) => new ContrastCurve(3, 4.5, 7, 11)
      });
    }
    /////////////////////////////////////////////////////////////////
    // Tertiary Fixed [TF]                                         //
    /////////////////////////////////////////////////////////////////
    tertiaryFixed() {
      return DynamicColor.fromPalette({
        name: "tertiary_fixed",
        palette: (s) => s.tertiaryPalette,
        tone: (s) => isMonochrome(s) ? 40 : 90,
        isBackground: true,
        background: (s) => this.highestSurface(s),
        contrastCurve: (s) => new ContrastCurve(1, 1, 3, 4.5),
        toneDeltaPair: (s) => new ToneDeltaPair(this.tertiaryFixed(), this.tertiaryFixedDim(), 10, "lighter", true)
      });
    }
    tertiaryFixedDim() {
      return DynamicColor.fromPalette({
        name: "tertiary_fixed_dim",
        palette: (s) => s.tertiaryPalette,
        tone: (s) => isMonochrome(s) ? 30 : 80,
        isBackground: true,
        background: (s) => this.highestSurface(s),
        contrastCurve: (s) => new ContrastCurve(1, 1, 3, 4.5),
        toneDeltaPair: (s) => new ToneDeltaPair(this.tertiaryFixed(), this.tertiaryFixedDim(), 10, "lighter", true)
      });
    }
    onTertiaryFixed() {
      return DynamicColor.fromPalette({
        name: "on_tertiary_fixed",
        palette: (s) => s.tertiaryPalette,
        tone: (s) => isMonochrome(s) ? 100 : 10,
        background: (s) => this.tertiaryFixedDim(),
        secondBackground: (s) => this.tertiaryFixed(),
        contrastCurve: (s) => new ContrastCurve(4.5, 7, 11, 21)
      });
    }
    onTertiaryFixedVariant() {
      return DynamicColor.fromPalette({
        name: "on_tertiary_fixed_variant",
        palette: (s) => s.tertiaryPalette,
        tone: (s) => isMonochrome(s) ? 90 : 30,
        background: (s) => this.tertiaryFixedDim(),
        secondBackground: (s) => this.tertiaryFixed(),
        contrastCurve: (s) => new ContrastCurve(3, 4.5, 7, 11)
      });
    }
    ////////////////////////////////////////////////////////////////
    // Other                                                      //
    ////////////////////////////////////////////////////////////////
    highestSurface(s) {
      return s.isDark ? this.surfaceBright() : this.surfaceDim();
    }
  };

  // node_modules/@material/material-color-utilities/dynamiccolor/color_spec_2025.js
  function tMaxC(palette, lowerBound = 0, upperBound = 100, chromaMultiplier = 1) {
    let answer = findBestToneForChroma(palette.hue, palette.chroma * chromaMultiplier, 100, true);
    return clampDouble(lowerBound, upperBound, answer);
  }
  function tMinC(palette, lowerBound = 0, upperBound = 100) {
    let answer = findBestToneForChroma(palette.hue, palette.chroma, 0, false);
    return clampDouble(lowerBound, upperBound, answer);
  }
  function findBestToneForChroma(hue, chroma, tone, byDecreasingTone) {
    let answer = tone;
    let bestCandidate = Hct.from(hue, chroma, answer);
    while (bestCandidate.chroma < chroma) {
      if (tone < 0 || tone > 100) {
        break;
      }
      tone += byDecreasingTone ? -1 : 1;
      const newCandidate = Hct.from(hue, chroma, tone);
      if (bestCandidate.chroma < newCandidate.chroma) {
        bestCandidate = newCandidate;
        answer = tone;
      }
    }
    return answer;
  }
  function getCurve(defaultContrast) {
    if (defaultContrast === 1.5) {
      return new ContrastCurve(1.5, 1.5, 3, 5.5);
    } else if (defaultContrast === 3) {
      return new ContrastCurve(3, 3, 4.5, 7);
    } else if (defaultContrast === 4.5) {
      return new ContrastCurve(4.5, 4.5, 7, 11);
    } else if (defaultContrast === 6) {
      return new ContrastCurve(6, 6, 7, 11);
    } else if (defaultContrast === 7) {
      return new ContrastCurve(7, 7, 11, 21);
    } else if (defaultContrast === 9) {
      return new ContrastCurve(9, 9, 11, 21);
    } else if (defaultContrast === 11) {
      return new ContrastCurve(11, 11, 21, 21);
    } else if (defaultContrast === 21) {
      return new ContrastCurve(21, 21, 21, 21);
    } else {
      return new ContrastCurve(defaultContrast, defaultContrast, 7, 21);
    }
  }
  var ColorSpecDelegateImpl2025 = class extends ColorSpecDelegateImpl2021 {
    ////////////////////////////////////////////////////////////////
    // Surfaces [S]                                               //
    ////////////////////////////////////////////////////////////////
    surface() {
      const color2025 = DynamicColor.fromPalette({
        name: "surface",
        palette: (s) => s.neutralPalette,
        tone: (s) => {
          super.surface().tone(s);
          if (s.platform === "phone") {
            if (s.isDark) {
              return 4;
            } else {
              if (Hct.isYellow(s.neutralPalette.hue)) {
                return 99;
              } else if (s.variant === Variant.VIBRANT) {
                return 97;
              } else {
                return 98;
              }
            }
          } else {
            return 0;
          }
        },
        isBackground: true
      });
      return extendSpecVersion(super.surface(), "2025", color2025);
    }
    surfaceDim() {
      const color2025 = DynamicColor.fromPalette({
        name: "surface_dim",
        palette: (s) => s.neutralPalette,
        tone: (s) => {
          if (s.isDark) {
            return 4;
          } else {
            if (Hct.isYellow(s.neutralPalette.hue)) {
              return 90;
            } else if (s.variant === Variant.VIBRANT) {
              return 85;
            } else {
              return 87;
            }
          }
        },
        isBackground: true,
        chromaMultiplier: (s) => {
          if (!s.isDark) {
            if (s.variant === Variant.NEUTRAL) {
              return 2.5;
            } else if (s.variant === Variant.TONAL_SPOT) {
              return 1.7;
            } else if (s.variant === Variant.EXPRESSIVE) {
              return Hct.isYellow(s.neutralPalette.hue) ? 2.7 : 1.75;
            } else if (s.variant === Variant.VIBRANT) {
              return 1.36;
            }
          }
          return 1;
        }
      });
      return extendSpecVersion(super.surfaceDim(), "2025", color2025);
    }
    surfaceBright() {
      const color2025 = DynamicColor.fromPalette({
        name: "surface_bright",
        palette: (s) => s.neutralPalette,
        tone: (s) => {
          if (s.isDark) {
            return 18;
          } else {
            if (Hct.isYellow(s.neutralPalette.hue)) {
              return 99;
            } else if (s.variant === Variant.VIBRANT) {
              return 97;
            } else {
              return 98;
            }
          }
        },
        isBackground: true,
        chromaMultiplier: (s) => {
          if (s.isDark) {
            if (s.variant === Variant.NEUTRAL) {
              return 2.5;
            } else if (s.variant === Variant.TONAL_SPOT) {
              return 1.7;
            } else if (s.variant === Variant.EXPRESSIVE) {
              return Hct.isYellow(s.neutralPalette.hue) ? 2.7 : 1.75;
            } else if (s.variant === Variant.VIBRANT) {
              return 1.36;
            }
          }
          return 1;
        }
      });
      return extendSpecVersion(super.surfaceBright(), "2025", color2025);
    }
    surfaceContainerLowest() {
      const color2025 = DynamicColor.fromPalette({
        name: "surface_container_lowest",
        palette: (s) => s.neutralPalette,
        tone: (s) => s.isDark ? 0 : 100,
        isBackground: true
      });
      return extendSpecVersion(super.surfaceContainerLowest(), "2025", color2025);
    }
    surfaceContainerLow() {
      const color2025 = DynamicColor.fromPalette({
        name: "surface_container_low",
        palette: (s) => s.neutralPalette,
        tone: (s) => {
          if (s.platform === "phone") {
            if (s.isDark) {
              return 6;
            } else {
              if (Hct.isYellow(s.neutralPalette.hue)) {
                return 98;
              } else if (s.variant === Variant.VIBRANT) {
                return 95;
              } else {
                return 96;
              }
            }
          } else {
            return 15;
          }
        },
        isBackground: true,
        chromaMultiplier: (s) => {
          if (s.platform === "phone") {
            if (s.variant === Variant.NEUTRAL) {
              return 1.3;
            } else if (s.variant === Variant.TONAL_SPOT) {
              return 1.25;
            } else if (s.variant === Variant.EXPRESSIVE) {
              return Hct.isYellow(s.neutralPalette.hue) ? 1.3 : 1.15;
            } else if (s.variant === Variant.VIBRANT) {
              return 1.08;
            }
          }
          return 1;
        }
      });
      return extendSpecVersion(super.surfaceContainerLow(), "2025", color2025);
    }
    surfaceContainer() {
      const color2025 = DynamicColor.fromPalette({
        name: "surface_container",
        palette: (s) => s.neutralPalette,
        tone: (s) => {
          if (s.platform === "phone") {
            if (s.isDark) {
              return 9;
            } else {
              if (Hct.isYellow(s.neutralPalette.hue)) {
                return 96;
              } else if (s.variant === Variant.VIBRANT) {
                return 92;
              } else {
                return 94;
              }
            }
          } else {
            return 20;
          }
        },
        isBackground: true,
        chromaMultiplier: (s) => {
          if (s.platform === "phone") {
            if (s.variant === Variant.NEUTRAL) {
              return 1.6;
            } else if (s.variant === Variant.TONAL_SPOT) {
              return 1.4;
            } else if (s.variant === Variant.EXPRESSIVE) {
              return Hct.isYellow(s.neutralPalette.hue) ? 1.6 : 1.3;
            } else if (s.variant === Variant.VIBRANT) {
              return 1.15;
            }
          }
          return 1;
        }
      });
      return extendSpecVersion(super.surfaceContainer(), "2025", color2025);
    }
    surfaceContainerHigh() {
      const color2025 = DynamicColor.fromPalette({
        name: "surface_container_high",
        palette: (s) => s.neutralPalette,
        tone: (s) => {
          if (s.platform === "phone") {
            if (s.isDark) {
              return 12;
            } else {
              if (Hct.isYellow(s.neutralPalette.hue)) {
                return 94;
              } else if (s.variant === Variant.VIBRANT) {
                return 90;
              } else {
                return 92;
              }
            }
          } else {
            return 25;
          }
        },
        isBackground: true,
        chromaMultiplier: (s) => {
          if (s.platform === "phone") {
            if (s.variant === Variant.NEUTRAL) {
              return 1.9;
            } else if (s.variant === Variant.TONAL_SPOT) {
              return 1.5;
            } else if (s.variant === Variant.EXPRESSIVE) {
              return Hct.isYellow(s.neutralPalette.hue) ? 1.95 : 1.45;
            } else if (s.variant === Variant.VIBRANT) {
              return 1.22;
            }
          }
          return 1;
        }
      });
      return extendSpecVersion(super.surfaceContainerHigh(), "2025", color2025);
    }
    surfaceContainerHighest() {
      const color2025 = DynamicColor.fromPalette({
        name: "surface_container_highest",
        palette: (s) => s.neutralPalette,
        tone: (s) => {
          if (s.isDark) {
            return 15;
          } else {
            if (Hct.isYellow(s.neutralPalette.hue)) {
              return 92;
            } else if (s.variant === Variant.VIBRANT) {
              return 88;
            } else {
              return 90;
            }
          }
        },
        isBackground: true,
        chromaMultiplier: (s) => {
          if (s.variant === Variant.NEUTRAL) {
            return 2.2;
          } else if (s.variant === Variant.TONAL_SPOT) {
            return 1.7;
          } else if (s.variant === Variant.EXPRESSIVE) {
            return Hct.isYellow(s.neutralPalette.hue) ? 2.3 : 1.6;
          } else if (s.variant === Variant.VIBRANT) {
            return 1.29;
          } else {
            return 1;
          }
        }
      });
      return extendSpecVersion(super.surfaceContainerHighest(), "2025", color2025);
    }
    onSurface() {
      const color2025 = DynamicColor.fromPalette({
        name: "on_surface",
        palette: (s) => s.neutralPalette,
        tone: (s) => {
          if (s.variant === Variant.VIBRANT) {
            return tMaxC(s.neutralPalette, 0, 100, 1.1);
          } else {
            return DynamicColor.getInitialToneFromBackground((s2) => s2.platform === "phone" ? this.highestSurface(s2) : this.surfaceContainerHigh())(s);
          }
        },
        chromaMultiplier: (s) => {
          if (s.platform === "phone") {
            if (s.variant === Variant.NEUTRAL) {
              return 2.2;
            } else if (s.variant === Variant.TONAL_SPOT) {
              return 1.7;
            } else if (s.variant === Variant.EXPRESSIVE) {
              return Hct.isYellow(s.neutralPalette.hue) ? s.isDark ? 3 : 2.3 : 1.6;
            }
          }
          return 1;
        },
        background: (s) => s.platform === "phone" ? this.highestSurface(s) : this.surfaceContainerHigh(),
        contrastCurve: (s) => s.isDark && s.platform === "phone" ? getCurve(11) : getCurve(9)
      });
      return extendSpecVersion(super.onSurface(), "2025", color2025);
    }
    onSurfaceVariant() {
      const color2025 = DynamicColor.fromPalette({
        name: "on_surface_variant",
        palette: (s) => s.neutralPalette,
        chromaMultiplier: (s) => {
          if (s.platform === "phone") {
            if (s.variant === Variant.NEUTRAL) {
              return 2.2;
            } else if (s.variant === Variant.TONAL_SPOT) {
              return 1.7;
            } else if (s.variant === Variant.EXPRESSIVE) {
              return Hct.isYellow(s.neutralPalette.hue) ? s.isDark ? 3 : 2.3 : 1.6;
            }
          }
          return 1;
        },
        background: (s) => s.platform === "phone" ? this.highestSurface(s) : this.surfaceContainerHigh(),
        contrastCurve: (s) => s.platform === "phone" ? s.isDark ? getCurve(6) : getCurve(4.5) : getCurve(7)
      });
      return extendSpecVersion(super.onSurfaceVariant(), "2025", color2025);
    }
    outline() {
      const color2025 = DynamicColor.fromPalette({
        name: "outline",
        palette: (s) => s.neutralPalette,
        chromaMultiplier: (s) => {
          if (s.platform === "phone") {
            if (s.variant === Variant.NEUTRAL) {
              return 2.2;
            } else if (s.variant === Variant.TONAL_SPOT) {
              return 1.7;
            } else if (s.variant === Variant.EXPRESSIVE) {
              return Hct.isYellow(s.neutralPalette.hue) ? s.isDark ? 3 : 2.3 : 1.6;
            }
          }
          return 1;
        },
        background: (s) => s.platform === "phone" ? this.highestSurface(s) : this.surfaceContainerHigh(),
        contrastCurve: (s) => s.platform === "phone" ? getCurve(3) : getCurve(4.5)
      });
      return extendSpecVersion(super.outline(), "2025", color2025);
    }
    outlineVariant() {
      const color2025 = DynamicColor.fromPalette({
        name: "outline_variant",
        palette: (s) => s.neutralPalette,
        chromaMultiplier: (s) => {
          if (s.platform === "phone") {
            if (s.variant === Variant.NEUTRAL) {
              return 2.2;
            } else if (s.variant === Variant.TONAL_SPOT) {
              return 1.7;
            } else if (s.variant === Variant.EXPRESSIVE) {
              return Hct.isYellow(s.neutralPalette.hue) ? s.isDark ? 3 : 2.3 : 1.6;
            }
          }
          return 1;
        },
        background: (s) => s.platform === "phone" ? this.highestSurface(s) : this.surfaceContainerHigh(),
        contrastCurve: (s) => s.platform === "phone" ? getCurve(1.5) : getCurve(3)
      });
      return extendSpecVersion(super.outlineVariant(), "2025", color2025);
    }
    inverseSurface() {
      const color2025 = DynamicColor.fromPalette({
        name: "inverse_surface",
        palette: (s) => s.neutralPalette,
        tone: (s) => s.isDark ? 98 : 4,
        isBackground: true
      });
      return extendSpecVersion(super.inverseSurface(), "2025", color2025);
    }
    inverseOnSurface() {
      const color2025 = DynamicColor.fromPalette({
        name: "inverse_on_surface",
        palette: (s) => s.neutralPalette,
        background: (s) => this.inverseSurface(),
        contrastCurve: (s) => getCurve(7)
      });
      return extendSpecVersion(super.inverseOnSurface(), "2025", color2025);
    }
    ////////////////////////////////////////////////////////////////
    // Primaries [P]                                              //
    ////////////////////////////////////////////////////////////////
    primary() {
      const color2025 = DynamicColor.fromPalette({
        name: "primary",
        palette: (s) => s.primaryPalette,
        tone: (s) => {
          if (s.variant === Variant.NEUTRAL) {
            if (s.platform === "phone") {
              return s.isDark ? 80 : 40;
            } else {
              return 90;
            }
          } else if (s.variant === Variant.TONAL_SPOT) {
            if (s.platform === "phone") {
              if (s.isDark) {
                return 80;
              } else {
                return tMaxC(s.primaryPalette);
              }
            } else {
              return tMaxC(s.primaryPalette, 0, 90);
            }
          } else if (s.variant === Variant.EXPRESSIVE) {
            if (s.platform === "phone") {
              return tMaxC(s.primaryPalette, 0, Hct.isYellow(s.primaryPalette.hue) ? 25 : Hct.isCyan(s.primaryPalette.hue) ? 88 : 98);
            } else {
              return tMaxC(s.primaryPalette);
            }
          } else {
            if (s.platform === "phone") {
              return tMaxC(s.primaryPalette, 0, Hct.isCyan(s.primaryPalette.hue) ? 88 : 98);
            } else {
              return tMaxC(s.primaryPalette);
            }
          }
        },
        isBackground: true,
        background: (s) => s.platform === "phone" ? this.highestSurface(s) : this.surfaceContainerHigh(),
        contrastCurve: (s) => s.platform === "phone" ? getCurve(4.5) : getCurve(7),
        toneDeltaPair: (s) => s.platform === "phone" ? new ToneDeltaPair(this.primaryContainer(), this.primary(), 5, "relative_lighter", true, "farther") : void 0
      });
      return extendSpecVersion(super.primary(), "2025", color2025);
    }
    primaryDim() {
      return DynamicColor.fromPalette({
        name: "primary_dim",
        palette: (s) => s.primaryPalette,
        tone: (s) => {
          if (s.variant === Variant.NEUTRAL) {
            return 85;
          } else if (s.variant === Variant.TONAL_SPOT) {
            return tMaxC(s.primaryPalette, 0, 90);
          } else {
            return tMaxC(s.primaryPalette);
          }
        },
        isBackground: true,
        background: (s) => this.surfaceContainerHigh(),
        contrastCurve: (s) => getCurve(4.5),
        toneDeltaPair: (s) => new ToneDeltaPair(this.primaryDim(), this.primary(), 5, "darker", true, "farther")
      });
    }
    onPrimary() {
      const color2025 = DynamicColor.fromPalette({
        name: "on_primary",
        palette: (s) => s.primaryPalette,
        background: (s) => s.platform === "phone" ? this.primary() : this.primaryDim(),
        contrastCurve: (s) => s.platform === "phone" ? getCurve(6) : getCurve(7)
      });
      return extendSpecVersion(super.onPrimary(), "2025", color2025);
    }
    primaryContainer() {
      const color2025 = DynamicColor.fromPalette({
        name: "primary_container",
        palette: (s) => s.primaryPalette,
        tone: (s) => {
          if (s.platform === "watch") {
            return 30;
          } else if (s.variant === Variant.NEUTRAL) {
            return s.isDark ? 30 : 90;
          } else if (s.variant === Variant.TONAL_SPOT) {
            return s.isDark ? tMinC(s.primaryPalette, 35, 93) : tMaxC(s.primaryPalette, 0, 90);
          } else if (s.variant === Variant.EXPRESSIVE) {
            return s.isDark ? tMaxC(s.primaryPalette, 30, 93) : tMaxC(s.primaryPalette, 78, Hct.isCyan(s.primaryPalette.hue) ? 88 : 90);
          } else {
            return s.isDark ? tMinC(s.primaryPalette, 66, 93) : tMaxC(s.primaryPalette, 66, Hct.isCyan(s.primaryPalette.hue) ? 88 : 93);
          }
        },
        isBackground: true,
        background: (s) => s.platform === "phone" ? this.highestSurface(s) : void 0,
        toneDeltaPair: (s) => s.platform === "phone" ? void 0 : new ToneDeltaPair(this.primaryContainer(), this.primaryDim(), 10, "darker", true, "farther"),
        contrastCurve: (s) => s.platform === "phone" && s.contrastLevel > 0 ? getCurve(1.5) : void 0
      });
      return extendSpecVersion(super.primaryContainer(), "2025", color2025);
    }
    onPrimaryContainer() {
      const color2025 = DynamicColor.fromPalette({
        name: "on_primary_container",
        palette: (s) => s.primaryPalette,
        background: (s) => this.primaryContainer(),
        contrastCurve: (s) => s.platform === "phone" ? getCurve(6) : getCurve(7)
      });
      return extendSpecVersion(super.onPrimaryContainer(), "2025", color2025);
    }
    primaryFixed() {
      const color2025 = DynamicColor.fromPalette({
        name: "primary_fixed",
        palette: (s) => s.primaryPalette,
        tone: (s) => {
          let tempS = Object.assign({}, s, { isDark: false, contrastLevel: 0 });
          return this.primaryContainer().getTone(tempS);
        },
        isBackground: true,
        background: (s) => s.platform === "phone" ? this.highestSurface(s) : void 0,
        contrastCurve: (s) => s.platform === "phone" && s.contrastLevel > 0 ? getCurve(1.5) : void 0
      });
      return extendSpecVersion(super.primaryFixed(), "2025", color2025);
    }
    primaryFixedDim() {
      const color2025 = DynamicColor.fromPalette({
        name: "primary_fixed_dim",
        palette: (s) => s.primaryPalette,
        tone: (s) => this.primaryFixed().getTone(s),
        isBackground: true,
        toneDeltaPair: (s) => new ToneDeltaPair(this.primaryFixedDim(), this.primaryFixed(), 5, "darker", true, "exact")
      });
      return extendSpecVersion(super.primaryFixedDim(), "2025", color2025);
    }
    onPrimaryFixed() {
      const color2025 = DynamicColor.fromPalette({
        name: "on_primary_fixed",
        palette: (s) => s.primaryPalette,
        background: (s) => this.primaryFixedDim(),
        contrastCurve: (s) => getCurve(7)
      });
      return extendSpecVersion(super.onPrimaryFixed(), "2025", color2025);
    }
    onPrimaryFixedVariant() {
      const color2025 = DynamicColor.fromPalette({
        name: "on_primary_fixed_variant",
        palette: (s) => s.primaryPalette,
        background: (s) => this.primaryFixedDim(),
        contrastCurve: (s) => getCurve(4.5)
      });
      return extendSpecVersion(super.onPrimaryFixedVariant(), "2025", color2025);
    }
    inversePrimary() {
      const color2025 = DynamicColor.fromPalette({
        name: "inverse_primary",
        palette: (s) => s.primaryPalette,
        tone: (s) => tMaxC(s.primaryPalette),
        background: (s) => this.inverseSurface(),
        contrastCurve: (s) => s.platform === "phone" ? getCurve(6) : getCurve(7)
      });
      return extendSpecVersion(super.inversePrimary(), "2025", color2025);
    }
    ////////////////////////////////////////////////////////////////
    // Secondaries [Q]                                            //
    ////////////////////////////////////////////////////////////////
    secondary() {
      const color2025 = DynamicColor.fromPalette({
        name: "secondary",
        palette: (s) => s.secondaryPalette,
        tone: (s) => {
          if (s.platform === "watch") {
            return s.variant === Variant.NEUTRAL ? 90 : tMaxC(s.secondaryPalette, 0, 90);
          } else if (s.variant === Variant.NEUTRAL) {
            return s.isDark ? tMinC(s.secondaryPalette, 0, 98) : tMaxC(s.secondaryPalette);
          } else if (s.variant === Variant.VIBRANT) {
            return tMaxC(s.secondaryPalette, 0, s.isDark ? 90 : 98);
          } else {
            return s.isDark ? 80 : tMaxC(s.secondaryPalette);
          }
        },
        isBackground: true,
        background: (s) => s.platform === "phone" ? this.highestSurface(s) : this.surfaceContainerHigh(),
        contrastCurve: (s) => s.platform === "phone" ? getCurve(4.5) : getCurve(7),
        toneDeltaPair: (s) => s.platform === "phone" ? new ToneDeltaPair(this.secondaryContainer(), this.secondary(), 5, "relative_lighter", true, "farther") : void 0
      });
      return extendSpecVersion(super.secondary(), "2025", color2025);
    }
    secondaryDim() {
      return DynamicColor.fromPalette({
        name: "secondary_dim",
        palette: (s) => s.secondaryPalette,
        tone: (s) => {
          if (s.variant === Variant.NEUTRAL) {
            return 85;
          } else {
            return tMaxC(s.secondaryPalette, 0, 90);
          }
        },
        isBackground: true,
        background: (s) => this.surfaceContainerHigh(),
        contrastCurve: (s) => getCurve(4.5),
        toneDeltaPair: (s) => new ToneDeltaPair(this.secondaryDim(), this.secondary(), 5, "darker", true, "farther")
      });
    }
    onSecondary() {
      const color2025 = DynamicColor.fromPalette({
        name: "on_secondary",
        palette: (s) => s.secondaryPalette,
        background: (s) => s.platform === "phone" ? this.secondary() : this.secondaryDim(),
        contrastCurve: (s) => s.platform === "phone" ? getCurve(6) : getCurve(7)
      });
      return extendSpecVersion(super.onSecondary(), "2025", color2025);
    }
    secondaryContainer() {
      const color2025 = DynamicColor.fromPalette({
        name: "secondary_container",
        palette: (s) => s.secondaryPalette,
        tone: (s) => {
          if (s.platform === "watch") {
            return 30;
          } else if (s.variant === Variant.VIBRANT) {
            return s.isDark ? tMinC(s.secondaryPalette, 30, 40) : tMaxC(s.secondaryPalette, 84, 90);
          } else if (s.variant === Variant.EXPRESSIVE) {
            return s.isDark ? 15 : tMaxC(s.secondaryPalette, 90, 95);
          } else {
            return s.isDark ? 25 : 90;
          }
        },
        isBackground: true,
        background: (s) => s.platform === "phone" ? this.highestSurface(s) : void 0,
        toneDeltaPair: (s) => s.platform === "watch" ? new ToneDeltaPair(this.secondaryContainer(), this.secondaryDim(), 10, "darker", true, "farther") : void 0,
        contrastCurve: (s) => s.platform === "phone" && s.contrastLevel > 0 ? getCurve(1.5) : void 0
      });
      return extendSpecVersion(super.secondaryContainer(), "2025", color2025);
    }
    onSecondaryContainer() {
      const color2025 = DynamicColor.fromPalette({
        name: "on_secondary_container",
        palette: (s) => s.secondaryPalette,
        background: (s) => this.secondaryContainer(),
        contrastCurve: (s) => s.platform === "phone" ? getCurve(6) : getCurve(7)
      });
      return extendSpecVersion(super.onSecondaryContainer(), "2025", color2025);
    }
    secondaryFixed() {
      const color2025 = DynamicColor.fromPalette({
        name: "secondary_fixed",
        palette: (s) => s.secondaryPalette,
        tone: (s) => {
          let tempS = Object.assign({}, s, { isDark: false, contrastLevel: 0 });
          return this.secondaryContainer().getTone(tempS);
        },
        isBackground: true,
        background: (s) => s.platform === "phone" ? this.highestSurface(s) : void 0,
        contrastCurve: (s) => s.platform === "phone" && s.contrastLevel > 0 ? getCurve(1.5) : void 0
      });
      return extendSpecVersion(super.secondaryFixed(), "2025", color2025);
    }
    secondaryFixedDim() {
      const color2025 = DynamicColor.fromPalette({
        name: "secondary_fixed_dim",
        palette: (s) => s.secondaryPalette,
        tone: (s) => this.secondaryFixed().getTone(s),
        isBackground: true,
        toneDeltaPair: (s) => new ToneDeltaPair(this.secondaryFixedDim(), this.secondaryFixed(), 5, "darker", true, "exact")
      });
      return extendSpecVersion(super.secondaryFixedDim(), "2025", color2025);
    }
    onSecondaryFixed() {
      const color2025 = DynamicColor.fromPalette({
        name: "on_secondary_fixed",
        palette: (s) => s.secondaryPalette,
        background: (s) => this.secondaryFixedDim(),
        contrastCurve: (s) => getCurve(7)
      });
      return extendSpecVersion(super.onSecondaryFixed(), "2025", color2025);
    }
    onSecondaryFixedVariant() {
      const color2025 = DynamicColor.fromPalette({
        name: "on_secondary_fixed_variant",
        palette: (s) => s.secondaryPalette,
        background: (s) => this.secondaryFixedDim(),
        contrastCurve: (s) => getCurve(4.5)
      });
      return extendSpecVersion(super.onSecondaryFixedVariant(), "2025", color2025);
    }
    ////////////////////////////////////////////////////////////////
    // Tertiaries [T]                                             //
    ////////////////////////////////////////////////////////////////
    tertiary() {
      const color2025 = DynamicColor.fromPalette({
        name: "tertiary",
        palette: (s) => s.tertiaryPalette,
        tone: (s) => {
          if (s.platform === "watch") {
            return s.variant === Variant.TONAL_SPOT ? tMaxC(s.tertiaryPalette, 0, 90) : tMaxC(s.tertiaryPalette);
          } else if (s.variant === Variant.EXPRESSIVE || s.variant === Variant.VIBRANT) {
            return tMaxC(s.tertiaryPalette, 0, Hct.isCyan(s.tertiaryPalette.hue) ? 88 : s.isDark ? 98 : 100);
          } else {
            return s.isDark ? tMaxC(s.tertiaryPalette, 0, 98) : tMaxC(s.tertiaryPalette);
          }
        },
        isBackground: true,
        background: (s) => s.platform === "phone" ? this.highestSurface(s) : this.surfaceContainerHigh(),
        contrastCurve: (s) => s.platform === "phone" ? getCurve(4.5) : getCurve(7),
        toneDeltaPair: (s) => s.platform === "phone" ? new ToneDeltaPair(this.tertiaryContainer(), this.tertiary(), 5, "relative_lighter", true, "farther") : void 0
      });
      return extendSpecVersion(super.tertiary(), "2025", color2025);
    }
    tertiaryDim() {
      return DynamicColor.fromPalette({
        name: "tertiary_dim",
        palette: (s) => s.tertiaryPalette,
        tone: (s) => {
          if (s.variant === Variant.TONAL_SPOT) {
            return tMaxC(s.tertiaryPalette, 0, 90);
          } else {
            return tMaxC(s.tertiaryPalette);
          }
        },
        isBackground: true,
        background: (s) => this.surfaceContainerHigh(),
        contrastCurve: (s) => getCurve(4.5),
        toneDeltaPair: (s) => new ToneDeltaPair(this.tertiaryDim(), this.tertiary(), 5, "darker", true, "farther")
      });
    }
    onTertiary() {
      const color2025 = DynamicColor.fromPalette({
        name: "on_tertiary",
        palette: (s) => s.tertiaryPalette,
        background: (s) => s.platform === "phone" ? this.tertiary() : this.tertiaryDim(),
        contrastCurve: (s) => s.platform === "phone" ? getCurve(6) : getCurve(7)
      });
      return extendSpecVersion(super.onTertiary(), "2025", color2025);
    }
    tertiaryContainer() {
      const color2025 = DynamicColor.fromPalette({
        name: "tertiary_container",
        palette: (s) => s.tertiaryPalette,
        tone: (s) => {
          if (s.platform === "watch") {
            return s.variant === Variant.TONAL_SPOT ? tMaxC(s.tertiaryPalette, 0, 90) : tMaxC(s.tertiaryPalette);
          } else {
            if (s.variant === Variant.NEUTRAL) {
              return s.isDark ? tMaxC(s.tertiaryPalette, 0, 93) : tMaxC(s.tertiaryPalette, 0, 96);
            } else if (s.variant === Variant.TONAL_SPOT) {
              return tMaxC(s.tertiaryPalette, 0, s.isDark ? 93 : 100);
            } else if (s.variant === Variant.EXPRESSIVE) {
              return tMaxC(s.tertiaryPalette, 75, Hct.isCyan(s.tertiaryPalette.hue) ? 88 : s.isDark ? 93 : 100);
            } else {
              return s.isDark ? tMaxC(s.tertiaryPalette, 0, 93) : tMaxC(s.tertiaryPalette, 72, 100);
            }
          }
        },
        isBackground: true,
        background: (s) => s.platform === "phone" ? this.highestSurface(s) : void 0,
        toneDeltaPair: (s) => s.platform === "watch" ? new ToneDeltaPair(this.tertiaryContainer(), this.tertiaryDim(), 10, "darker", true, "farther") : void 0,
        contrastCurve: (s) => s.platform === "phone" && s.contrastLevel > 0 ? getCurve(1.5) : void 0
      });
      return extendSpecVersion(super.tertiaryContainer(), "2025", color2025);
    }
    onTertiaryContainer() {
      const color2025 = DynamicColor.fromPalette({
        name: "on_tertiary_container",
        palette: (s) => s.tertiaryPalette,
        background: (s) => this.tertiaryContainer(),
        contrastCurve: (s) => s.platform === "phone" ? getCurve(6) : getCurve(7)
      });
      return extendSpecVersion(super.onTertiaryContainer(), "2025", color2025);
    }
    tertiaryFixed() {
      const color2025 = DynamicColor.fromPalette({
        name: "tertiary_fixed",
        palette: (s) => s.tertiaryPalette,
        tone: (s) => {
          let tempS = Object.assign({}, s, { isDark: false, contrastLevel: 0 });
          return this.tertiaryContainer().getTone(tempS);
        },
        isBackground: true,
        background: (s) => s.platform === "phone" ? this.highestSurface(s) : void 0,
        contrastCurve: (s) => s.platform === "phone" && s.contrastLevel > 0 ? getCurve(1.5) : void 0
      });
      return extendSpecVersion(super.tertiaryFixed(), "2025", color2025);
    }
    tertiaryFixedDim() {
      const color2025 = DynamicColor.fromPalette({
        name: "tertiary_fixed_dim",
        palette: (s) => s.tertiaryPalette,
        tone: (s) => this.tertiaryFixed().getTone(s),
        isBackground: true,
        toneDeltaPair: (s) => new ToneDeltaPair(this.tertiaryFixedDim(), this.tertiaryFixed(), 5, "darker", true, "exact")
      });
      return extendSpecVersion(super.tertiaryFixedDim(), "2025", color2025);
    }
    onTertiaryFixed() {
      const color2025 = DynamicColor.fromPalette({
        name: "on_tertiary_fixed",
        palette: (s) => s.tertiaryPalette,
        background: (s) => this.tertiaryFixedDim(),
        contrastCurve: (s) => getCurve(7)
      });
      return extendSpecVersion(super.onTertiaryFixed(), "2025", color2025);
    }
    onTertiaryFixedVariant() {
      const color2025 = DynamicColor.fromPalette({
        name: "on_tertiary_fixed_variant",
        palette: (s) => s.tertiaryPalette,
        background: (s) => this.tertiaryFixedDim(),
        contrastCurve: (s) => getCurve(4.5)
      });
      return extendSpecVersion(super.onTertiaryFixedVariant(), "2025", color2025);
    }
    ////////////////////////////////////////////////////////////////
    // Errors [E]                                                 //
    ////////////////////////////////////////////////////////////////
    error() {
      const color2025 = DynamicColor.fromPalette({
        name: "error",
        palette: (s) => s.errorPalette,
        tone: (s) => {
          if (s.platform === "phone") {
            return s.isDark ? tMinC(s.errorPalette, 0, 98) : tMaxC(s.errorPalette);
          } else {
            return tMinC(s.errorPalette);
          }
        },
        isBackground: true,
        background: (s) => s.platform === "phone" ? this.highestSurface(s) : this.surfaceContainerHigh(),
        contrastCurve: (s) => s.platform === "phone" ? getCurve(4.5) : getCurve(7),
        toneDeltaPair: (s) => s.platform === "phone" ? new ToneDeltaPair(this.errorContainer(), this.error(), 5, "relative_lighter", true, "farther") : void 0
      });
      return extendSpecVersion(super.error(), "2025", color2025);
    }
    errorDim() {
      return DynamicColor.fromPalette({
        name: "error_dim",
        palette: (s) => s.errorPalette,
        tone: (s) => tMinC(s.errorPalette),
        isBackground: true,
        background: (s) => this.surfaceContainerHigh(),
        contrastCurve: (s) => getCurve(4.5),
        toneDeltaPair: (s) => new ToneDeltaPair(this.errorDim(), this.error(), 5, "darker", true, "farther")
      });
    }
    onError() {
      const color2025 = DynamicColor.fromPalette({
        name: "on_error",
        palette: (s) => s.errorPalette,
        background: (s) => s.platform === "phone" ? this.error() : this.errorDim(),
        contrastCurve: (s) => s.platform === "phone" ? getCurve(6) : getCurve(7)
      });
      return extendSpecVersion(super.onError(), "2025", color2025);
    }
    errorContainer() {
      const color2025 = DynamicColor.fromPalette({
        name: "error_container",
        palette: (s) => s.errorPalette,
        tone: (s) => {
          if (s.platform === "watch") {
            return 30;
          } else {
            return s.isDark ? tMinC(s.errorPalette, 30, 93) : tMaxC(s.errorPalette, 0, 90);
          }
        },
        isBackground: true,
        background: (s) => s.platform === "phone" ? this.highestSurface(s) : void 0,
        toneDeltaPair: (s) => s.platform === "watch" ? new ToneDeltaPair(this.errorContainer(), this.errorDim(), 10, "darker", true, "farther") : void 0,
        contrastCurve: (s) => s.platform === "phone" && s.contrastLevel > 0 ? getCurve(1.5) : void 0
      });
      return extendSpecVersion(super.errorContainer(), "2025", color2025);
    }
    onErrorContainer() {
      const color2025 = DynamicColor.fromPalette({
        name: "on_error_container",
        palette: (s) => s.errorPalette,
        background: (s) => this.errorContainer(),
        contrastCurve: (s) => s.platform === "phone" ? getCurve(4.5) : getCurve(7)
      });
      return extendSpecVersion(super.onErrorContainer(), "2025", color2025);
    }
    /////////////////////////////////////////////////////////////////
    // Remapped Colors                                             //
    /////////////////////////////////////////////////////////////////
    surfaceVariant() {
      const color2025 = Object.assign(this.surfaceContainerHighest().clone(), { name: "surface_variant" });
      return extendSpecVersion(super.surfaceVariant(), "2025", color2025);
    }
    surfaceTint() {
      const color2025 = Object.assign(this.primary().clone(), { name: "surface_tint" });
      return extendSpecVersion(super.surfaceTint(), "2025", color2025);
    }
    background() {
      const color2025 = Object.assign(this.surface().clone(), { name: "background" });
      return extendSpecVersion(super.background(), "2025", color2025);
    }
    onBackground() {
      const color2025 = Object.assign(this.onSurface().clone(), {
        name: "on_background",
        tone: (s) => {
          return s.platform === "watch" ? 100 : this.onSurface().getTone(s);
        }
      });
      return extendSpecVersion(super.onBackground(), "2025", color2025);
    }
  };

  // node_modules/@material/material-color-utilities/dynamiccolor/material_dynamic_colors.js
  var MaterialDynamicColors = class _MaterialDynamicColors {
    constructor() {
      this.allColors = [
        this.background(),
        this.onBackground(),
        this.surface(),
        this.surfaceDim(),
        this.surfaceBright(),
        this.surfaceContainerLowest(),
        this.surfaceContainerLow(),
        this.surfaceContainer(),
        this.surfaceContainerHigh(),
        this.surfaceContainerHighest(),
        this.onSurface(),
        this.onSurfaceVariant(),
        this.outline(),
        this.outlineVariant(),
        this.inverseSurface(),
        this.inverseOnSurface(),
        this.primary(),
        this.primaryDim(),
        this.onPrimary(),
        this.primaryContainer(),
        this.onPrimaryContainer(),
        this.primaryFixed(),
        this.primaryFixedDim(),
        this.onPrimaryFixed(),
        this.onPrimaryFixedVariant(),
        this.inversePrimary(),
        this.secondary(),
        this.secondaryDim(),
        this.onSecondary(),
        this.secondaryContainer(),
        this.onSecondaryContainer(),
        this.secondaryFixed(),
        this.secondaryFixedDim(),
        this.onSecondaryFixed(),
        this.onSecondaryFixedVariant(),
        this.tertiary(),
        this.tertiaryDim(),
        this.onTertiary(),
        this.tertiaryContainer(),
        this.onTertiaryContainer(),
        this.tertiaryFixed(),
        this.tertiaryFixedDim(),
        this.onTertiaryFixed(),
        this.onTertiaryFixedVariant(),
        this.error(),
        this.errorDim(),
        this.onError(),
        this.errorContainer(),
        this.onErrorContainer()
      ].filter((c) => c !== void 0);
    }
    highestSurface(s) {
      return _MaterialDynamicColors.colorSpec.highestSurface(s);
    }
    ////////////////////////////////////////////////////////////////
    // Main Palettes                                              //
    ////////////////////////////////////////////////////////////////
    primaryPaletteKeyColor() {
      return _MaterialDynamicColors.colorSpec.primaryPaletteKeyColor();
    }
    secondaryPaletteKeyColor() {
      return _MaterialDynamicColors.colorSpec.secondaryPaletteKeyColor();
    }
    tertiaryPaletteKeyColor() {
      return _MaterialDynamicColors.colorSpec.tertiaryPaletteKeyColor();
    }
    neutralPaletteKeyColor() {
      return _MaterialDynamicColors.colorSpec.neutralPaletteKeyColor();
    }
    neutralVariantPaletteKeyColor() {
      return _MaterialDynamicColors.colorSpec.neutralVariantPaletteKeyColor();
    }
    errorPaletteKeyColor() {
      return _MaterialDynamicColors.colorSpec.errorPaletteKeyColor();
    }
    ////////////////////////////////////////////////////////////////
    // Surfaces [S]                                               //
    ////////////////////////////////////////////////////////////////
    background() {
      return _MaterialDynamicColors.colorSpec.background();
    }
    onBackground() {
      return _MaterialDynamicColors.colorSpec.onBackground();
    }
    surface() {
      return _MaterialDynamicColors.colorSpec.surface();
    }
    surfaceDim() {
      return _MaterialDynamicColors.colorSpec.surfaceDim();
    }
    surfaceBright() {
      return _MaterialDynamicColors.colorSpec.surfaceBright();
    }
    surfaceContainerLowest() {
      return _MaterialDynamicColors.colorSpec.surfaceContainerLowest();
    }
    surfaceContainerLow() {
      return _MaterialDynamicColors.colorSpec.surfaceContainerLow();
    }
    surfaceContainer() {
      return _MaterialDynamicColors.colorSpec.surfaceContainer();
    }
    surfaceContainerHigh() {
      return _MaterialDynamicColors.colorSpec.surfaceContainerHigh();
    }
    surfaceContainerHighest() {
      return _MaterialDynamicColors.colorSpec.surfaceContainerHighest();
    }
    onSurface() {
      return _MaterialDynamicColors.colorSpec.onSurface();
    }
    surfaceVariant() {
      return _MaterialDynamicColors.colorSpec.surfaceVariant();
    }
    onSurfaceVariant() {
      return _MaterialDynamicColors.colorSpec.onSurfaceVariant();
    }
    outline() {
      return _MaterialDynamicColors.colorSpec.outline();
    }
    outlineVariant() {
      return _MaterialDynamicColors.colorSpec.outlineVariant();
    }
    inverseSurface() {
      return _MaterialDynamicColors.colorSpec.inverseSurface();
    }
    inverseOnSurface() {
      return _MaterialDynamicColors.colorSpec.inverseOnSurface();
    }
    shadow() {
      return _MaterialDynamicColors.colorSpec.shadow();
    }
    scrim() {
      return _MaterialDynamicColors.colorSpec.scrim();
    }
    surfaceTint() {
      return _MaterialDynamicColors.colorSpec.surfaceTint();
    }
    ////////////////////////////////////////////////////////////////
    // Primaries [P]                                              //
    ////////////////////////////////////////////////////////////////
    primary() {
      return _MaterialDynamicColors.colorSpec.primary();
    }
    primaryDim() {
      return _MaterialDynamicColors.colorSpec.primaryDim();
    }
    onPrimary() {
      return _MaterialDynamicColors.colorSpec.onPrimary();
    }
    primaryContainer() {
      return _MaterialDynamicColors.colorSpec.primaryContainer();
    }
    onPrimaryContainer() {
      return _MaterialDynamicColors.colorSpec.onPrimaryContainer();
    }
    inversePrimary() {
      return _MaterialDynamicColors.colorSpec.inversePrimary();
    }
    /////////////////////////////////////////////////////////////////
    // Primary Fixed [PF]                                          //
    /////////////////////////////////////////////////////////////////
    primaryFixed() {
      return _MaterialDynamicColors.colorSpec.primaryFixed();
    }
    primaryFixedDim() {
      return _MaterialDynamicColors.colorSpec.primaryFixedDim();
    }
    onPrimaryFixed() {
      return _MaterialDynamicColors.colorSpec.onPrimaryFixed();
    }
    onPrimaryFixedVariant() {
      return _MaterialDynamicColors.colorSpec.onPrimaryFixedVariant();
    }
    ////////////////////////////////////////////////////////////////
    // Secondaries [Q]                                            //
    ////////////////////////////////////////////////////////////////
    secondary() {
      return _MaterialDynamicColors.colorSpec.secondary();
    }
    secondaryDim() {
      return _MaterialDynamicColors.colorSpec.secondaryDim();
    }
    onSecondary() {
      return _MaterialDynamicColors.colorSpec.onSecondary();
    }
    secondaryContainer() {
      return _MaterialDynamicColors.colorSpec.secondaryContainer();
    }
    onSecondaryContainer() {
      return _MaterialDynamicColors.colorSpec.onSecondaryContainer();
    }
    /////////////////////////////////////////////////////////////////
    // Secondary Fixed [QF]                                        //
    /////////////////////////////////////////////////////////////////
    secondaryFixed() {
      return _MaterialDynamicColors.colorSpec.secondaryFixed();
    }
    secondaryFixedDim() {
      return _MaterialDynamicColors.colorSpec.secondaryFixedDim();
    }
    onSecondaryFixed() {
      return _MaterialDynamicColors.colorSpec.onSecondaryFixed();
    }
    onSecondaryFixedVariant() {
      return _MaterialDynamicColors.colorSpec.onSecondaryFixedVariant();
    }
    ////////////////////////////////////////////////////////////////
    // Tertiaries [T]                                             //
    ////////////////////////////////////////////////////////////////
    tertiary() {
      return _MaterialDynamicColors.colorSpec.tertiary();
    }
    tertiaryDim() {
      return _MaterialDynamicColors.colorSpec.tertiaryDim();
    }
    onTertiary() {
      return _MaterialDynamicColors.colorSpec.onTertiary();
    }
    tertiaryContainer() {
      return _MaterialDynamicColors.colorSpec.tertiaryContainer();
    }
    onTertiaryContainer() {
      return _MaterialDynamicColors.colorSpec.onTertiaryContainer();
    }
    /////////////////////////////////////////////////////////////////
    // Tertiary Fixed [TF]                                         //
    /////////////////////////////////////////////////////////////////
    tertiaryFixed() {
      return _MaterialDynamicColors.colorSpec.tertiaryFixed();
    }
    tertiaryFixedDim() {
      return _MaterialDynamicColors.colorSpec.tertiaryFixedDim();
    }
    onTertiaryFixed() {
      return _MaterialDynamicColors.colorSpec.onTertiaryFixed();
    }
    onTertiaryFixedVariant() {
      return _MaterialDynamicColors.colorSpec.onTertiaryFixedVariant();
    }
    ////////////////////////////////////////////////////////////////
    // Errors [E]                                                 //
    ////////////////////////////////////////////////////////////////
    error() {
      return _MaterialDynamicColors.colorSpec.error();
    }
    errorDim() {
      return _MaterialDynamicColors.colorSpec.errorDim();
    }
    onError() {
      return _MaterialDynamicColors.colorSpec.onError();
    }
    errorContainer() {
      return _MaterialDynamicColors.colorSpec.errorContainer();
    }
    onErrorContainer() {
      return _MaterialDynamicColors.colorSpec.onErrorContainer();
    }
    // Static variables are deprecated. Use the instance methods to get correct
    // specs based on request.
    /** @deprecated Use highestSurface() instead. */
    static highestSurface(s) {
      return _MaterialDynamicColors.colorSpec.highestSurface(s);
    }
  };
  MaterialDynamicColors.contentAccentToneDelta = 15;
  MaterialDynamicColors.colorSpec = new ColorSpecDelegateImpl2025();
  MaterialDynamicColors.primaryPaletteKeyColor = MaterialDynamicColors.colorSpec.primaryPaletteKeyColor();
  MaterialDynamicColors.secondaryPaletteKeyColor = MaterialDynamicColors.colorSpec.secondaryPaletteKeyColor();
  MaterialDynamicColors.tertiaryPaletteKeyColor = MaterialDynamicColors.colorSpec.tertiaryPaletteKeyColor();
  MaterialDynamicColors.neutralPaletteKeyColor = MaterialDynamicColors.colorSpec.neutralPaletteKeyColor();
  MaterialDynamicColors.neutralVariantPaletteKeyColor = MaterialDynamicColors.colorSpec.neutralVariantPaletteKeyColor();
  MaterialDynamicColors.background = MaterialDynamicColors.colorSpec.background();
  MaterialDynamicColors.onBackground = MaterialDynamicColors.colorSpec.onBackground();
  MaterialDynamicColors.surface = MaterialDynamicColors.colorSpec.surface();
  MaterialDynamicColors.surfaceDim = MaterialDynamicColors.colorSpec.surfaceDim();
  MaterialDynamicColors.surfaceBright = MaterialDynamicColors.colorSpec.surfaceBright();
  MaterialDynamicColors.surfaceContainerLowest = MaterialDynamicColors.colorSpec.surfaceContainerLowest();
  MaterialDynamicColors.surfaceContainerLow = MaterialDynamicColors.colorSpec.surfaceContainerLow();
  MaterialDynamicColors.surfaceContainer = MaterialDynamicColors.colorSpec.surfaceContainer();
  MaterialDynamicColors.surfaceContainerHigh = MaterialDynamicColors.colorSpec.surfaceContainerHigh();
  MaterialDynamicColors.surfaceContainerHighest = MaterialDynamicColors.colorSpec.surfaceContainerHighest();
  MaterialDynamicColors.onSurface = MaterialDynamicColors.colorSpec.onSurface();
  MaterialDynamicColors.surfaceVariant = MaterialDynamicColors.colorSpec.surfaceVariant();
  MaterialDynamicColors.onSurfaceVariant = MaterialDynamicColors.colorSpec.onSurfaceVariant();
  MaterialDynamicColors.inverseSurface = MaterialDynamicColors.colorSpec.inverseSurface();
  MaterialDynamicColors.inverseOnSurface = MaterialDynamicColors.colorSpec.inverseOnSurface();
  MaterialDynamicColors.outline = MaterialDynamicColors.colorSpec.outline();
  MaterialDynamicColors.outlineVariant = MaterialDynamicColors.colorSpec.outlineVariant();
  MaterialDynamicColors.shadow = MaterialDynamicColors.colorSpec.shadow();
  MaterialDynamicColors.scrim = MaterialDynamicColors.colorSpec.scrim();
  MaterialDynamicColors.surfaceTint = MaterialDynamicColors.colorSpec.surfaceTint();
  MaterialDynamicColors.primary = MaterialDynamicColors.colorSpec.primary();
  MaterialDynamicColors.onPrimary = MaterialDynamicColors.colorSpec.onPrimary();
  MaterialDynamicColors.primaryContainer = MaterialDynamicColors.colorSpec.primaryContainer();
  MaterialDynamicColors.onPrimaryContainer = MaterialDynamicColors.colorSpec.onPrimaryContainer();
  MaterialDynamicColors.inversePrimary = MaterialDynamicColors.colorSpec.inversePrimary();
  MaterialDynamicColors.secondary = MaterialDynamicColors.colorSpec.secondary();
  MaterialDynamicColors.onSecondary = MaterialDynamicColors.colorSpec.onSecondary();
  MaterialDynamicColors.secondaryContainer = MaterialDynamicColors.colorSpec.secondaryContainer();
  MaterialDynamicColors.onSecondaryContainer = MaterialDynamicColors.colorSpec.onSecondaryContainer();
  MaterialDynamicColors.tertiary = MaterialDynamicColors.colorSpec.tertiary();
  MaterialDynamicColors.onTertiary = MaterialDynamicColors.colorSpec.onTertiary();
  MaterialDynamicColors.tertiaryContainer = MaterialDynamicColors.colorSpec.tertiaryContainer();
  MaterialDynamicColors.onTertiaryContainer = MaterialDynamicColors.colorSpec.onTertiaryContainer();
  MaterialDynamicColors.error = MaterialDynamicColors.colorSpec.error();
  MaterialDynamicColors.onError = MaterialDynamicColors.colorSpec.onError();
  MaterialDynamicColors.errorContainer = MaterialDynamicColors.colorSpec.errorContainer();
  MaterialDynamicColors.onErrorContainer = MaterialDynamicColors.colorSpec.onErrorContainer();
  MaterialDynamicColors.primaryFixed = MaterialDynamicColors.colorSpec.primaryFixed();
  MaterialDynamicColors.primaryFixedDim = MaterialDynamicColors.colorSpec.primaryFixedDim();
  MaterialDynamicColors.onPrimaryFixed = MaterialDynamicColors.colorSpec.onPrimaryFixed();
  MaterialDynamicColors.onPrimaryFixedVariant = MaterialDynamicColors.colorSpec.onPrimaryFixedVariant();
  MaterialDynamicColors.secondaryFixed = MaterialDynamicColors.colorSpec.secondaryFixed();
  MaterialDynamicColors.secondaryFixedDim = MaterialDynamicColors.colorSpec.secondaryFixedDim();
  MaterialDynamicColors.onSecondaryFixed = MaterialDynamicColors.colorSpec.onSecondaryFixed();
  MaterialDynamicColors.onSecondaryFixedVariant = MaterialDynamicColors.colorSpec.onSecondaryFixedVariant();
  MaterialDynamicColors.tertiaryFixed = MaterialDynamicColors.colorSpec.tertiaryFixed();
  MaterialDynamicColors.tertiaryFixedDim = MaterialDynamicColors.colorSpec.tertiaryFixedDim();
  MaterialDynamicColors.onTertiaryFixed = MaterialDynamicColors.colorSpec.onTertiaryFixed();
  MaterialDynamicColors.onTertiaryFixedVariant = MaterialDynamicColors.colorSpec.onTertiaryFixedVariant();

  // node_modules/@material/material-color-utilities/dynamiccolor/dynamic_scheme.js
  var DynamicScheme = class _DynamicScheme {
    static maybeFallbackSpecVersion(specVersion, variant) {
      switch (variant) {
        case Variant.EXPRESSIVE:
        case Variant.VIBRANT:
        case Variant.TONAL_SPOT:
        case Variant.NEUTRAL:
          return specVersion;
        default:
          return "2021";
      }
    }
    constructor(args) {
      this.sourceColorArgb = args.sourceColorHct.toInt();
      this.variant = args.variant;
      this.contrastLevel = args.contrastLevel;
      this.isDark = args.isDark;
      this.platform = args.platform ?? "phone";
      this.specVersion = _DynamicScheme.maybeFallbackSpecVersion(args.specVersion ?? "2021", this.variant);
      this.sourceColorHct = args.sourceColorHct;
      this.primaryPalette = args.primaryPalette ?? getSpec2(this.specVersion).getPrimaryPalette(this.variant, args.sourceColorHct, this.isDark, this.platform, this.contrastLevel);
      this.secondaryPalette = args.secondaryPalette ?? getSpec2(this.specVersion).getSecondaryPalette(this.variant, args.sourceColorHct, this.isDark, this.platform, this.contrastLevel);
      this.tertiaryPalette = args.tertiaryPalette ?? getSpec2(this.specVersion).getTertiaryPalette(this.variant, args.sourceColorHct, this.isDark, this.platform, this.contrastLevel);
      this.neutralPalette = args.neutralPalette ?? getSpec2(this.specVersion).getNeutralPalette(this.variant, args.sourceColorHct, this.isDark, this.platform, this.contrastLevel);
      this.neutralVariantPalette = args.neutralVariantPalette ?? getSpec2(this.specVersion).getNeutralVariantPalette(this.variant, args.sourceColorHct, this.isDark, this.platform, this.contrastLevel);
      this.errorPalette = args.errorPalette ?? getSpec2(this.specVersion).getErrorPalette(this.variant, args.sourceColorHct, this.isDark, this.platform, this.contrastLevel) ?? TonalPalette.fromHueAndChroma(25, 84);
      this.colors = new MaterialDynamicColors();
    }
    toString() {
      return `Scheme: variant=${Variant[this.variant]}, mode=${this.isDark ? "dark" : "light"}, platform=${this.platform}, contrastLevel=${this.contrastLevel.toFixed(1)}, seed=${this.sourceColorHct.toString()}, specVersion=${this.specVersion}`;
    }
    /**
     * Returns a new hue based on a piecewise function and input color hue.
     *
     * For example, for the following function:
     * result = 26 if 0 <= hue < 101
     * result = 39 if 101 <= hue < 210
     * result = 28 if 210 <= hue < 360
     *
     * call the function as:
     *
     * const hueBreakpoints = [0, 101, 210, 360];
     * const hues = [26, 39, 28];
     * const result = scheme.piecewise(hue, hueBreakpoints, hues);
     *
     * @param sourceColorHct The input value.
     * @param hueBreakpoints The breakpoints, in sorted order. No default lower or
     *     upper bounds are assumed.
     * @param hues The hues that should be applied when source color's hue is >=
     *     the same index in hueBrakpoints array, and < the hue at the next index
     *     in hueBrakpoints array. Otherwise, the source color's hue is returned.
     */
    static getPiecewiseHue(sourceColorHct, hueBreakpoints, hues) {
      const size = Math.min(hueBreakpoints.length - 1, hues.length);
      const sourceHue = sourceColorHct.hue;
      for (let i = 0; i < size; i++) {
        if (sourceHue >= hueBreakpoints[i] && sourceHue < hueBreakpoints[i + 1]) {
          return sanitizeDegreesDouble(hues[i]);
        }
      }
      return sourceHue;
    }
    /**
     * Returns a shifted hue based on a piecewise function and input color hue.
     *
     * For example, for the following function:
     * result = hue + 26 if 0 <= hue < 101
     * result = hue - 39 if 101 <= hue < 210
     * result = hue + 28 if 210 <= hue < 360
     *
     * call the function as:
     *
     * const hueBreakpoints = [0, 101, 210, 360];
     * const hues = [26, -39, 28];
     * const result = scheme.getRotatedHue(hue, hueBreakpoints, hues);
     *
     * @param sourceColorHct the source color of the theme, in HCT.
     * @param hueBreakpoints The "breakpoints", i.e. the hues at which a rotation
     *     should be apply. No default lower or upper bounds are assumed.
     * @param rotations The rotation that should be applied when source color's
     *     hue is >= the same index in hues array, and < the hue at the next
     *     index in hues array. Otherwise, the source color's hue is returned.
     */
    static getRotatedHue(sourceColorHct, hueBreakpoints, rotations) {
      let rotation = _DynamicScheme.getPiecewiseHue(sourceColorHct, hueBreakpoints, rotations);
      if (Math.min(hueBreakpoints.length - 1, rotations.length) <= 0) {
        rotation = 0;
      }
      return sanitizeDegreesDouble(sourceColorHct.hue + rotation);
    }
    getArgb(dynamicColor) {
      return dynamicColor.getArgb(this);
    }
    getHct(dynamicColor) {
      return dynamicColor.getHct(this);
    }
    // Palette key colors
    get primaryPaletteKeyColor() {
      return this.getArgb(this.colors.primaryPaletteKeyColor());
    }
    get secondaryPaletteKeyColor() {
      return this.getArgb(this.colors.secondaryPaletteKeyColor());
    }
    get tertiaryPaletteKeyColor() {
      return this.getArgb(this.colors.tertiaryPaletteKeyColor());
    }
    get neutralPaletteKeyColor() {
      return this.getArgb(this.colors.neutralPaletteKeyColor());
    }
    get neutralVariantPaletteKeyColor() {
      return this.getArgb(this.colors.neutralVariantPaletteKeyColor());
    }
    get errorPaletteKeyColor() {
      return this.getArgb(this.colors.errorPaletteKeyColor());
    }
    // Surface colors
    get background() {
      return this.getArgb(this.colors.background());
    }
    get onBackground() {
      return this.getArgb(this.colors.onBackground());
    }
    get surface() {
      return this.getArgb(this.colors.surface());
    }
    get surfaceDim() {
      return this.getArgb(this.colors.surfaceDim());
    }
    get surfaceBright() {
      return this.getArgb(this.colors.surfaceBright());
    }
    get surfaceContainerLowest() {
      return this.getArgb(this.colors.surfaceContainerLowest());
    }
    get surfaceContainerLow() {
      return this.getArgb(this.colors.surfaceContainerLow());
    }
    get surfaceContainer() {
      return this.getArgb(this.colors.surfaceContainer());
    }
    get surfaceContainerHigh() {
      return this.getArgb(this.colors.surfaceContainerHigh());
    }
    get surfaceContainerHighest() {
      return this.getArgb(this.colors.surfaceContainerHighest());
    }
    get onSurface() {
      return this.getArgb(this.colors.onSurface());
    }
    get surfaceVariant() {
      return this.getArgb(this.colors.surfaceVariant());
    }
    get onSurfaceVariant() {
      return this.getArgb(this.colors.onSurfaceVariant());
    }
    get inverseSurface() {
      return this.getArgb(this.colors.inverseSurface());
    }
    get inverseOnSurface() {
      return this.getArgb(this.colors.inverseOnSurface());
    }
    get outline() {
      return this.getArgb(this.colors.outline());
    }
    get outlineVariant() {
      return this.getArgb(this.colors.outlineVariant());
    }
    get shadow() {
      return this.getArgb(this.colors.shadow());
    }
    get scrim() {
      return this.getArgb(this.colors.scrim());
    }
    get surfaceTint() {
      return this.getArgb(this.colors.surfaceTint());
    }
    // Primary colors
    get primary() {
      return this.getArgb(this.colors.primary());
    }
    get primaryDim() {
      const primaryDim = this.colors.primaryDim();
      if (primaryDim === void 0) {
        throw new Error("`primaryDim` color is undefined prior to 2025 spec.");
      }
      return this.getArgb(primaryDim);
    }
    get onPrimary() {
      return this.getArgb(this.colors.onPrimary());
    }
    get primaryContainer() {
      return this.getArgb(this.colors.primaryContainer());
    }
    get onPrimaryContainer() {
      return this.getArgb(this.colors.onPrimaryContainer());
    }
    get primaryFixed() {
      return this.getArgb(this.colors.primaryFixed());
    }
    get primaryFixedDim() {
      return this.getArgb(this.colors.primaryFixedDim());
    }
    get onPrimaryFixed() {
      return this.getArgb(this.colors.onPrimaryFixed());
    }
    get onPrimaryFixedVariant() {
      return this.getArgb(this.colors.onPrimaryFixedVariant());
    }
    get inversePrimary() {
      return this.getArgb(this.colors.inversePrimary());
    }
    // Secondary colors
    get secondary() {
      return this.getArgb(this.colors.secondary());
    }
    get secondaryDim() {
      const secondaryDim = this.colors.secondaryDim();
      if (secondaryDim === void 0) {
        throw new Error("`secondaryDim` color is undefined prior to 2025 spec.");
      }
      return this.getArgb(secondaryDim);
    }
    get onSecondary() {
      return this.getArgb(this.colors.onSecondary());
    }
    get secondaryContainer() {
      return this.getArgb(this.colors.secondaryContainer());
    }
    get onSecondaryContainer() {
      return this.getArgb(this.colors.onSecondaryContainer());
    }
    get secondaryFixed() {
      return this.getArgb(this.colors.secondaryFixed());
    }
    get secondaryFixedDim() {
      return this.getArgb(this.colors.secondaryFixedDim());
    }
    get onSecondaryFixed() {
      return this.getArgb(this.colors.onSecondaryFixed());
    }
    get onSecondaryFixedVariant() {
      return this.getArgb(this.colors.onSecondaryFixedVariant());
    }
    // Tertiary colors
    get tertiary() {
      return this.getArgb(this.colors.tertiary());
    }
    get tertiaryDim() {
      const tertiaryDim = this.colors.tertiaryDim();
      if (tertiaryDim === void 0) {
        throw new Error("`tertiaryDim` color is undefined prior to 2025 spec.");
      }
      return this.getArgb(tertiaryDim);
    }
    get onTertiary() {
      return this.getArgb(this.colors.onTertiary());
    }
    get tertiaryContainer() {
      return this.getArgb(this.colors.tertiaryContainer());
    }
    get onTertiaryContainer() {
      return this.getArgb(this.colors.onTertiaryContainer());
    }
    get tertiaryFixed() {
      return this.getArgb(this.colors.tertiaryFixed());
    }
    get tertiaryFixedDim() {
      return this.getArgb(this.colors.tertiaryFixedDim());
    }
    get onTertiaryFixed() {
      return this.getArgb(this.colors.onTertiaryFixed());
    }
    get onTertiaryFixedVariant() {
      return this.getArgb(this.colors.onTertiaryFixedVariant());
    }
    // Error colors
    get error() {
      return this.getArgb(this.colors.error());
    }
    get errorDim() {
      const errorDim = this.colors.errorDim();
      if (errorDim === void 0) {
        throw new Error("`errorDim` color is undefined prior to 2025 spec.");
      }
      return this.getArgb(errorDim);
    }
    get onError() {
      return this.getArgb(this.colors.onError());
    }
    get errorContainer() {
      return this.getArgb(this.colors.errorContainer());
    }
    get onErrorContainer() {
      return this.getArgb(this.colors.onErrorContainer());
    }
  };
  DynamicScheme.DEFAULT_SPEC_VERSION = "2021";
  DynamicScheme.DEFAULT_PLATFORM = "phone";
  var DynamicSchemePalettesDelegateImpl2021 = class {
    //////////////////////////////////////////////////////////////////
    // Scheme Palettes                                              //
    //////////////////////////////////////////////////////////////////
    getPrimaryPalette(variant, sourceColorHct, isDark, platform, contrastLevel) {
      switch (variant) {
        case Variant.CONTENT:
        case Variant.FIDELITY:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, sourceColorHct.chroma);
        case Variant.FRUIT_SALAD:
          return TonalPalette.fromHueAndChroma(sanitizeDegreesDouble(sourceColorHct.hue - 50), 48);
        case Variant.MONOCHROME:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, 0);
        case Variant.NEUTRAL:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, 12);
        case Variant.RAINBOW:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, 48);
        case Variant.TONAL_SPOT:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, 36);
        case Variant.EXPRESSIVE:
          return TonalPalette.fromHueAndChroma(sanitizeDegreesDouble(sourceColorHct.hue + 240), 40);
        case Variant.VIBRANT:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, 200);
        default:
          throw new Error(`Unsupported variant: ${variant}`);
      }
    }
    getSecondaryPalette(variant, sourceColorHct, isDark, platform, contrastLevel) {
      switch (variant) {
        case Variant.CONTENT:
        case Variant.FIDELITY:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, Math.max(sourceColorHct.chroma - 32, sourceColorHct.chroma * 0.5));
        case Variant.FRUIT_SALAD:
          return TonalPalette.fromHueAndChroma(sanitizeDegreesDouble(sourceColorHct.hue - 50), 36);
        case Variant.MONOCHROME:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, 0);
        case Variant.NEUTRAL:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, 8);
        case Variant.RAINBOW:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, 16);
        case Variant.TONAL_SPOT:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, 16);
        case Variant.EXPRESSIVE:
          return TonalPalette.fromHueAndChroma(DynamicScheme.getRotatedHue(sourceColorHct, [0, 21, 51, 121, 151, 191, 271, 321, 360], [45, 95, 45, 20, 45, 90, 45, 45, 45]), 24);
        case Variant.VIBRANT:
          return TonalPalette.fromHueAndChroma(DynamicScheme.getRotatedHue(sourceColorHct, [0, 41, 61, 101, 131, 181, 251, 301, 360], [18, 15, 10, 12, 15, 18, 15, 12, 12]), 24);
        default:
          throw new Error(`Unsupported variant: ${variant}`);
      }
    }
    getTertiaryPalette(variant, sourceColorHct, isDark, platform, contrastLevel) {
      switch (variant) {
        case Variant.CONTENT:
          return TonalPalette.fromHct(DislikeAnalyzer.fixIfDisliked(new TemperatureCache(sourceColorHct).analogous(
            /* count= */
            3,
            /* divisions= */
            6
          )[2]));
        case Variant.FIDELITY:
          return TonalPalette.fromHct(DislikeAnalyzer.fixIfDisliked(new TemperatureCache(sourceColorHct).complement));
        case Variant.FRUIT_SALAD:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, 36);
        case Variant.MONOCHROME:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, 0);
        case Variant.NEUTRAL:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, 16);
        case Variant.RAINBOW:
        case Variant.TONAL_SPOT:
          return TonalPalette.fromHueAndChroma(sanitizeDegreesDouble(sourceColorHct.hue + 60), 24);
        case Variant.EXPRESSIVE:
          return TonalPalette.fromHueAndChroma(DynamicScheme.getRotatedHue(sourceColorHct, [0, 21, 51, 121, 151, 191, 271, 321, 360], [120, 120, 20, 45, 20, 15, 20, 120, 120]), 32);
        case Variant.VIBRANT:
          return TonalPalette.fromHueAndChroma(DynamicScheme.getRotatedHue(sourceColorHct, [0, 41, 61, 101, 131, 181, 251, 301, 360], [35, 30, 20, 25, 30, 35, 30, 25, 25]), 32);
        default:
          throw new Error(`Unsupported variant: ${variant}`);
      }
    }
    getNeutralPalette(variant, sourceColorHct, isDark, platform, contrastLevel) {
      switch (variant) {
        case Variant.CONTENT:
        case Variant.FIDELITY:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, sourceColorHct.chroma / 8);
        case Variant.FRUIT_SALAD:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, 10);
        case Variant.MONOCHROME:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, 0);
        case Variant.NEUTRAL:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, 2);
        case Variant.RAINBOW:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, 0);
        case Variant.TONAL_SPOT:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, 6);
        case Variant.EXPRESSIVE:
          return TonalPalette.fromHueAndChroma(sanitizeDegreesDouble(sourceColorHct.hue + 15), 8);
        case Variant.VIBRANT:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, 10);
        default:
          throw new Error(`Unsupported variant: ${variant}`);
      }
    }
    getNeutralVariantPalette(variant, sourceColorHct, isDark, platform, contrastLevel) {
      switch (variant) {
        case Variant.CONTENT:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, sourceColorHct.chroma / 8 + 4);
        case Variant.FIDELITY:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, sourceColorHct.chroma / 8 + 4);
        case Variant.FRUIT_SALAD:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, 16);
        case Variant.MONOCHROME:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, 0);
        case Variant.NEUTRAL:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, 2);
        case Variant.RAINBOW:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, 0);
        case Variant.TONAL_SPOT:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, 8);
        case Variant.EXPRESSIVE:
          return TonalPalette.fromHueAndChroma(sanitizeDegreesDouble(sourceColorHct.hue + 15), 12);
        case Variant.VIBRANT:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, 12);
        default:
          throw new Error(`Unsupported variant: ${variant}`);
      }
    }
    getErrorPalette(variant, sourceColorHct, isDark, platform, contrastLevel) {
      return void 0;
    }
  };
  var DynamicSchemePalettesDelegateImpl2025 = class _DynamicSchemePalettesDelegateImpl2025 extends DynamicSchemePalettesDelegateImpl2021 {
    //////////////////////////////////////////////////////////////////
    // Scheme Palettes                                              //
    //////////////////////////////////////////////////////////////////
    getPrimaryPalette(variant, sourceColorHct, isDark, platform, contrastLevel) {
      switch (variant) {
        case Variant.NEUTRAL:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, platform === "phone" ? Hct.isBlue(sourceColorHct.hue) ? 12 : 8 : Hct.isBlue(sourceColorHct.hue) ? 16 : 12);
        case Variant.TONAL_SPOT:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, platform === "phone" && isDark ? 26 : 32);
        case Variant.EXPRESSIVE:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, platform === "phone" ? isDark ? 36 : 48 : 40);
        case Variant.VIBRANT:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, platform === "phone" ? 74 : 56);
        default:
          return super.getPrimaryPalette(variant, sourceColorHct, isDark, platform, contrastLevel);
      }
    }
    getSecondaryPalette(variant, sourceColorHct, isDark, platform, contrastLevel) {
      switch (variant) {
        case Variant.NEUTRAL:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, platform === "phone" ? Hct.isBlue(sourceColorHct.hue) ? 6 : 4 : Hct.isBlue(sourceColorHct.hue) ? 10 : 6);
        case Variant.TONAL_SPOT:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, 16);
        case Variant.EXPRESSIVE:
          return TonalPalette.fromHueAndChroma(DynamicScheme.getRotatedHue(sourceColorHct, [0, 105, 140, 204, 253, 278, 300, 333, 360], [-160, 155, -100, 96, -96, -156, -165, -160]), platform === "phone" ? isDark ? 16 : 24 : 24);
        case Variant.VIBRANT:
          return TonalPalette.fromHueAndChroma(DynamicScheme.getRotatedHue(sourceColorHct, [0, 38, 105, 140, 333, 360], [-14, 10, -14, 10, -14]), platform === "phone" ? 56 : 36);
        default:
          return super.getSecondaryPalette(variant, sourceColorHct, isDark, platform, contrastLevel);
      }
    }
    getTertiaryPalette(variant, sourceColorHct, isDark, platform, contrastLevel) {
      switch (variant) {
        case Variant.NEUTRAL:
          return TonalPalette.fromHueAndChroma(DynamicScheme.getRotatedHue(sourceColorHct, [0, 38, 105, 161, 204, 278, 333, 360], [-32, 26, 10, -39, 24, -15, -32]), platform === "phone" ? 20 : 36);
        case Variant.TONAL_SPOT:
          return TonalPalette.fromHueAndChroma(DynamicScheme.getRotatedHue(sourceColorHct, [0, 20, 71, 161, 333, 360], [-40, 48, -32, 40, -32]), platform === "phone" ? 28 : 32);
        case Variant.EXPRESSIVE:
          return TonalPalette.fromHueAndChroma(DynamicScheme.getRotatedHue(sourceColorHct, [0, 105, 140, 204, 253, 278, 300, 333, 360], [-165, 160, -105, 101, -101, -160, -170, -165]), 48);
        case Variant.VIBRANT:
          return TonalPalette.fromHueAndChroma(DynamicScheme.getRotatedHue(sourceColorHct, [0, 38, 71, 105, 140, 161, 253, 333, 360], [-72, 35, 24, -24, 62, 50, 62, -72]), 56);
        default:
          return super.getTertiaryPalette(variant, sourceColorHct, isDark, platform, contrastLevel);
      }
    }
    static getExpressiveNeutralHue(sourceColorHct) {
      const hue = DynamicScheme.getRotatedHue(sourceColorHct, [0, 71, 124, 253, 278, 300, 360], [10, 0, 10, 0, 10, 0]);
      return hue;
    }
    static getExpressiveNeutralChroma(sourceColorHct, isDark, platform) {
      const neutralHue = _DynamicSchemePalettesDelegateImpl2025.getExpressiveNeutralHue(sourceColorHct);
      return platform === "phone" ? isDark ? Hct.isYellow(neutralHue) ? 6 : 14 : 18 : 12;
    }
    static getVibrantNeutralHue(sourceColorHct) {
      return DynamicScheme.getRotatedHue(sourceColorHct, [0, 38, 105, 140, 333, 360], [-14, 10, -14, 10, -14]);
    }
    static getVibrantNeutralChroma(sourceColorHct, platform) {
      const neutralHue = _DynamicSchemePalettesDelegateImpl2025.getVibrantNeutralHue(sourceColorHct);
      return platform === "phone" ? 28 : Hct.isBlue(neutralHue) ? 28 : 20;
    }
    getNeutralPalette(variant, sourceColorHct, isDark, platform, contrastLevel) {
      switch (variant) {
        case Variant.NEUTRAL:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, platform === "phone" ? 1.4 : 6);
        case Variant.TONAL_SPOT:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, platform === "phone" ? 5 : 10);
        case Variant.EXPRESSIVE:
          return TonalPalette.fromHueAndChroma(_DynamicSchemePalettesDelegateImpl2025.getExpressiveNeutralHue(sourceColorHct), _DynamicSchemePalettesDelegateImpl2025.getExpressiveNeutralChroma(sourceColorHct, isDark, platform));
        case Variant.VIBRANT:
          return TonalPalette.fromHueAndChroma(_DynamicSchemePalettesDelegateImpl2025.getVibrantNeutralHue(sourceColorHct), _DynamicSchemePalettesDelegateImpl2025.getVibrantNeutralChroma(sourceColorHct, platform));
        default:
          return super.getNeutralPalette(variant, sourceColorHct, isDark, platform, contrastLevel);
      }
    }
    getNeutralVariantPalette(variant, sourceColorHct, isDark, platform, contrastLevel) {
      switch (variant) {
        case Variant.NEUTRAL:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, (platform === "phone" ? 1.4 : 6) * 2.2);
        case Variant.TONAL_SPOT:
          return TonalPalette.fromHueAndChroma(sourceColorHct.hue, (platform === "phone" ? 5 : 10) * 1.7);
        case Variant.EXPRESSIVE:
          const expressiveNeutralHue = _DynamicSchemePalettesDelegateImpl2025.getExpressiveNeutralHue(sourceColorHct);
          const expressiveNeutralChroma = _DynamicSchemePalettesDelegateImpl2025.getExpressiveNeutralChroma(sourceColorHct, isDark, platform);
          return TonalPalette.fromHueAndChroma(expressiveNeutralHue, expressiveNeutralChroma * (expressiveNeutralHue >= 105 && expressiveNeutralHue < 125 ? 1.6 : 2.3));
        case Variant.VIBRANT:
          const vibrantNeutralHue = _DynamicSchemePalettesDelegateImpl2025.getVibrantNeutralHue(sourceColorHct);
          const vibrantNeutralChroma = _DynamicSchemePalettesDelegateImpl2025.getVibrantNeutralChroma(sourceColorHct, platform);
          return TonalPalette.fromHueAndChroma(vibrantNeutralHue, vibrantNeutralChroma * 1.29);
        default:
          return super.getNeutralVariantPalette(variant, sourceColorHct, isDark, platform, contrastLevel);
      }
    }
    getErrorPalette(variant, sourceColorHct, isDark, platform, contrastLevel) {
      const errorHue = DynamicScheme.getPiecewiseHue(sourceColorHct, [0, 3, 13, 23, 33, 43, 153, 273, 360], [12, 22, 32, 12, 22, 32, 22, 12]);
      switch (variant) {
        case Variant.NEUTRAL:
          return TonalPalette.fromHueAndChroma(errorHue, platform === "phone" ? 50 : 40);
        case Variant.TONAL_SPOT:
          return TonalPalette.fromHueAndChroma(errorHue, platform === "phone" ? 60 : 48);
        case Variant.EXPRESSIVE:
          return TonalPalette.fromHueAndChroma(errorHue, platform === "phone" ? 64 : 48);
        case Variant.VIBRANT:
          return TonalPalette.fromHueAndChroma(errorHue, platform === "phone" ? 80 : 60);
        default:
          return super.getErrorPalette(variant, sourceColorHct, isDark, platform, contrastLevel);
      }
    }
  };
  var spec20212 = new DynamicSchemePalettesDelegateImpl2021();
  var spec20252 = new DynamicSchemePalettesDelegateImpl2025();
  function getSpec2(specVersion) {
    return specVersion === "2025" ? spec20252 : spec20212;
  }

  // node_modules/@material/material-color-utilities/score/score.js
  var SCORE_OPTION_DEFAULTS = {
    desired: 4,
    fallbackColorARGB: 4282549748,
    filter: true
    // Avoid unsuitable colors.
  };
  function compare(a, b) {
    if (a.score > b.score) {
      return -1;
    } else if (a.score < b.score) {
      return 1;
    }
    return 0;
  }
  var Score = class _Score {
    constructor() {
    }
    /**
     * Given a map with keys of colors and values of how often the color appears,
     * rank the colors based on suitability for being used for a UI theme.
     *
     * @param colorsToPopulation map with keys of colors and values of how often
     *     the color appears, usually from a source image.
     * @param {ScoreOptions} options optional parameters.
     * @return Colors sorted by suitability for a UI theme. The most suitable
     *     color is the first item, the least suitable is the last. There will
     *     always be at least one color returned. If all the input colors
     *     were not suitable for a theme, a default fallback color will be
     *     provided, Google Blue.
     */
    static score(colorsToPopulation, options) {
      const { desired, fallbackColorARGB, filter } = { ...SCORE_OPTION_DEFAULTS, ...options };
      const colorsHct = [];
      const huePopulation = new Array(360).fill(0);
      let populationSum = 0;
      for (const [argb, population] of colorsToPopulation.entries()) {
        const hct = Hct.fromInt(argb);
        colorsHct.push(hct);
        const hue = Math.floor(hct.hue);
        huePopulation[hue] += population;
        populationSum += population;
      }
      const hueExcitedProportions = new Array(360).fill(0);
      for (let hue = 0; hue < 360; hue++) {
        const proportion = huePopulation[hue] / populationSum;
        for (let i = hue - 14; i < hue + 16; i++) {
          const neighborHue = sanitizeDegreesInt(i);
          hueExcitedProportions[neighborHue] += proportion;
        }
      }
      const scoredHct = new Array();
      for (const hct of colorsHct) {
        const hue = sanitizeDegreesInt(Math.round(hct.hue));
        const proportion = hueExcitedProportions[hue];
        if (filter && (hct.chroma < _Score.CUTOFF_CHROMA || proportion <= _Score.CUTOFF_EXCITED_PROPORTION)) {
          continue;
        }
        const proportionScore = proportion * 100 * _Score.WEIGHT_PROPORTION;
        const chromaWeight = hct.chroma < _Score.TARGET_CHROMA ? _Score.WEIGHT_CHROMA_BELOW : _Score.WEIGHT_CHROMA_ABOVE;
        const chromaScore = (hct.chroma - _Score.TARGET_CHROMA) * chromaWeight;
        const score = proportionScore + chromaScore;
        scoredHct.push({ hct, score });
      }
      scoredHct.sort(compare);
      const chosenColors = [];
      for (let differenceDegrees2 = 90; differenceDegrees2 >= 15; differenceDegrees2--) {
        chosenColors.length = 0;
        for (const { hct } of scoredHct) {
          const duplicateHue = chosenColors.find((chosenHct) => {
            return differenceDegrees(hct.hue, chosenHct.hue) < differenceDegrees2;
          });
          if (!duplicateHue) {
            chosenColors.push(hct);
          }
          if (chosenColors.length >= desired)
            break;
        }
        if (chosenColors.length >= desired)
          break;
      }
      const colors = [];
      if (chosenColors.length === 0) {
        colors.push(fallbackColorARGB);
      }
      for (const chosenHct of chosenColors) {
        colors.push(chosenHct.toInt());
      }
      return colors;
    }
  };
  Score.TARGET_CHROMA = 48;
  Score.WEIGHT_PROPORTION = 0.7;
  Score.WEIGHT_CHROMA_ABOVE = 0.3;
  Score.WEIGHT_CHROMA_BELOW = 0.1;
  Score.CUTOFF_CHROMA = 5;
  Score.CUTOFF_EXCITED_PROPORTION = 0.01;

  // src/color.ts
  function HSVtoRGB(h, s, v, a) {
    let r, g, b;
    let hue, sat, val, alpha;
    if (typeof h === "object") {
      ({ h: hue, s: sat, v: val, a: alpha = 1 } = h);
    } else {
      hue = h;
      sat = s;
      val = v;
      alpha = a ?? 1;
    }
    const i = Math.floor(hue * 6);
    const f = hue * 6 - i;
    const p = val * (1 - sat);
    const q = val * (1 - f * sat);
    const t = val * (1 - (1 - f) * sat);
    switch (i % 6) {
      case 0:
        r = val;
        g = t;
        b = p;
        break;
      case 1:
        r = q;
        g = val;
        b = p;
        break;
      case 2:
        r = p;
        g = val;
        b = t;
        break;
      case 3:
        r = p;
        g = q;
        b = val;
        break;
      case 4:
        r = t;
        g = p;
        b = val;
        break;
      // case 5
      default:
        r = val;
        g = p;
        b = q;
        break;
    }
    return {
      r: r * 255,
      g: g * 255,
      b: b * 255,
      a: alpha
    };
  }
  function RGBtoHSV(r, g, b, a) {
    let red, grn, blu, alpha;
    if (typeof r === "object") {
      ({ r: red, g: grn, b: blu, a: alpha = 1 } = r);
    } else {
      red = r;
      grn = g;
      blu = b;
      alpha = a ?? 1;
    }
    let h;
    const max = Math.max(red, grn, blu), min = Math.min(red, grn, blu), d = max - min, s = max === 0 ? 0 : d / max, v = max / 255;
    switch (max) {
      case min:
        h = 0;
        break;
      case red:
        h = grn - blu + d * (grn < blu ? 6 : 0);
        h /= 6 * d;
        break;
      case grn:
        h = blu - red + d * 2;
        h /= 6 * d;
        break;
      case blu:
        h = red - grn + d * 4;
        h /= 6 * d;
        break;
      // unreachable
      default:
        h = 0;
        break;
    }
    return {
      h,
      s,
      v,
      a: alpha
    };
  }
  function RGBtoHEX(r, g, b, a) {
    let red, grn, blu, alpha;
    if (typeof r === "object") {
      ({ r: red, g: grn, b: blu, a: alpha = 1 } = r);
    } else {
      red = r;
      grn = g;
      blu = b;
      alpha = a ?? 1;
    }
    alpha *= 255;
    const outParts = [ths2(red), ths2(grn), ths2(blu)];
    if (alpha !== 255) {
      outParts.push(ths2(alpha));
    }
    return "#" + outParts.join("");
  }
  function toHCT(hex) {
    let argb = hex.replace("#", "");
    let alpha = 1;
    if (argb.length == 8) {
      argb = argb.slice(6) + argb.slice(0, 6);
      alpha = parseInt(argb.slice(0, 2), 16) / 255;
    }
    const argbInt = parseInt(argb, 16);
    const hct = Hct.fromInt(argbInt);
    return {
      h: hct.hue,
      c: hct.chroma,
      t: hct.tone,
      a: alpha
    };
  }
  function fromHCT(hct) {
    const argbInt = Hct.from(hct.h, hct.c, hct.t).toInt();
    let argb = (argbInt >>> 0).toString(16).padStart(8, "0");
    if (argb.length == 8) {
      argb = argb.slice(2);
    }
    if ((hct.a ?? 1) < 1) {
      argb = argb + ths2((hct.a ?? 1) * 255);
    }
    return "#" + argb;
  }

  // src/windows/ColorPickerWindow.jsx
  function updateColor(newHex) {
    currField.element.value = newHex;
    currField.element.dispatchEvent(new InputEvent("input"));
  }
  function updateCurrHsv(overrides) {
    if (currField === void 0) return;
    currField.hsv = { ...currField.hsv, ...overrides };
    updateColor(RGBtoHEX(HSVtoRGB(currField.hsv)));
  }
  function updateCurrRgb(overrides) {
    if (currField === void 0) return;
    const currColor = HEXtoRGB(currField.element.value);
    const newColor = { ...currColor, ...overrides };
    currField.hsv = RGBtoHSV(newColor);
    updateColor(RGBtoHEX(newColor));
  }
  function clamp01(v) {
    return Math.min(1, Math.max(0, v));
  }
  function onSVEvent(ev, _kind) {
    ev.preventDefault();
    const box = ui_default.id.hsvSvBox;
    const rect = box.getBoundingClientRect();
    const x = ev.clientX;
    const y = ev.clientY;
    const s = clamp01((x - rect.left) / rect.width);
    const v = clamp01(1 - (y - rect.top) / rect.height);
    updateCurrHsv({ s, v });
  }
  function onHEvent(ev, _kind) {
    ev.preventDefault();
    const box = ui_default.id.hsvSvBox;
    const rect = box.getBoundingClientRect();
    const y = ev.clientY;
    const h = clamp01((y - rect.top) / rect.height);
    updateCurrHsv({ h });
  }
  function onComponentEvent(component, ev, _kind) {
    ev.preventDefault();
    const box = ui_default.id.colorComponents.children[component].children[1];
    const rect = box.getBoundingClientRect();
    const x = ev.clientX;
    const v = clamp01((x - rect.left) / rect.width);
    RGBComponentMode.components[component].update(v, true);
  }
  function onComponentInputEvent(component, ev, final) {
    const v = ev.target.value;
    RGBComponentMode.components[component].update(v, false);
    if (!final && ev.target.value !== v) {
      ev.target.value = v;
    }
  }
  function onHexInput(ev) {
    const newHexValue = ev.target.value;
    if (!newHexValue.startsWith("#")) return;
    if (!(newHexValue.length === 7 || newHexValue.length === 9)) return;
    const newRGB = HEXtoRGB(newHexValue);
    if (!isFinite(newRGB.r) || !isFinite(newRGB.g) || !isFinite(newRGB.b) || !isFinite(newRGB.a)) return;
    updateCurrRgb(newRGB);
    ev.target.blur();
  }
  var currField = void 0;
  function colorWindowContents() {
    return /* @__PURE__ */ ui_default.quickh("div", { id: "colorWindow", style: "padding: 8px;" }, /* @__PURE__ */ ui_default.quickh("h1", { id: "colorName" }, "Untargeted color picker"), /* @__PURE__ */ ui_default.quickh("div", { className: "hsv-main" }, /* @__PURE__ */ ui_default.quickh("div", { className: "hsv-sv-box", id: "hsvSvBox", detectPointer: onSVEvent }, /* @__PURE__ */ ui_default.quickh("div", { className: "col-dot" })), /* @__PURE__ */ ui_default.quickh("div", { className: "hsv-hue", id: "hsvHue", detectPointer: onHEvent }, /* @__PURE__ */ ui_default.quickh("div", { className: "col-line" }))), /* @__PURE__ */ ui_default.quickh("div", { className: "components", id: "colorComponents" }, ["R", "G", "B", "A"].map(
      (v, i) => /* @__PURE__ */ ui_default.quickh("div", { className: "component" }, /* @__PURE__ */ ui_default.quickh("div", { className: "component-label" }, v), /* @__PURE__ */ ui_default.quickh("div", { className: "component-slider", detectPointer: (ev, k) => onComponentEvent(i, ev, k) }, /* @__PURE__ */ ui_default.quickh("div", { className: "col-line-hor" })), /* @__PURE__ */ ui_default.quickh(
        "input",
        {
          type: "number",
          value: "255",
          onInput: (ev) => onComponentInputEvent(i, ev, false),
          onChange: (ev) => onComponentInputEvent(i, ev, true)
        }
      ))
    )), /* @__PURE__ */ ui_default.quickh("div", { id: "colorBox", className: "color-box" }), /* @__PURE__ */ ui_default.quickh("input", { type: "text", id: "hexInput", onChange: onHexInput }), /* @__PURE__ */ ui_default.quickh("div", { id: "recentColors", className: "recent-colors" }), /* @__PURE__ */ ui_default.quickh("div", { className: "action-buttons", id: "colorPickerActionButtons" }, /* @__PURE__ */ ui_default.quickh("button", { explicit: true, onClick: (_e) => {
      cancelPicker();
      ui_default.closeWindow(ColorPickerWindow);
    } }, "Cancel"), /* @__PURE__ */ ui_default.quickh("button", { explicit: true, onClick: (_e) => {
      applyPicker();
      ui_default.closeWindow(ColorPickerWindow);
    } }, "Apply")));
  }
  function cancelPicker() {
    if (currField === void 0) return;
    updateColor(currField.originalColor);
    if (currField.cancel) currField.cancel();
    currField = void 0;
  }
  function applyPicker() {
    if (currField === void 0) return;
    ColorPickerWindow.recentColors.unshift(currField.element.value.toLowerCase());
    ColorPickerWindow.recentColors = [...new Set(ColorPickerWindow.recentColors)];
    while (ColorPickerWindow.recentColors.length > 24) ColorPickerWindow.recentColors.pop();
    if (currField.originalColor !== currField.element.value) {
      currField.element.dispatchEvent(new InputEvent("change"));
    }
    currField = void 0;
  }
  function retargetColorWindow(newField) {
    if (currField !== void 0) {
      if (currField.element === newField.element) {
        return;
      }
      currField.element.removeEventListener("input", fieldChangeEvent);
      applyPicker();
    }
    currField = newField;
    let value = currField.element.value ?? currField.element.getAttribute("value");
    if (!value || value === "#") {
      console.error("There is no color! Setting red...", currField);
      updateColor("#FF0000");
    }
    currField.element.value = value;
    currField.originalColor = value;
    currField.element.addEventListener("input", fieldChangeEvent);
    currField.hsv = RGBtoHSV(HEXtoRGB(currField.element.value));
    ui_default.id.colorName.innerText = currField.name;
    const btns = ui_default.id.colorPickerActionButtons;
    Array.from(btns.children).forEach((v) => {
      if (v.getAttribute("explicit") != "true") {
        v.remove();
      }
    });
    if (currField.getActions !== void 0) currField.getActions().forEach((v) => {
      const btn = /* @__PURE__ */ ui_default.quickh("button", { onClick: (_ev) => {
        v.action();
        currField = void 0;
        ui_default.closeWindow(ColorPickerWindow);
      } }, v.name);
      btns.insertBefore(btn, btns.children[btns.children.length - 1]);
    });
    const recentColors = [...ColorPickerWindow.recentColors];
    const rcelem = ui_default.id.recentColors;
    rcelem.replaceChildren(
      ...recentColors.map(
        (v) => /* @__PURE__ */ ui_default.quickh("div", { className: "recent-color", style: `--color: ${v}`, onclick: (_ev) => {
          const newRgb = HEXtoRGB(v);
          updateCurrRgb(newRgb);
        } })
      )
    );
    fieldChangeEvent();
  }
  var makeRGBComponent = (name, maxV) => {
    return {
      "name": name.toUpperCase(),
      "getGradient": () => {
        const rgba = HEXtoRGB(currField.element.value);
        const min = { ...rgba, a: 1 };
        min[name] = 0;
        const max = { ...rgba, a: 1 };
        max[name] = maxV;
        return `linear-gradient(to right, ${RGBtoHEX(min)}, ${RGBtoHEX(max)})` + (name === "a" ? ", var(--tg-checker)" : "");
      },
      "update": (newValue, isNorm) => {
        const obj = {};
        obj[name] = newValue * (isNorm ? maxV : 1);
        updateCurrRgb(obj);
      },
      "getValue": () => {
        const rgba = HEXtoRGB(currField.element.value);
        return [rgba[name], rgba[name] / maxV];
      },
      "maxV": maxV
    };
  };
  var RGBComponentMode = {
    "components": [
      makeRGBComponent("r", 255),
      makeRGBComponent("g", 255),
      makeRGBComponent("b", 255),
      makeRGBComponent("a", 1)
    ]
  };
  function fieldChangeEvent() {
    if (currField === void 0) return;
    ui_default.id.colorBox.style.setProperty("--color", currField.element.value);
    ui_default.id.hexInput.value = currField.element.value;
    const currHue = currField.hsv.h;
    const maxCol = RGBtoHEX(HSVtoRGB(currHue, 1, 1));
    ui_default.id.hsvSvBox.style.background = `linear-gradient(to top, black, white), linear-gradient(to right, transparent, ${maxCol})`;
    ui_default.id.hsvSvBox.style.backgroundBlendMode = "multiply";
    let hueColors = [];
    for (let h = 0; h < 1; h += 0.1) {
      hueColors.push(RGBtoHEX(HSVtoRGB(h, 1, 1)));
    }
    ui_default.id.hsvHue.style.background = `linear-gradient(to bottom, ${hueColors.join(", ")})`;
    const line = ui_default.query(".hsv-hue .col-line")[0];
    line.style.top = currHue * 100 + "%";
    const dot = ui_default.query(".hsv-sv-box .col-dot")[0];
    dot.style.left = currField.hsv.s * 100 + "%";
    dot.style.top = (1 - currField.hsv.v) * 100 + "%";
    dot.style.backgroundColor = currField.element.value;
    dot.style.outlineColor = currField.hsv.v > 0.5 ? "black" : "white";
    const currMode = RGBComponentMode;
    const components = ui_default.id.colorComponents.children;
    currMode.components.forEach((v, i) => {
      components[i].children[0].innerText = v.name;
      components[i].children[1].style.background = v.getGradient();
      const [val, valNorm] = v.getValue();
      components[i].children[2].value = val;
      components[i].children[2].min = 0;
      components[i].children[2].max = v.maxV;
      components[i].children[2].step = v.maxV > 1 ? 1 : 0.1;
      components[i].children[1].children[0].style.left = valNorm * 100 + "%";
    });
  }
  var ColorPickerWindow = {
    name: "Color",
    contents: colorWindowContents,
    retargetColorWindow,
    getCurrentElement: () => currField?.element,
    onClose: applyPicker,
    recentColors: ["#ff0000", "#00ff00", "#0000ff", "#00ffff", "#ff00ff", "#ffff00", "#ffffff", "#000000"]
  };
  var ColorPickerWindow_default = ColorPickerWindow;

  // core/token-project.ts
  var TOKEN_PROJECT_FORMAT = 1;
  var TOKEN_PROJECT_FILE_NAME = "theme-project.json";
  var COLOR_HEX_RE = /^#(?:[0-9a-fA-F]{6}|[0-9a-fA-F]{8})$/;
  var TokenProjectError = class extends Error {
    issues;
    constructor(issues) {
      super(issues.map((i) => i.message).join("\n"));
      this.name = "TokenProjectError";
      this.issues = issues;
    }
  };
  function isPlainObject(v) {
    return typeof v === "object" && v !== null && !Array.isArray(v);
  }
  function isHexColor(input) {
    return typeof input === "string" && COLOR_HEX_RE.test(input);
  }
  function normalizeHexColor(input, context) {
    if (!isHexColor(input)) {
      const path = context?.path ?? ["colors"];
      const where = context?.themeId ? `theme "${context.themeId}"` : "project";
      const tok = context?.token ? ` token "${context.token}"` : "";
      throw new TokenProjectError([{
        code: "bad-color",
        themeId: context?.themeId,
        token: context?.token,
        path: [...path, String(input)],
        message: `Invalid color ${JSON.stringify(input)} at ${where}${tok}: expected #RRGGBB or #RRGGBBAA hex`
      }]);
    }
    return "#" + input.slice(1).toLowerCase();
  }
  function cloneTokenProject(project) {
    return structuredClone(project);
  }
  function issue(partial) {
    return { path: [], message: "", ...partial };
  }
  function normalizeTokenProject(input) {
    if (!isPlainObject(input) || !isPlainObject(input.themes)) {
      throw new TokenProjectError([issue({
        code: "bad-project",
        path: ["theme-project.json"],
        message: 'theme-project.json must be an object with a "themes" map'
      })]);
    }
    const themes = {};
    for (const [themeId, theme] of Object.entries(input.themes)) {
      if (!isPlainObject(theme) || !isPlainObject(theme.tokens)) {
        themes[themeId] = { parent: null, tokens: {} };
        continue;
      }
      const tokens = {};
      for (const [tokenName, def] of Object.entries(theme.tokens)) {
        if (isPlainObject(def) && typeof def.value === "string") {
          tokens[tokenName] = { value: normalizeHexColor(def.value, { themeId, token: tokenName }) };
        } else if (isPlainObject(def) && typeof def.ref === "string") {
          tokens[tokenName] = { ref: def.ref };
        } else {
          tokens[tokenName] = def ?? {};
        }
      }
      themes[themeId] = {
        parent: typeof theme.parent === "string" || theme.parent === null ? theme.parent : null,
        tokens
      };
    }
    return {
      format: TOKEN_PROJECT_FORMAT,
      activeTheme: typeof input.activeTheme === "string" ? input.activeTheme : "",
      themes
    };
  }
  function encodeTokenProjectJson(project) {
    return JSON.stringify(project, null, 2) + "\n";
  }
  function createRootTokenProject(colors, rootId = "base") {
    const tokens = {};
    for (const [name, color] of Object.entries(colors)) {
      tokens[name] = { value: normalizeHexColor(color, { themeId: rootId, token: name, path: ["themes", rootId, "tokens", name, "value"] }) };
    }
    return {
      format: TOKEN_PROJECT_FORMAT,
      activeTheme: rootId,
      themes: { [rootId]: { parent: null, tokens } }
    };
  }
  function validateTokenProject(project, requiredTokens = []) {
    const issues = [];
    if (!isPlainObject(project)) {
      return [issue({ code: "bad-project", path: [], message: "Token project must be a JSON object" })];
    }
    if (project.format !== TOKEN_PROJECT_FORMAT) {
      issues.push(issue({
        code: "bad-format",
        path: ["format"],
        message: `Unsupported token project format ${JSON.stringify(project.format)}; expected format ${TOKEN_PROJECT_FORMAT}`
      }));
    }
    if (typeof project.activeTheme !== "string" || project.activeTheme.length === 0) {
      issues.push(issue({ code: "bad-active-theme", path: ["activeTheme"], message: "activeTheme must be a non-empty theme id" }));
    } else if (!isPlainObject(project.themes) || !(project.activeTheme in project.themes)) {
      issues.push(issue({
        code: "bad-active-theme",
        themeId: project.activeTheme,
        path: ["activeTheme"],
        message: `activeTheme "${project.activeTheme}" does not exist in themes`
      }));
    }
    if (!isPlainObject(project.themes)) {
      issues.push(issue({ code: "bad-project", path: ["themes"], message: "themes must be an object mapping theme ids to theme graphs" }));
      return dedupeIssues(issues);
    }
    const themes = project.themes;
    for (const themeId of Object.keys(themes)) {
      if (themeId.length === 0) {
        issues.push(issue({ code: "bad-theme-id", path: ["themes", ""], message: "Theme id must be a non-empty string" }));
        continue;
      }
      const theme = themes[themeId];
      if (!isPlainObject(theme)) {
        issues.push(issue({ code: "bad-theme", themeId, path: ["themes", themeId], message: `Theme "${themeId}" must be an object with parent and tokens` }));
        continue;
      }
      if (theme.parent !== null && (typeof theme.parent !== "string" || theme.parent.length === 0)) {
        issues.push(issue({
          code: "bad-parent",
          themeId,
          path: ["themes", themeId, "parent"],
          message: `Theme "${themeId}" has an invalid parent (must be null or a non-empty theme id)`
        }));
      } else if (typeof theme.parent === "string" && !(theme.parent in themes)) {
        issues.push(issue({
          code: "missing-parent",
          themeId,
          path: ["themes", themeId, "parent"],
          message: `Theme "${themeId}" references parent theme "${theme.parent}", which does not exist`
        }));
      }
      if (!isPlainObject(theme.tokens)) {
        issues.push(issue({ code: "bad-theme", themeId, path: ["themes", themeId, "tokens"], message: `Theme "${themeId}" has no tokens map` }));
        continue;
      }
      for (const tokenName of Object.keys(theme.tokens)) {
        if (tokenName.length === 0) {
          issues.push(issue({ code: "bad-token-name", themeId, path: ["themes", themeId, "tokens", ""], message: `Theme "${themeId}" contains an empty token name` }));
        }
        const def = theme.tokens[tokenName];
        const basePath = ["themes", themeId, "tokens", tokenName];
        if (!isPlainObject(def)) {
          issues.push(issue({ code: "bad-definition", themeId, token: tokenName, path: basePath, message: `Theme "${themeId}" token "${tokenName}" definition must be an object with exactly one of value or ref` }));
          continue;
        }
        const hasValue = Object.prototype.hasOwnProperty.call(def, "value");
        const hasRef = Object.prototype.hasOwnProperty.call(def, "ref");
        if (hasValue === hasRef) {
          issues.push(issue({
            code: "bad-definition",
            themeId,
            token: tokenName,
            path: basePath,
            message: `Theme "${themeId}" token "${tokenName}" must define exactly one of "value" or "ref" (got ${hasValue && hasRef ? "both" : "neither"})`
          }));
        }
        if (hasValue) {
          if (!isHexColor(def.value)) {
            issues.push(issue({
              code: "bad-color",
              themeId,
              token: tokenName,
              path: [...basePath, "value"],
              message: `Theme "${themeId}" token "${tokenName}" has invalid color ${JSON.stringify(def.value)}: expected #RRGGBB or #RRGGBBAA`
            }));
          }
        }
        if (hasRef) {
          if (typeof def.ref !== "string" || def.ref.length === 0) {
            issues.push(issue({
              code: "bad-ref",
              themeId,
              token: tokenName,
              path: [...basePath, "ref"],
              message: `Theme "${themeId}" token "${tokenName}" ref must be a non-empty token name`
            }));
          }
        }
      }
    }
    for (const themeId of Object.keys(themes)) {
      if (!isPlainObject(themes[themeId])) continue;
      const chain = safeParentChain(project, themeId, issues);
      if (chain === null) continue;
    }
    for (const themeId of Object.keys(themes)) {
      if (!isPlainObject(themes[themeId])) continue;
      const analysis = analyzeTheme(project, themeId, requiredTokens);
      for (const i of analysis.issues) issues.push(i);
    }
    return dedupeIssues(issues);
  }
  function assertValidTokenProject(project, requiredTokens = []) {
    const issues = validateTokenProject(project, requiredTokens);
    if (issues.length > 0) throw new TokenProjectError(issues);
  }
  function dedupeIssues(issues) {
    const seen = /* @__PURE__ */ new Set();
    const out = [];
    for (const i of issues) {
      const key = i.code + "|" + i.themeId + "|" + i.token + "|" + i.message;
      if (seen.has(key)) continue;
      seen.add(key);
      out.push(i);
    }
    return out;
  }
  function safeParentChain(project, startId, issues) {
    const chain = [];
    const position = /* @__PURE__ */ new Map();
    let cur = startId;
    while (cur !== null && cur !== void 0) {
      if (typeof cur !== "string" || cur.length === 0) {
        const msg = `Parent chain from theme "${startId}" contains an invalid theme id`;
        issues?.push(issue({ code: "bad-parent", themeId: startId, path: ["themes", String(cur), "parent"], message: msg }));
        return null;
      }
      if (position.has(cur)) {
        const cycle = [...chain.slice(position.get(cur)), cur];
        const msg = `Parent chain cycle detected for theme "${startId}": ${cycle.join(" -> ")}`;
        issues?.push(issue({ code: "parent-cycle", themeId: startId, path: ["themes", ...cycle, "parent"], message: msg }));
        return null;
      }
      const theme = project.themes[cur];
      if (!theme) {
        const msg = `Theme "${startId}" parent chain reaches missing theme "${cur}"`;
        issues?.push(issue({ code: "missing-parent", themeId: startId, path: ["themes", cur], message: msg }));
        return null;
      }
      position.set(cur, chain.length);
      chain.push(cur);
      cur = theme.parent ?? null;
    }
    return chain;
  }
  function getThemeChain(project, themeId) {
    const collected = [];
    const chain = safeParentChain(project, themeId, collected);
    if (chain === null) throw new TokenProjectError(collected.length ? collected : [issue({
      code: "bad-theme",
      themeId,
      path: ["themes", themeId],
      message: `Theme "${themeId}" cannot be resolved`
    })]);
    return chain;
  }
  function listThemeTokenNames(project, themeId) {
    const chain = getThemeChain(project, themeId);
    const names = [];
    const seen = /* @__PURE__ */ new Set();
    for (let i = chain.length - 1; i >= 0; i--) {
      for (const name of Object.keys(project.themes[chain[i]].tokens ?? {})) {
        if (!seen.has(name)) {
          seen.add(name);
          names.push(name);
        }
      }
    }
    return names;
  }
  function findEffectiveDef(chain, project, tokenName) {
    for (const themeId of chain) {
      const def = project.themes[themeId]?.tokens?.[tokenName];
      if (def !== void 0) return { themeId, def };
    }
    return null;
  }
  function analyzeTheme(project, themeId, requiredTokens) {
    const issues = [];
    const chain = safeParentChain(project, themeId, issues);
    if (chain === null) {
      return { resolution: { values: {}, origins: {}, edges: [] }, issues };
    }
    const names = [];
    const nameSet = /* @__PURE__ */ new Set();
    for (let i = chain.length - 1; i >= 0; i--) {
      for (const name of Object.keys(project.themes[chain[i]].tokens ?? {})) {
        if (!nameSet.has(name)) {
          nameSet.add(name);
          names.push(name);
        }
      }
    }
    const values = {};
    const origins = {};
    const edges = [];
    for (const name of names) {
      const effective = findEffectiveDef(chain, project, name);
      if (!effective) continue;
      origins[name] = effective.themeId;
      if ("ref" in effective.def && typeof effective.def.ref === "string") {
        edges.push({ from: name, to: effective.def.ref, definedIn: effective.themeId });
      }
    }
    edges.sort((a, b) => a.from < b.from ? -1 : a.from > b.from ? 1 : 0);
    const CYCLE = /* @__PURE__ */ Symbol("cycle");
    const MISSING = /* @__PURE__ */ Symbol("missing");
    const BAD = /* @__PURE__ */ Symbol("bad");
    const resolveName = (name, stack) => {
      if (stack.includes(name)) {
        const start = stack.indexOf(name);
        const cycle = [...stack.slice(start), name];
        issues.push(issue({
          code: "ref-cycle",
          themeId,
          token: name,
          path: [themeId, ...cycle],
          message: `Reference cycle in theme "${themeId}": ${cycle.join(" -> ")} (refs are resolved late-bound from "${themeId}")`
        }));
        throw CYCLE;
      }
      stack.push(name);
      const effective = findEffectiveDef(chain, project, name);
      if (!effective) {
        issues.push(issue({
          code: "missing-ref",
          themeId,
          token: name,
          path: [themeId, "tokens", name],
          message: `Theme "${themeId}" references token "${name}", but no definition exists in "${themeId}" or its parent chain`
        }));
        throw MISSING;
      }
      const { themeId: defTheme, def } = effective;
      if ("value" in def) {
        const v = def.value;
        if (!isHexColor(v)) {
          issues.push(issue({
            code: "bad-color",
            themeId: defTheme,
            token: name,
            path: ["themes", defTheme, "tokens", name, "value"],
            message: `Theme "${defTheme}" token "${name}" has invalid color ${JSON.stringify(v)}`
          }));
          throw BAD;
        }
        return "#" + v.slice(1).toLowerCase();
      }
      const target = def.ref;
      if (typeof target !== "string" || target.length === 0) {
        issues.push(issue({
          code: "bad-ref",
          themeId: defTheme,
          token: name,
          path: ["themes", defTheme, "tokens", name, "ref"],
          message: `Theme "${defTheme}" token "${name}" has an invalid ref`
        }));
        throw BAD;
      }
      return resolveName(target, stack);
    };
    for (const name of names) {
      try {
        values[name] = resolveName(name, []);
      } catch (e) {
        if (e !== CYCLE && e !== MISSING && e !== BAD) throw e;
      }
    }
    for (const role of requiredTokens) {
      if (typeof values[role] !== "string") {
        issues.push(issue({
          code: "missing-role",
          themeId,
          token: role,
          path: ["themes", themeId, "tokens", role],
          message: `Theme "${themeId}" cannot resolve required color role "${role}" from its parent chain`
        }));
      }
    }
    return { resolution: { values, origins, edges }, issues: dedupeIssues(issues) };
  }
  function resolveTokenProject(project, themeId) {
    if (!isPlainObject(project) || !isPlainObject(project.themes)) {
      throw new TokenProjectError([issue({ code: "bad-project", path: [], message: "Token project is not a valid graph object" })]);
    }
    const analysis = analyzeTheme(project, themeId, []);
    if (analysis.issues.length > 0) throw new TokenProjectError(analysis.issues);
    return analysis.resolution;
  }
  function reconcileGraphWithFlatColors(graph, flatColors, roleKeys) {
    const resolution = resolveTokenProject(graph, graph.activeTheme);
    const mismatches = [];
    for (const role of roleKeys) {
      const graphColor = resolution.values[role];
      const flat = flatColors?.[role];
      if (typeof graphColor !== "string") {
        mismatches.push(issue({
          code: "graph-flat-mismatch",
          themeId: graph.activeTheme,
          token: role,
          path: ["theme-project.json", "theme.txt", role],
          message: `Graph for active theme "${graph.activeTheme}" does not resolve color role "${role}"`
        }));
        continue;
      }
      let flatNormalized;
      try {
        flatNormalized = normalizeHexColor(flat, { token: role, path: ["theme.txt", "colors", role] });
      } catch {
        mismatches.push(issue({
          code: "graph-flat-mismatch",
          themeId: graph.activeTheme,
          token: role,
          path: ["theme.txt", "colors", role],
          message: `theme.txt color role "${role}" is not a valid hex color (${JSON.stringify(flat)}), cannot match graph value ${graphColor}`
        }));
        continue;
      }
      if (flatNormalized !== graphColor) {
        mismatches.push(issue({
          code: "graph-flat-mismatch",
          themeId: graph.activeTheme,
          token: role,
          path: ["theme-project.json", "theme.txt", role],
          message: `Color role "${role}" mismatch between theme-project.json (${graphColor}) and theme.txt (${flatNormalized}); refusing to import an inconsistent package`
        }));
      }
    }
    if (mismatches.length > 0) throw new TokenProjectError(dedupeIssues(mismatches));
    return resolution;
  }
  function withTokenValue(project, themeId, tokenName, hex) {
    const next = cloneTokenProject(project);
    if (!next.themes[themeId]) throw new TokenProjectError([issue({ code: "bad-theme", themeId, path: ["themes", themeId], message: `Cannot edit token in missing theme "${themeId}"` })]);
    const value = normalizeHexColor(hex, { themeId, token: tokenName });
    next.themes[themeId].tokens[tokenName] = { value };
    return next;
  }
  function withTokenRef(project, themeId, tokenName, target) {
    const next = cloneTokenProject(project);
    if (!next.themes[themeId]) throw new TokenProjectError([issue({ code: "bad-theme", themeId, path: ["themes", themeId], message: `Cannot edit token in missing theme "${themeId}"` })]);
    if (typeof target !== "string" || target.length === 0) {
      throw new TokenProjectError([issue({ code: "bad-ref", themeId, token: tokenName, path: ["themes", themeId, "tokens", tokenName, "ref"], message: `Ref target for "${themeId}.${tokenName}" must be a non-empty token name` })]);
    }
    if (tokenName.length === 0) {
      throw new TokenProjectError([issue({ code: "bad-token-name", themeId, path: ["themes", themeId, "tokens", ""], message: "Token name must be non-empty" })]);
    }
    next.themes[themeId].tokens[tokenName] = { ref: target };
    return next;
  }
  function withoutToken(project, themeId, tokenName) {
    const next = cloneTokenProject(project);
    if (next.themes[themeId]?.tokens) delete next.themes[themeId].tokens[tokenName];
    return next;
  }
  function withThemeParent(project, themeId, parent) {
    const next = cloneTokenProject(project);
    if (!next.themes[themeId]) throw new TokenProjectError([issue({ code: "bad-theme", themeId, path: ["themes", themeId], message: `Cannot set parent of missing theme "${themeId}"` })]);
    if (parent !== null && (typeof parent !== "string" || parent.length === 0)) {
      throw new TokenProjectError([issue({ code: "bad-parent", themeId, path: ["themes", themeId, "parent"], message: `Parent for theme "${themeId}" must be null or a non-empty theme id` })]);
    }
    next.themes[themeId].parent = parent;
    return next;
  }
  function withActiveTheme(project, themeId) {
    const next = cloneTokenProject(project);
    if (!next.themes[themeId]) throw new TokenProjectError([issue({ code: "bad-active-theme", themeId, path: ["activeTheme"], message: `Cannot activate missing theme "${themeId}"` })]);
    next.activeTheme = themeId;
    return next;
  }
  function addTheme(project, themeId, parent = null) {
    const next = cloneTokenProject(project);
    if (typeof themeId !== "string" || themeId.length === 0) {
      throw new TokenProjectError([issue({ code: "bad-theme-id", path: ["themes", ""], message: "Theme id must be a non-empty string" })]);
    }
    if (themeId in next.themes) {
      throw new TokenProjectError([issue({ code: "bad-theme-id", themeId, path: ["themes", themeId], message: `Theme id "${themeId}" already exists` })]);
    }
    if (parent !== null && !next.themes[parent]) {
      throw new TokenProjectError([issue({ code: "missing-parent", themeId, path: ["themes", themeId, "parent"], message: `New theme "${themeId}" parent "${parent}" does not exist` })]);
    }
    next.themes[themeId] = { parent, tokens: {} };
    return next;
  }

  // src/systems/token-project.ts
  var TOKEN_GRAPH_EVENT = "tokenGraphChanged";
  var TOKEN_GRAPH_DIAGNOSTIC_EVENT = "tokenGraphDiagnostic";
  var COLOR_ROLE_KEYS = Object.keys(DEFAULT_THEME.colors);
  var lastDiagnostic = "";
  function getDiagnostic() {
    return lastDiagnostic;
  }
  function emitDiagnostic(message) {
    lastDiagnostic = message;
    state_default.ev.emit(TOKEN_GRAPH_DIAGNOSTIC_EVENT, message);
  }
  function clearDiagnostic() {
    if (lastDiagnostic !== "") {
      lastDiagnostic = "";
      state_default.ev.emit(TOKEN_GRAPH_DIAGNOSTIC_EVENT, "");
    }
  }
  function getTokenProject() {
    return state_default.tokenProject ?? null;
  }
  function getTokenResolution() {
    return state_default.tokenResolution ?? null;
  }
  function migrateThemeToGraph() {
    const existing = getTokenProject();
    if (existing) return existing;
    const graph = createRootTokenProject(state_default.theme.colors, "base");
    state_default.tokenProject = graph;
    return graph;
  }
  function syncActiveTheme() {
    const project = getTokenProject();
    if (!project) throw new Error("No token project to sync");
    const resolution = resolveTokenProject(project, project.activeTheme);
    state_default.tokenResolution = resolution;
    for (const key of COLOR_ROLE_KEYS) {
      const color = resolution.values[key];
      if (typeof color === "string") {
        state_default.theme.colors[key] = color;
      }
    }
    state_default.theme.internal ??= {};
    state_default.theme.internal.inheritedColors ??= {};
    const inherited = state_default.theme.internal.inheritedColors;
    for (const key of COLOR_ROLE_KEYS) {
      if (resolution.origins[key] && resolution.origins[key] !== project.activeTheme) {
        inherited[key] = true;
      } else {
        delete inherited[key];
      }
    }
    state_default.ev.emit(TOKEN_GRAPH_EVENT, resolution);
    return resolution;
  }
  function commitCandidate(name, candidate) {
    if (!state_default.isProjectLoaded) {
      const error = "No project is loaded.";
      emitDiagnostic(error);
      return { ok: false, error };
    }
    try {
      assertValidTokenProject(candidate, COLOR_ROLE_KEYS);
      resolveTokenProject(candidate, candidate.activeTheme);
    } catch (e) {
      const issues = e instanceof TokenProjectError ? e.issues : void 0;
      const message = e instanceof Error ? e.message : String(e);
      emitDiagnostic(message);
      return { ok: false, error: message, issues };
    }
    clearDiagnostic();
    const before = getTokenProject() ? structuredClone(getTokenProject()) : null;
    state_default.execute(
      name,
      () => {
        state_default.tokenProject = candidate;
        syncActiveTheme();
      },
      () => {
        if (before) state_default.tokenProject = before;
        syncActiveTheme();
      },
      TOKEN_GRAPH_EVENT
    );
    return { ok: true };
  }
  function currentGraph() {
    const graph = getTokenProject();
    if (!graph) throw new Error("Token graph is not initialized");
    return graph;
  }
  function applyTokenLiteral(themeId, tokenName, hex) {
    let candidate;
    try {
      candidate = withTokenValue(currentGraph(), themeId, tokenName, hex);
    } catch (e) {
      const message = e instanceof Error ? e.message : String(e);
      emitDiagnostic(message);
      return { ok: false, error: message };
    }
    return commitCandidate(`Set token ${themeId}.${tokenName} to literal ${candidate.themes[themeId].tokens[tokenName] ? candidate.themes[themeId].tokens[tokenName].value : hex}`, candidate);
  }
  function applyTokenRef(themeId, tokenName, target) {
    let candidate;
    try {
      candidate = withTokenRef(currentGraph(), themeId, tokenName, target);
    } catch (e) {
      const message = e instanceof Error ? e.message : String(e);
      emitDiagnostic(message);
      return { ok: false, error: message };
    }
    return commitCandidate(`Set token ${themeId}.${tokenName} to reference ${target}`, candidate);
  }
  function clearTokenOverride(themeId, tokenName) {
    const candidate = withoutToken(currentGraph(), themeId, tokenName);
    return commitCandidate(`Clear override ${themeId}.${tokenName}`, candidate);
  }
  function changeThemeParent(themeId, parent) {
    let candidate;
    try {
      candidate = withThemeParent(currentGraph(), themeId, parent);
    } catch (e) {
      const message = e instanceof Error ? e.message : String(e);
      emitDiagnostic(message);
      return { ok: false, error: message };
    }
    return commitCandidate(`Set parent of theme ${themeId} to ${parent ?? "(none)"}`, candidate);
  }
  function switchActiveTheme(themeId) {
    let candidate;
    try {
      candidate = withActiveTheme(currentGraph(), themeId);
    } catch (e) {
      const message = e instanceof Error ? e.message : String(e);
      emitDiagnostic(message);
      return { ok: false, error: message };
    }
    return commitCandidate(`Switch active theme to ${themeId}`, candidate);
  }
  function addThemeAndActivate(themeId, parent) {
    const current = currentGraph();
    const effectiveParent = parent === void 0 ? current.activeTheme : parent;
    let candidate;
    try {
      candidate = addTheme(current, themeId, effectiveParent);
      candidate = withActiveTheme(candidate, themeId);
    } catch (e) {
      const message = e instanceof Error ? e.message : String(e);
      emitDiagnostic(message);
      return { ok: false, error: message };
    }
    return commitCandidate(`Add theme ${themeId}`, candidate);
  }
  if (typeof globalThis !== "undefined") {
    globalThis.TokenGraph = {
      TOKEN_GRAPH_EVENT,
      TOKEN_GRAPH_DIAGNOSTIC_EVENT,
      COLOR_ROLE_KEYS,
      getTokenProject,
      getTokenResolution,
      migrateThemeToGraph,
      syncActiveTheme,
      commitCandidate,
      applyTokenLiteral,
      applyTokenRef,
      clearTokenOverride,
      changeThemeParent,
      switchActiveTheme,
      addThemeAndActivate,
      getDiagnostic
    };
  }

  // src/panels/token-graph.jsx
  var rowEls = {};
  var rootEl = null;
  var themeSelect = null;
  var parentSelect = null;
  var newThemeIdInput = null;
  var addThemeBtn = null;
  var diagnosticEl = null;
  var refreshScheduled = false;
  function setSelectOptions(select, values, selectedValue) {
    const wanted = values.map((v) => String(v));
    const current = select.value;
    const existing = Array.from(select.options).map((o) => o.value);
    if (existing.length === wanted.length && existing.every((v, i) => v === wanted[i])) {
      select.value = wanted.includes(selectedValue) ? selectedValue : wanted[0] ?? "";
      return;
    }
    select.replaceChildren(...wanted.map((v) => {
      const opt = document.createElement("option");
      opt.value = v;
      opt.textContent = v === "" ? "(none \u2014 root theme)" : v;
      return opt;
    }));
    select.value = wanted.includes(selectedValue) ? selectedValue : wanted[0] ?? "";
  }
  function showDiagnostic(message) {
    if (!diagnosticEl) return;
    diagnosticEl.textContent = message || "";
    diagnosticEl.classList.toggle("has-error", Boolean(message));
  }
  function refreshTokenGraphPanel() {
    const project = getTokenProject();
    if (!rootEl) return;
    if (!project) {
      rootEl.classList.add("no-project");
      showDiagnostic("Create or open a project to edit the theme inheritance graph.");
      return;
    }
    rootEl.classList.remove("no-project");
    if (!getDiagnostic()) showDiagnostic("");
    const resolution = getTokenResolution();
    const active = project.activeTheme;
    setSelectOptions(themeSelect, Object.keys(project.themes), active);
    const parentOptions = ["", ...Object.keys(project.themes).filter((id) => id !== active)];
    setSelectOptions(parentSelect, parentOptions, project.themes[active]?.parent ?? null);
    for (const key of COLOR_ROLE_KEYS) {
      const r = rowEls[key];
      if (!r) continue;
      const localDef = project.themes[active]?.tokens?.[key];
      const isLocal = Boolean(localDef);
      const effective = resolution?.values?.[key] ?? state_default.theme.colors[key] ?? "";
      const origin = resolution?.origins?.[key] ?? "";
      const edge = resolution?.edges?.find((e) => e.from === key);
      r.chip.textContent = effective || "\u2014";
      r.chip.style.setProperty("--color", effective || "#000000");
      r.chip.setAttribute("data-color", effective || "");
      if (origin) {
        r.origin.textContent = edge ? `${origin} \xB7 ref\u2192${edge.to}` : origin;
      } else {
        r.origin.textContent = "\u2014";
      }
      r.state.textContent = isLocal ? "local override" : `inherited${origin ? " from " + origin : ""}`;
      r.state.classList.toggle("is-local", isLocal);
      r.row.dataset.local = isLocal ? "1" : "0";
      r.row.dataset.origin = origin;
      if (isLocal && "ref" in localDef) {
        r.mode.value = "ref";
        r.refTarget.value = localDef.ref;
        r.hex.value = effective;
      } else if (isLocal && "value" in localDef) {
        r.mode.value = "literal";
        r.hex.value = localDef.value;
      } else {
        r.mode.value = "literal";
        r.hex.value = effective;
      }
      const names = listThemeTokenNames(project, active);
      const refSelected = isLocal && "ref" in localDef ? localDef.ref : edge?.to ?? names[0] ?? "";
      setSelectOptions(r.refTarget, names, refSelected);
      r.hex.style.display = r.mode.value === "literal" ? "" : "none";
      r.refTarget.style.display = r.mode.value === "ref" ? "" : "none";
      r.clearBtn.disabled = !isLocal;
    }
  }
  function scheduleRefresh() {
    if (refreshScheduled) return;
    refreshScheduled = true;
    queueMicrotask(() => {
      refreshScheduled = false;
      refreshTokenGraphPanel();
    });
  }
  function buildTokenRow(key) {
    const row = /* @__PURE__ */ ui_default.quickh("div", { className: "token-row", "data-testid": `token-row-${key}`, "data-token": key }, /* @__PURE__ */ ui_default.quickh("span", { className: "token-row-name", title: key }, key), /* @__PURE__ */ ui_default.quickh("span", { className: "token-effective-chip", "data-testid": `token-effective-${key}`, style: "--color: #000000;" }), /* @__PURE__ */ ui_default.quickh("span", { className: "token-row-origin", "data-testid": `token-origin-${key}` }), /* @__PURE__ */ ui_default.quickh("span", { className: "token-row-state", "data-testid": `token-state-${key}` }), /* @__PURE__ */ ui_default.quickh(
      "select",
      {
        className: "token-mode-select",
        "data-testid": `token-mode-${key}`,
        "aria-label": `Definition kind for ${key}`,
        onChange: (e) => {
          const r2 = rowEls[key];
          r2.hex.style.display = e.target.value === "literal" ? "" : "none";
          r2.refTarget.style.display = e.target.value === "ref" ? "" : "none";
        }
      },
      /* @__PURE__ */ ui_default.quickh("option", { value: "literal" }, "literal"),
      /* @__PURE__ */ ui_default.quickh("option", { value: "ref" }, "reference")
    ), /* @__PURE__ */ ui_default.quickh(
      "input",
      {
        type: "text",
        className: "token-hex-input",
        spellcheck: false,
        "data-testid": `token-hex-${key}`,
        "aria-label": `Literal color for ${key}`,
        placeholder: "#rrggbb"
      }
    ), /* @__PURE__ */ ui_default.quickh("select", { className: "token-ref-select", "data-testid": `token-ref-target-${key}`, "aria-label": `Reference target for ${key}` }), /* @__PURE__ */ ui_default.quickh("button", { type: "button", className: "token-apply-btn", "data-testid": `token-apply-${key}` }, "Apply"), /* @__PURE__ */ ui_default.quickh("button", { type: "button", className: "token-clear-btn", "data-testid": `token-clear-${key}`, title: "Delete this theme's override and restore inheritance" }, "Clear override"));
    const r = {
      row,
      chip: row.querySelector(`[data-testid="token-effective-${key}"]`),
      origin: row.querySelector(`[data-testid="token-origin-${key}"]`),
      state: row.querySelector(`[data-testid="token-state-${key}"]`),
      mode: row.querySelector(`[data-testid="token-mode-${key}"]`),
      hex: row.querySelector(`[data-testid="token-hex-${key}"]`),
      refTarget: row.querySelector(`[data-testid="token-ref-target-${key}"]`),
      applyBtn: row.querySelector(`[data-testid="token-apply-${key}"]`),
      clearBtn: row.querySelector(`[data-testid="token-clear-${key}"]`)
    };
    rowEls[key] = r;
    r.applyBtn.addEventListener("click", () => {
      const project = getTokenProject();
      if (!project) return;
      const active = project.activeTheme;
      let result;
      if (r.mode.value === "ref") {
        result = applyTokenRef(active, key, r.refTarget.value);
      } else {
        result = applyTokenLiteral(active, key, r.hex.value.trim());
      }
      if (!result.ok && result.error) showDiagnostic(result.error);
      scheduleRefresh();
    });
    r.clearBtn.addEventListener("click", () => {
      const project = getTokenProject();
      if (!project) return;
      const result = clearTokenOverride(project.activeTheme, key);
      if (!result.ok && result.error) showDiagnostic(result.error);
      scheduleRefresh();
    });
    return row;
  }
  function buildTokenGraphPanel() {
    state_default.ev.listen(TOKEN_GRAPH_EVENT, scheduleRefresh);
    state_default.ev.listen(TOKEN_GRAPH_DIAGNOSTIC_EVENT, (message) => showDiagnostic(message ?? ""));
    state_default.ev.listen(state_default.EV_LOADED, () => scheduleRefresh());
    themeSelect = /* @__PURE__ */ ui_default.quickh("select", { id: "tokenThemeSelect", "data-testid": "token-theme-select", "aria-label": "Active theme" });
    parentSelect = /* @__PURE__ */ ui_default.quickh("select", { id: "tokenParentSelect", "data-testid": "token-parent-select", "aria-label": "Parent theme" });
    newThemeIdInput = /* @__PURE__ */ ui_default.quickh(
      "input",
      {
        id: "tokenNewThemeId",
        type: "text",
        spellcheck: false,
        placeholder: "new theme id (e.g. dark)",
        "data-testid": "token-new-theme-id",
        "aria-label": "New theme id"
      }
    );
    addThemeBtn = /* @__PURE__ */ ui_default.quickh("button", { type: "button", id: "tokenAddThemeBtn", "data-testid": "token-add-theme-btn" }, "Add theme");
    diagnosticEl = /* @__PURE__ */ ui_default.quickh("div", { id: "tokenGraphDiagnostic", className: "token-graph-diagnostic", role: "alert", "data-testid": "token-diagnostic" });
    themeSelect.addEventListener("change", () => {
      const result = switchActiveTheme(themeSelect.value);
      if (!result.ok && result.error) showDiagnostic(result.error);
      scheduleRefresh();
    });
    parentSelect.addEventListener("change", () => {
      const project = getTokenProject();
      if (!project) return;
      const parent = parentSelect.value === "" ? null : parentSelect.value;
      const result = changeThemeParent(project.activeTheme, parent);
      if (!result.ok && result.error) showDiagnostic(result.error);
      scheduleRefresh();
    });
    const addTheme2 = () => {
      const id = newThemeIdInput.value.trim();
      if (!id) {
        showDiagnostic("Theme id must be a non-empty string.");
        return;
      }
      const result = addThemeAndActivate(id);
      if (result.ok) newThemeIdInput.value = "";
      else if (result.error) showDiagnostic(result.error);
      scheduleRefresh();
    };
    addThemeBtn.addEventListener("click", addTheme2);
    newThemeIdInput.addEventListener("keydown", (e) => {
      if (e.key === "Enter") {
        e.preventDefault();
        addTheme2();
      }
    });
    const rows = COLOR_ROLE_KEYS.map(buildTokenRow);
    rootEl = /* @__PURE__ */ ui_default.quickh("div", { id: "tokenGraphPanel", className: "token-graph-panel", "data-testid": "token-graph-panel" }, /* @__PURE__ */ ui_default.quickh("h4", { className: "color-section-header" }, "Theme inheritance"), /* @__PURE__ */ ui_default.quickh("div", { className: "token-graph-bar" }, /* @__PURE__ */ ui_default.quickh("label", { className: "token-control" }, "Theme", themeSelect), /* @__PURE__ */ ui_default.quickh("label", { className: "token-control" }, "Parent", parentSelect), /* @__PURE__ */ ui_default.quickh("label", { className: "token-control token-add-control" }, "New theme", /* @__PURE__ */ ui_default.quickh("span", { className: "token-add-row" }, newThemeIdInput, addThemeBtn))), diagnosticEl, /* @__PURE__ */ ui_default.quickh("p", { className: "token-graph-hint" }, "Colors resolve from the selected theme up its parent chain. A reference found in a parent is still looked up from the selected theme (late binding), so a child override can retarget an alias."), /* @__PURE__ */ ui_default.quickh("div", { className: "token-row token-row-head" }, /* @__PURE__ */ ui_default.quickh("span", { className: "token-row-name" }, "token"), /* @__PURE__ */ ui_default.quickh("span", { className: "token-effective-chip" }), /* @__PURE__ */ ui_default.quickh("span", { className: "token-row-origin" }, "source"), /* @__PURE__ */ ui_default.quickh("span", { className: "token-row-state" }, "override"), /* @__PURE__ */ ui_default.quickh("span", { className: "token-mode-select" }, "kind"), /* @__PURE__ */ ui_default.quickh("span", { className: "token-hex-input" }, "value / target"), /* @__PURE__ */ ui_default.quickh("span", { className: "token-apply-btn" }), /* @__PURE__ */ ui_default.quickh("span", { className: "token-clear-btn" })), /* @__PURE__ */ ui_default.quickh("div", { id: "tokenTokenList", className: "token-list", "data-testid": "token-token-list" }, rows));
    queueMicrotask(refreshTokenGraphPanel);
    return rootEl;
  }
  var TokenGraphPanel = {
    build: buildTokenGraphPanel,
    refresh: refreshTokenGraphPanel
  };
  var token_graph_default = TokenGraphPanel;

  // src/panels/colors.jsx
  var ColorsPanel = {
    build: colorsPanel,
    elements: {}
  };
  var EV_COLOR = "colorEdited";
  function colorField(name, event2, colorPickState, get, preview, set) {
    const updateCol = (_v) => {
      const col = get();
      if (col === void 0 || col === null) return;
      const el = colorPickState.element;
      const elpar = el.parentElement;
      el.value = col;
      const isInherited2 = state_default.theme.internal.inheritedColors[name] === true;
      if (isInherited2) {
        el.classList.add("inherited");
        if (elpar.parentElement === ui_default.id.manualColors) {
          ui_default.id.manualColors.removeChild(elpar);
          ui_default.id.autoColors.appendChild(elpar);
        }
      } else {
        el.classList.remove("inherited");
        if (elpar.parentElement === ui_default.id.autoColors) {
          ui_default.id.autoColors.removeChild(elpar);
          ui_default.id.manualColors.appendChild(elpar);
        }
      }
      el.dispatchEvent(new InputEvent("input"));
    };
    if (event2) state_default.ev.listen(event2, updateCol);
    state_default.ev.listen(state_default.EV_LOADED, updateCol);
    colorPickState.name = name;
    return ui_default.namespaced(colorPickState, "colorField", () => /* @__PURE__ */ ui_default.quickh("div", { className: "color-field" }, /* @__PURE__ */ ui_default.quickh("div", { type: "color", className: "color-input", style: `--color: ${get()}`, value: get(), onChange: (e) => {
      set(e.target.value);
    }, onInput: (e) => {
      preview(e.target.value);
      e.target.style.setProperty("--color", e.target.value);
    }, onClick: (e) => {
      e.preventDefault();
      ui_default.showWindow(ColorPickerWindow_default);
      ColorPickerWindow_default.retargetColorWindow(colorPickState);
    }, onCreate: (el) => {
      ColorsPanel.elements[name] = el;
      el.addEventListener("inheritReflow", updateCol);
    }, id: "element" }), /* @__PURE__ */ ui_default.quickh("label", { for: "element" }, name)));
  }
  function colorSections(name, children) {
    return /* @__PURE__ */ ui_default.quickh("div", null, /* @__PURE__ */ ui_default.quickh("h4", { className: "color-section-header" }, "Manual"), /* @__PURE__ */ ui_default.quickh("div", { id: "manualColors", className: "color-fields" }, children), /* @__PURE__ */ ui_default.quickh("h4", { className: "color-section-header" }, "Auto ", /* @__PURE__ */ ui_default.quickh("span", { className: "question-hint", title: "These colors derive from other colors by default for easier editing. You can change any of them to manual." }, ui_default.iconEl("circle-question", "regular"))), /* @__PURE__ */ ui_default.quickh("div", { id: "autoColors", className: "color-fields" }));
  }
  var reHCT = (params) => {
    return (colors) => {
      const base = params.baseref ?? params.base;
      const light = params.light ?? params.both;
      const dark = params.dark ?? light;
      const ref = params.baseref ?? (params.ref ?? "background");
      const refHct = toHCT(colors[ref] ?? ref);
      const hct = toHCT(colors[base] ?? base);
      if (base === "keyboardContainer") {
        console.log(params, refHct, hct);
      }
      let activeOverrides = refHct.t < 50 ? dark : light;
      activeOverrides = { ...activeOverrides };
      let alphaComposite = 1;
      for (const k of Object.keys(activeOverrides)) {
        if (k.startsWith("a") && k.length == 2) {
          const tk = k.slice(1);
          activeOverrides[tk] = hct[tk] + activeOverrides[k];
        }
      }
      let newColor = fromHCT({ ...hct, ...activeOverrides });
      if (base === "keyboardContainer") {
        console.log("    ", hct, activeOverrides, newColor);
      }
      if (alphaComposite < 1) {
        let oldRGB = HEXtoRGB(colors[base] ?? base);
        let intermediateRGB = HEXtoRGB(newColor);
        let newRGB = {
          r: intermediateRGB.r * alphaComposite + oldRGB.r * (1 - alphaComposite),
          g: intermediateRGB.g * alphaComposite + oldRGB.g * (1 - alphaComposite),
          b: intermediateRGB.b * alphaComposite + oldRGB.b * (1 - alphaComposite),
          a: 1
        };
        newColor = RGBtoHEX(newRGB);
      }
      return newColor;
    };
  };
  var InheritableColors = {
    background: reHCT({ baseref: "keyboardSurface", light: { t: 98 }, dark: { t: 6 } }),
    surface: reHCT({ base: "background" }),
    surfaceVariant: reHCT({ base: "background", light: { t: 90, ac: 4, ah: 8 }, dark: { t: 30, ac: 4, ah: 8 } }),
    inverseSurface: reHCT({ base: "background", light: { t: 20 }, dark: { t: 90 } }),
    surfaceTint: reHCT({ base: "primary" }),
    onBackground: reHCT({ baseref: "background", light: { t: 10 }, dark: { t: 90 } }),
    onSurface: reHCT({ baseref: "surface", light: { t: 10 }, dark: { t: 90 } }),
    onSurfaceVariant: reHCT({ baseref: "surfaceVariant", light: { t: 30 }, dark: { t: 80 } }),
    inverseOnSurface: reHCT({ baseref: "background", light: { t: 95 }, dark: { t: 20 } }),
    inversePrimary: reHCT({ base: "primary", light: { t: 80 }, dark: { t: 40 } }),
    secondary: reHCT({ base: "primary", light: { ah: -30, t: 40 }, dark: { ah: -30, t: 80 } }),
    tertiary: reHCT({ base: "primary", light: { ah: -90, t: 40 }, dark: { ah: -90, t: 80 } }),
    onPrimary: reHCT({ baseref: "primary", light: { t: 10 }, dark: { t: 90 } }),
    onSecondary: reHCT({ baseref: "secondary", light: { t: 20 }, dark: { t: 100 } }),
    onTertiary: reHCT({ baseref: "tertiary", light: { t: 20 }, dark: { t: 100 } }),
    primaryContainer: reHCT({ base: "primary", light: { t: 90 }, dark: { t: 30 } }),
    secondaryContainer: reHCT({ base: "secondary", light: { t: 90 }, dark: { t: 30 } }),
    tertiaryContainer: reHCT({ base: "tertiary", light: { t: 90 }, dark: { t: 30 } }),
    onPrimaryContainer: reHCT({ baseref: "primaryContainer", light: { t: 10 }, dark: { t: 90 } }),
    onSecondaryContainer: reHCT({ baseref: "secondaryContainer", light: { t: 10 }, dark: { t: 90 } }),
    onTertiaryContainer: reHCT({ baseref: "tertiaryContainer", light: { t: 10 }, dark: { t: 90 } }),
    error: reHCT({ base: "#FF0000", light: { t: 40 }, dark: { t: 80 } }),
    errorContainer: reHCT({ baseref: "error", light: { t: 30 }, dark: { t: 90 } }),
    onError: reHCT({ baseref: "error", light: { t: 20 }, dark: { t: 100 } }),
    onErrorContainer: reHCT({ baseref: "errorContainer", light: { t: 10 }, dark: { t: 90 } }),
    outline: reHCT({ base: "surface", light: { t: 50, a: 0.8 }, dark: { t: 60, a: 0.8 } }),
    outlineVariant: reHCT({ base: "surface", light: { t: 80, a: 0.4 }, dark: { t: 30, a: 0.4 } }),
    scrim: reHCT({ base: "surface", both: { t: 0 } }),
    surfaceBright: reHCT({ base: "surface", light: { t: 98 }, dark: { t: 24 } }),
    surfaceDim: reHCT({ base: "surface", light: { t: 87 }, dark: { t: 6 } }),
    surfaceContainer: reHCT({ baseref: "surface", light: { at: -4 }, dark: { at: 6 } }),
    surfaceContainerHigh: reHCT({ baseref: "surfaceContainer", light: { at: -2 }, dark: { at: 5 } }),
    surfaceContainerHighest: reHCT({ baseref: "surfaceContainer", light: { at: -4 }, dark: { at: 10 } }),
    surfaceContainerLow: reHCT({ baseref: "surfaceContainer", light: { at: 2 }, dark: { at: -2 } }),
    surfaceContainerLowest: reHCT({ baseref: "surfaceContainer", light: { at: 6 }, dark: { at: -8 } }),
    keyboardSurfaceDim: reHCT({ baseref: "surfaceContainer", light: { at: -4 }, dark: { at: -8 } }),
    keyboardContainerVariant: reHCT({ baseref: "keyboardContainer", light: { at: -8 }, dark: { at: -5 } }),
    onKeyboardContainer: reHCT({ baseref: "keyboardContainer", light: { aa: 0.5, t: 10 }, dark: { aa: 0.5, t: 90 } }),
    keyboardPress: reHCT({ base: "inversePrimary" }),
    keyboardContainerPressed: reHCT({ base: "outline", both: { a: 0.33 } }),
    onKeyboardContainerPressed: reHCT({ base: "outline", both: { a: 0 } })
  };
  function reflowInheritedColors(ignoreCurrent) {
    for (const [k, v] of Object.entries(InheritableColors)) {
      if (isInherited(k) && (ignoreCurrent === true || ColorPickerWindow_default.getCurrentElement() !== ColorsPanel.elements[k])) {
        state_default.theme.colors[k] = v(state_default.theme.colors);
        ColorsPanel.elements[k].dispatchEvent(new CustomEvent("inheritReflow"));
      }
    }
  }
  function isInherited(name) {
    return state_default.theme.internal.inheritedColors[name] === true;
  }
  function colorsPanel() {
    state_default.ev.listen(state_default.EV_LOADED, () => {
      reflowInheritedColors(false);
      if (state_default.tokenProject) {
        syncActiveTheme();
      } else {
        migrateThemeToGraph();
        syncActiveTheme();
      }
      token_graph_default.refresh();
    });
    state_default.ev.listen(TOKEN_GRAPH_EVENT, () => {
      token_graph_default.refresh();
      state_default.ev.emit(EV_COLOR);
      workcanvas_default.ev.emit("refresh", "token-graph");
    });
    return /* @__PURE__ */ ui_default.quickh("div", { id: "colorsPanel" }, /* @__PURE__ */ ui_default.quickh(token_graph_default.build, null), colorSections("Colors", Object.keys(DEFAULT_THEME.colors).map((k) => {
      let colorPickState = {
        getActions: () => {
          const result = [];
          const project = state_default.tokenProject;
          const active = project?.activeTheme;
          const hasLocalOverride = Boolean(project?.themes?.[active]?.tokens?.[k]);
          if (hasLocalOverride) {
            result.push({ "name": "Clear override (inherit)", "action": () => {
              const res = clearTokenOverride(active, k);
              if (!res.ok) {
                console.warn("Clear override rejected:", res.error);
              }
            } });
          }
          return result;
        },
        cancel: () => {
          try {
            syncActiveTheme();
          } catch (e) {
            console.error(e);
          }
          workcanvas_default.ev.emit("refresh", `cancel-${k}`);
        }
      };
      return colorField(
        k,
        EV_COLOR,
        colorPickState,
        () => state_default.theme.colors[k],
        (v) => {
          if (state_default.theme.colors[k] !== v) {
            state_default.theme.colors[k] = v;
            const el = ColorsPanel.elements[k];
            if (el) el.style.setProperty("--color", v);
            workcanvas_default.ev.emit("refresh", `preview${k}`);
          }
        },
        (v) => {
          const active = state_default.tokenProject?.activeTheme ?? "base";
          const result = applyTokenLiteral(active, k, v);
          if (!result.ok) {
            state_default.ev.emit(EV_COLOR);
          }
        }
      );
    })));
  }
  var colors_default = ColorsPanel;

  // src/panels/history.jsx
  var HistoryPanel = {
    build: historyPanel
  };
  function historyPanel() {
    state_default.ev.listen(state_default.EV_COMMAND, update);
    return /* @__PURE__ */ ui_default.quickh("div", { id: "historyPanel" });
  }
  function jumpTo(command, needRedo) {
    HistoryPanel.jumping = true;
    if (needRedo) {
      const redoIdx = state_default.redoableCommands.indexOf(command);
      if (redoIdx == -1) return;
      const numRedosNeeded = state_default.redoableCommands.length - redoIdx;
      console.log("redo", redoIdx, state_default.redoableCommands.length, numRedosNeeded);
      for (let i = 0; i < numRedosNeeded; i++) {
        state_default.redo();
      }
    } else {
      const undoIdx = state_default.commands.indexOf(command);
      if (undoIdx == -1) return;
      const numUndosNeeded = state_default.commands.length - undoIdx - 1;
      console.log("undo", undoIdx, state_default.commands.length, numUndosNeeded);
      for (let i = 0; i < numUndosNeeded; i++) {
        state_default.undo();
      }
    }
    HistoryPanel.jumping = false;
    update();
  }
  function update() {
    if (HistoryPanel.jumping === true) return;
    ui_default.id.historyPanel.replaceChildren(/* @__PURE__ */ ui_default.quickh("div", { className: "historyItems" }, state_default.redoableCommands.map((v) => /* @__PURE__ */ ui_default.quickh("button", { className: "redoable", onclick: (_e) => jumpTo(v, true) }, v.name)), state_default.commands.toReversed().map((v, i) => /* @__PURE__ */ ui_default.quickh("button", { className: `undoable ${i == 0 ? "top" : ""}`, onclick: (_e) => jumpTo(v, false) }, v.name))));
  }
  var history_default = HistoryPanel;

  // src/panels/metadata.jsx
  var EV_META_UPDATE = "metadataUpdated";
  function generateThemeId() {
    const author = state_default.theme.author.toLowerCase().replace(/\W+/g, "");
    const themeName = state_default.theme.name.replace(/\W/g, "").replace(/(?:^|\s|_|-)(\w)/g, (_, c) => c ? c.toUpperCase() : "");
    const result = `p.${author}.${themeName}`;
    return result;
  }
  function buildMetadataPanel(registerListeners) {
    const local5 = {};
    function updatePanel2() {
      local5.id.value = state_default.theme.id;
      local5.name.value = state_default.theme.name;
      local5.author.value = state_default.theme.author;
      local5.version.value = state_default.theme.version;
      if (local5.description)
        local5.description.value = state_default.theme.description;
    }
    function isValidRDNS(rdns) {
      const pattern = /^[a-z][a-z0-9]*(\.[a-z][a-z0-9]*)+$/i;
      return pattern.test(rdns) && rdns.length <= 253 && rdns.split(".").every((part) => part.length <= 63);
    }
    function onParamChange(paramName, validifier) {
      return (_ev) => {
        const oldValue = state_default.theme[paramName];
        const newValue = local5[paramName].value;
        if (!validifier || validifier(newValue)) {
          state_default.execute("Update metadata: " + paramName, () => {
            state_default.theme[paramName] = newValue;
          }, () => {
            state_default.theme[paramName] = oldValue;
          }, EV_META_UPDATE);
        } else {
          local5[paramName].value = oldValue;
        }
        local5[paramName].blur();
      };
    }
    if (registerListeners === true) {
      state_default.ev.listen(state_default.EV_LOADED, updatePanel2);
      state_default.ev.listen(EV_META_UPDATE, updatePanel2);
    }
    const result = ui_default.namespaced(
      local5,
      "metadata",
      () => /* @__PURE__ */ ui_default.quickh("div", { className: "asset-categories" }, /* @__PURE__ */ ui_default.quickh("div", { className: "asset-configurable" }, /* @__PURE__ */ ui_default.quickh("h3", null, "Metadata"), /* @__PURE__ */ ui_default.quickh("div", null, /* @__PURE__ */ ui_default.quickh("label", { for: "name" }, "Theme Name"), /* @__PURE__ */ ui_default.quickh(
        "input",
        {
          type: "text",
          id: "name",
          placeholder: "Super duper theme 123",
          onChange: onParamChange("name")
        }
      )), /* @__PURE__ */ ui_default.quickh("div", null, /* @__PURE__ */ ui_default.quickh("label", { for: "author" }, "Author"), /* @__PURE__ */ ui_default.quickh(
        "input",
        {
          type: "text",
          id: "author",
          placeholder: "Peter",
          onChange: onParamChange("author")
        }
      )), /* @__PURE__ */ ui_default.quickh("div", null, /* @__PURE__ */ ui_default.quickh("label", { for: "version" }, "Version"), /* @__PURE__ */ ui_default.quickh(
        "input",
        {
          type: "text",
          id: "version",
          placeholder: "1",
          onChange: onParamChange("version")
        }
      )), /* @__PURE__ */ ui_default.quickh("button", { style: "margin-top:8px;margin-bottom: 8px;", onClick: () => {
        local5["id"].value = generateThemeId();
        onParamChange("id", isValidRDNS)();
      } }, "Automatically pick ID from name and author"), /* @__PURE__ */ ui_default.quickh("div", null, /* @__PURE__ */ ui_default.quickh("label", { for: "id" }, "ID"), /* @__PURE__ */ ui_default.quickh(
        "input",
        {
          type: "text",
          id: "id",
          placeholder: "com.example.SuperDuperTheme123",
          onChange: onParamChange("id", isValidRDNS)
        }
      )), /* @__PURE__ */ ui_default.quickh("p", { className: "key-info-detail-value" }, "Note: ID should be a globally unique identifier of this theme. After publishing you must not change it!")))
    );
    if (!registerListeners) updatePanel2();
    return result;
  }
  var MetadataPanel = {
    build: () => buildMetadataPanel(true)
  };
  var metadata_default = MetadataPanel;

  // src/panels/assets.jsx
  var AssetsPanel = {
    build: makeAssetsPanel,
    openFilePicker
  };
  function openFilePicker(_ev) {
    openFilePickerWithKind(void 0);
  }
  function openFilePickerWithKind(kind) {
    if (!state_default.isProjectLoaded) {
      alert("Load a project first! File > New project...");
      return;
    }
    AssetsPanel.lastPickerKind = kind;
    ui_default.id.picker.accept = kind === "other" ? "image/*,font/*,.ttf,.otf" : "image/*";
    ui_default.id.picker.click();
  }
  var imageSizeLimits = {
    "background": 360,
    "icon": 360,
    "other": 2048
  };
  var checkImageSizeOk = (file, kind) => new Promise((resolve, reject) => {
    if (kind === "other") {
      if (getFileType(file.name) !== "image") {
        resolve();
        return;
      }
    }
    const limit = imageSizeLimits[kind];
    const reader = new FileReader();
    reader.onload = () => {
      const img = new Image();
      img.onload = () => {
        const px = img.width * img.height;
        if (px > limit * limit) {
          reject(`Image is too big! Must not exceed the area of ${limit}px x ${limit}px`);
        } else {
          resolve(true);
        }
      };
      img.onerror = () => reject("Failed to load image");
      img.src = reader.result;
    };
    reader.onerror = () => reject("Failed to read file");
    reader.readAsDataURL(file);
  });
  function assetContent() {
    const fileElems = {};
    const nextSiblings = {};
    state_default.ev.listen(assets_default.EV_FILE_ADDED, (fname) => {
      if (assets_default.store[fname].meta.builtin === true) return;
      let tgtParent;
      const kind = assets_default.store[fname].meta.kind;
      switch (kind) {
        case "background":
          tgtParent = ui_default.id.assetItemsBackground;
          break;
        case "icon":
          tgtParent = ui_default.id.assetItemsIcon;
          break;
        default:
          tgtParent = ui_default.id.assetItemsOther;
          break;
      }
      fileElems[fname] = /* @__PURE__ */ ui_default.quickh("div", { className: "file", draggable: "true", ondragstart: (ev) => {
        ev.dataTransfer.setData("editor/asset-id", fname);
        ev.dataTransfer.setData("editor/kind-" + kind, "true");
        ev.dataTransfer.effectAllowed = "link";
        document.body.classList.add("dragging-kind-" + kind);
      }, ondragend: (_ev) => {
        document.body.classList.remove("dragging-kind-" + kind);
      } }, /* @__PURE__ */ ui_default.quickh("img", { src: assets_default.store[fname].runtime.preview ?? "" }), /* @__PURE__ */ ui_default.quickh("div", { className: "labeled-input" }, /* @__PURE__ */ ui_default.quickh("label", null, "Filename"), /* @__PURE__ */ ui_default.quickh("input", { type: "text", value: assets_default.store[fname].meta.name, onchange: (ev) => {
        const obj = assets_default.store[fname];
        const oldName = obj.meta.name;
        const newName = ev.target.value;
        state_default.execute(
          `Rename ${oldName} to ${newName}`,
          () => {
            obj.meta.name = newName;
            ev.target.value = newName;
          },
          () => {
            obj.meta.name = oldName;
            ev.target.value = oldName;
          }
        );
      } })), /* @__PURE__ */ ui_default.quickh("button", { onclick: () => workcanvas_default.editAsset(fname) }, ui_default.iconEl("sliders")), /* @__PURE__ */ ui_default.quickh("button", { onclick: () => {
        const el = assets_default.store[fname];
        const newMeta = structuredClone(el.meta);
        function incrementFilename(filename) {
          const match = filename.match(/^(.*?)(\d*)(\.[^.]+)$/);
          if (!match) {
            const numMatch = filename.match(/^(.*?)(\d*)$/);
            const base2 = numMatch[1];
            const num2 = numMatch[2];
            const newNum2 = num2 ? parseInt(num2, 10) + 1 : 2;
            return base2 + newNum2;
          }
          const [, base, num, ext] = match;
          const newNum = num ? parseInt(num, 10) + 1 : 2;
          return base + newNum + ext;
        }
        newMeta.name = incrementFilename(newMeta.name);
        fetch(el.runtime.url).then((v) => v.blob()).then(
          (blob) => assets_default.loadSaved(
            state_default.unique(newMeta.name),
            newMeta,
            structuredClone(el.data),
            blob,
            true
          )
        );
      } }, ui_default.iconEl("clone")), /* @__PURE__ */ ui_default.quickh("button", { onclick: () => assets_default.remove(fname) }, ui_default.iconEl("trash")));
      if (nextSiblings[fname] && (tgtParent.contains(nextSiblings[fname]) || console.error("sibling gone?"))) {
        tgtParent.insertBefore(fileElems[fname], nextSiblings[fname]);
      } else if (tgtParent.children.length > 0) {
        tgtParent.insertBefore(fileElems[fname], tgtParent.children[0]);
      } else {
        tgtParent.appendChild(fileElems[fname]);
      }
    });
    state_default.ev.listen(assets_default.EV_FILE_REMOVED, (fname) => {
      if (fileElems[fname] === void 0) return;
      nextSiblings[fname] = fileElems[fname].nextSibling;
      fileElems[fname].parentElement.removeChild(fileElems[fname]);
    });
    state_default.ev.listen(assets_default.EV_IMG_LOADED, (fname) => {
      if (fileElems[fname])
        fileElems[fname].querySelector("img").src = assets_default.store[fname].runtime.preview ?? "";
    });
    return /* @__PURE__ */ ui_default.quickh("div", { className: "asset-categories" }, /* @__PURE__ */ ui_default.quickh(
      "input",
      {
        id: "picker",
        type: "file",
        accept: "image/*",
        style: "display: none;",
        onchange: (e) => {
          const file = e.target.files[0];
          if (!file) return;
          const kind = AssetsPanel.lastPickerKind;
          const split = file.name.toLowerCase().split(".");
          const extension = split[split.length - 1];
          const allowedExtensions = ["png", "webp"];
          if (kind === "other") {
            allowedExtensions.push("ttf");
            allowedExtensions.push("otf");
            allowedExtensions.push("jpg");
            allowedExtensions.push("jpeg");
          }
          if (allowedExtensions.indexOf(extension) === -1) {
            const readableName = kind === "background" ? "border" : kind;
            alert(`The file extension ${extension} is not in the supported list for ${readableName}: ${allowedExtensions}`);
          } else {
            checkImageSizeOk(file, kind).then(() => {
              assets_default.add(file, kind);
            }).catch(alert);
          }
        }
      }
    ), /* @__PURE__ */ ui_default.quickh("div", { className: "asset-category" }, /* @__PURE__ */ ui_default.quickh("div", { className: "asset-category-header" }, /* @__PURE__ */ ui_default.quickh("h4", null, "Border assets"), /* @__PURE__ */ ui_default.quickh("button", { title: ui_default.tooltipFor("insert.import"), onclick: () => openFilePickerWithKind("background") }, ui_default.iconEl("plus"))), /* @__PURE__ */ ui_default.quickh("div", { id: "assetItemsBackground" })), /* @__PURE__ */ ui_default.quickh("div", { className: "asset-category" }, /* @__PURE__ */ ui_default.quickh("div", { className: "asset-category-header" }, /* @__PURE__ */ ui_default.quickh("h4", null, "Icon assets"), /* @__PURE__ */ ui_default.quickh("button", { title: ui_default.tooltipFor("insert.import"), onclick: () => openFilePickerWithKind("icon") }, ui_default.iconEl("plus"))), /* @__PURE__ */ ui_default.quickh("div", { id: "assetItemsIcon" })), /* @__PURE__ */ ui_default.quickh("div", { className: "asset-category" }, /* @__PURE__ */ ui_default.quickh("div", { className: "asset-category-header" }, /* @__PURE__ */ ui_default.quickh("h4", null, "Other assets"), /* @__PURE__ */ ui_default.quickh("button", { title: ui_default.tooltipFor("insert.import"), onclick: () => openFilePickerWithKind("other") }, ui_default.iconEl("plus"))), /* @__PURE__ */ ui_default.quickh("div", { id: "assetItemsOther" })));
  }
  function makeAssetsPanel() {
    const tabs = [
      { name: "Assets", content: assetContent() },
      { name: "Metadata", content: metadata_default.build() },
      { name: "History", content: history_default.build() }
    ];
    return /* @__PURE__ */ ui_default.quickh("div", { className: "assets-panel" }, makeTabbedPanel("assets", tabs));
  }
  var assets_default2 = AssetsPanel;

  // src/panels/assetconfig.jsx
  var AssetConfigPanel = {
    build: buildAssetConfigPanel
  };
  function evaluateExpression(input, oldValue) {
    function run() {
      const expr = input.value.trim();
      if (!expr) return false;
      const tokens = expr.match(/-?\d*\.?\d+|[+\-*/()]/g);
      if (!tokens) return false;
      const result2 = evaluate(tokens);
      if (result2 !== null && isFinite(result2)) {
        input.value = result2;
        return true;
      } else {
        return false;
      }
    }
    function evaluate(tokens) {
      const output = [];
      const ops = [];
      const prec = { "+": 1, "-": 1, "*": 2, "/": 2 };
      for (const t of tokens) {
        if (/\d$/.test(t)) {
          output.push(parseFloat(t));
        } else if (t === "(") {
          ops.push(t);
        } else if (t === ")") {
          while (ops.length && ops[ops.length - 1] !== "(") {
            output.push(ops.pop());
          }
          ops.pop();
        } else {
          while (ops.length && prec[ops[ops.length - 1]] >= prec[t]) {
            output.push(ops.pop());
          }
          ops.push(t);
        }
      }
      while (ops.length) output.push(ops.pop());
      const stack = [];
      for (const t of output) {
        if (typeof t === "number") {
          stack.push(t);
        } else {
          const b = stack.pop(), a = stack.pop();
          if (a === void 0 || b === void 0) return null;
          switch (t) {
            case "+":
              stack.push(a + b);
              break;
            case "-":
              stack.push(a - b);
              break;
            case "*":
              stack.push(a * b);
              break;
            case "/":
              stack.push(b === 0 ? NaN : a / b);
              break;
          }
        }
      }
      return stack.length === 1 ? stack[0] : null;
    }
    const result = run();
    if (!result) input.value = oldValue;
    return result;
  }
  var colorPairs = {
    "primary": "onPrimary",
    "primaryContainer": "onPrimaryContainer",
    "secondary": "onSecondary",
    "secondaryContainer": "onSecondaryContainer",
    "tertiary": "onTertiary",
    "tertiaryContainer": "onTertiaryContainer",
    "background": "onBackground",
    "surface": "onSurface",
    "surfaceVariant": "onSurfaceVariant",
    "inverseSurface": "inverseOnSurface",
    "error": "onError",
    "errorContainer": "onErrorContainer",
    "surfaceBright": "onSurface",
    "surfaceDim": "onSurface",
    "surfaceContainer": "onSurface",
    "surfaceContainerHigh": "onSurface",
    "surfaceContainerHighest": "onSurface",
    "surfaceContainerLow": "onSurface",
    "surfaceContainerLowest": "onSurface",
    "keyboardSurface": "onSurface",
    "keyboardSurfaceDim": "onSurface",
    "keyboardContainer": "onKeyboardContainer",
    "keyboardContainerVariant": "onKeyboardContainer",
    "keyboardPress": "onKeyboardContainer"
  };
  function themeColorTokenPicker(id, onchange) {
    return /* @__PURE__ */ ui_default.quickh("div", { className: "theme-token-picker" }, /* @__PURE__ */ ui_default.quickh("label", { for: `${id}Select` }, "Choose a theme color:"), /* @__PURE__ */ ui_default.quickh("select", { name: id, id: `${id}Select`, onchange }, Object.keys(colorPairs).map(
      (v) => /* @__PURE__ */ ui_default.quickh("option", { value: v }, v)
    )));
  }
  function onExpressionField(ev, name, a, executeName, isInt) {
    if (!a) return;
    const path = Array.isArray(name) ? name : [name];
    if (path.length === 0) return;
    const old = getValueAtPath(a.data, path);
    if (old === void 0) return;
    if (!evaluateExpression(ev.target, old)) return;
    const result = (isInt === true ? parseInt : parseFloat)(ev.target.value);
    if (isNaN(result)) {
      ev.target.value = old;
      return;
    }
    state_default.execute(executeName, () => {
      setValueAtPath(a.data, path, result);
    }, () => {
      setValueAtPath(a.data, path, old);
    }, state_default.EV_ASSET_EDITED);
  }
  function getValueAtPath(obj, path) {
    let current = obj;
    for (let i = 0; i < path.length; i++) {
      if (current === null || current === void 0) return void 0;
      current = current[path[i]];
    }
    return current;
  }
  function setValueAtPath(obj, path, value) {
    let current = obj;
    for (let i = 0; i < path.length - 1; i++) {
      current = current[path[i]];
    }
    current[path[path.length - 1]] = value;
  }
  function replaceAssetOption() {
    const acceptableMime = () => {
      const asset = assets_default.store[state_default.editingAsset];
      return asset?.meta.type ?? "image";
    };
    const replaceAsset = (file) => {
      const fname = state_default.editingAsset;
      if (!fname) return;
      checkImageSizeOk(file, assets_default.store[fname].meta.kind).then(() => {
        assets_default.update(fname, file);
      }).catch(alert);
    };
    let inputEl;
    let hovering = false;
    const handlePaste = (ev) => {
      if (!hovering) return;
      const items = ev.clipboardData?.items;
      if (!items) return;
      for (let i = 0; i < items.length; i++) {
        const item = items[i];
        if (item.type.startsWith(acceptableMime() + "/")) {
          const blob = item.getAsFile();
          replaceAsset(blob);
          ev.preventDefault();
        }
      }
    };
    const dom2 = /* @__PURE__ */ ui_default.quickh(
      "div",
      {
        className: "asset-configurable",
        onMouseEnter: (_ev) => {
          hovering = true;
          window.addEventListener("paste", handlePaste);
        },
        onMouseLeave: (_ev) => {
          hovering = false;
          window.removeEventListener("paste", handlePaste);
        },
        ondrop: (ev) => {
          dom2.children[0].classList.remove("active");
          const tgtMime = acceptableMime() + "/";
          const fileItems = [...ev.dataTransfer.items].filter((item) => item.kind === "file" && item.type.startsWith(tgtMime));
          ev.preventDefault();
          if (fileItems.length > 0) {
            const file = fileItems[0].getAsFile();
            if (file) replaceAsset(file);
          }
        },
        ondragover: (ev) => {
          dom2.children[0].classList.remove("active");
          const tgtMime = acceptableMime() + "/";
          const fileItems = [...ev.dataTransfer.items].filter((item) => item.kind === "file" && item.type.startsWith(tgtMime));
          ev.preventDefault();
          if (fileItems.length > 0) {
            ev.dataTransfer.dropEffect = "copy";
            dom2.children[0].classList.add("active");
          } else {
            ev.dataTransfer.dropEffect = "none";
          }
        },
        ondragleave: (_ev) => {
          dom2.children[0].classList.remove("active");
        }
      },
      /* @__PURE__ */ ui_default.quickh(
        "div",
        {
          className: "replace-file-container",
          onclick: (ev) => {
            ev.preventDefault();
            inputEl.accept = acceptableMime() === "font" ? ".ttf,.otf" : "image/*";
            inputEl.click();
          }
        },
        /* @__PURE__ */ ui_default.quickh("div", { className: "replace-file-text" }, "Replace file: drag and drop, paste, or click")
      ),
      /* @__PURE__ */ ui_default.quickh(
        "input",
        {
          type: "file",
          accept: "image/*",
          style: "display: none;",
          oncreate: (el) => {
            inputEl = el;
          },
          onchange: (e) => {
            const file = e.target.files[0];
            replaceAsset(file);
          }
        }
      )
    );
    return dom2;
  }
  var RectDirections = ["left", "top", "right", "bottom"];
  function inlineRect(asset, name) {
    return /* @__PURE__ */ ui_default.quickh("div", { className: "inline-rect" }, RectDirections.map((direction) => /* @__PURE__ */ ui_default.quickh("div", null, /* @__PURE__ */ ui_default.quickh("label", { for: `${name}${direction}`, title: direction }, direction[0].toUpperCase()), /* @__PURE__ */ ui_default.quickh(
      "input",
      {
        type: "text",
        id: `${name}${direction}`,
        placeholder: "0.0",
        onchange: (ev) => onExpressionField(ev, [name, direction], asset(), `Update asset ${name} ${direction}`)
      }
    ))));
  }
  function backgroundAssetConfig() {
    let asset = void 0;
    const local5 = {};
    const EV_CONSTANT_COLOR_UPDATE = "constantcolorupdateassetconfig";
    const dom2 = ui_default.namespaced(local5, () => /* @__PURE__ */ ui_default.quickh("div", { className: "asset-categories", style: "display: none" }, replaceAssetOption(), /* @__PURE__ */ ui_default.quickh("div", { className: "asset-configurable" }, /* @__PURE__ */ ui_default.quickh("h3", null, "Colors"), /* @__PURE__ */ ui_default.quickh("div", { className: "check-radio" }, /* @__PURE__ */ ui_default.quickh(
      "input",
      {
        type: "radio",
        id: "constant",
        name: "fgkind",
        value: "constant",
        checked: true,
        onChange: (ev) => {
          const a = asset;
          if (ev.target.checked && a.data.colorKind !== "constant") {
            const oldKind = a.data.colorKind;
            state_default.execute("Set asset color to constant", () => {
              a.data.colorKind = "constant";
            }, () => {
              a.data.colorKind = oldKind;
            }, state_default.EV_ASSET_EDITED);
          }
        }
      }
    ), /* @__PURE__ */ ui_default.quickh("label", { for: "constant" }, "Constant")), /* @__PURE__ */ ui_default.quickh("div", { id: "colorFields", className: "color-fields2" }, colorField("Foreground", EV_CONSTANT_COLOR_UPDATE, {}, () => {
      if (asset !== void 0 && asset.data.foregroundConstant !== void 0) return asset.data.foregroundConstant;
      else return void 0;
    }, () => {
    }, (newColor) => {
      const a = asset;
      const oldColor = a.data.foregroundConstant;
      state_default.execute("Update asset foreground color", () => {
        a.data.foregroundConstant = newColor;
      }, () => {
        a.data.foregroundConstant = oldColor;
      }, state_default.EV_ASSET_EDITED);
    }), colorField("Background tint", EV_CONSTANT_COLOR_UPDATE, {}, () => {
      if (asset !== void 0 && asset.data.backgroundConstant !== void 0) return asset.data.backgroundConstant;
      else return void 0;
    }, () => {
    }, (newColor) => {
      const a = asset;
      const oldColor = a.data.backgroundConstant;
      state_default.execute("Update asset background color", () => {
        a.data.backgroundConstant = newColor;
      }, () => {
        a.data.backgroundConstant = oldColor;
      }, state_default.EV_ASSET_EDITED);
    })), /* @__PURE__ */ ui_default.quickh("div", { className: "check-radio" }, /* @__PURE__ */ ui_default.quickh(
      "input",
      {
        type: "radio",
        id: "themed",
        name: "fgkind",
        value: "themed",
        checked: true,
        onChange: (ev) => {
          const a = asset;
          if (ev.target.checked && a.data.colorKind !== "themed") {
            const oldKind = a.data.colorKind;
            state_default.execute("Set asset color to themed", () => {
              a.data.colorKind = "themed";
            }, () => {
              a.data.colorKind = oldKind;
            }, state_default.EV_ASSET_EDITED);
          }
        }
      }
    ), /* @__PURE__ */ ui_default.quickh("label", { for: "themed" }, "Themed")), themeColorTokenPicker("token", (ev) => {
      const a = asset;
      const oldFg = a.data.foregroundToken;
      const oldBg = a.data.backgroundToken;
      const newBg = ev.target.value;
      const newFg = colorPairs[newBg];
      if (newFg == null) {
        console.error("Invalid token selected:", newBg);
        return;
      }
      state_default.execute("Update asset color token", () => {
        a.data.backgroundToken = newBg;
        a.data.foregroundToken = newFg;
      }, () => {
        a.data.backgroundToken = oldBg;
        a.data.foregroundToken = oldFg;
      }, state_default.EV_ASSET_EDITED);
    })), /* @__PURE__ */ ui_default.quickh("div", { className: "asset-configurable" }, /* @__PURE__ */ ui_default.quickh("h3", null, "Padding"), /* @__PURE__ */ ui_default.quickh("button", { className: "tool-button", onclick: (_ev) => {
      workcanvas_default.changeAdjustTo("padding");
    } }, ui_default.iconEl("crop")), inlineRect(() => asset, "padding")), /* @__PURE__ */ ui_default.quickh("div", { className: "asset-configurable" }, /* @__PURE__ */ ui_default.quickh("h3", null, "Slice center"), /* @__PURE__ */ ui_default.quickh("button", { className: "tool-button", onclick: (_ev) => {
      workcanvas_default.changeAdjustTo("slicing");
    } }, ui_default.iconEl("crop")), inlineRect(() => asset, "slicing")), /* @__PURE__ */ ui_default.quickh("div", { className: "asset-configurable" }, /* @__PURE__ */ ui_default.quickh("h3", null, "Gap"), /* @__PURE__ */ ui_default.quickh("button", { className: "tool-button", onclick: (_ev) => {
      workcanvas_default.changeAdjustTo("gap");
    } }, ui_default.iconEl("crop")), inlineRect(() => asset, "gap")), /* @__PURE__ */ ui_default.quickh("div", { className: "asset-configurable" }, /* @__PURE__ */ ui_default.quickh("h3", null, "Density scaling"), /* @__PURE__ */ ui_default.quickh("div", null, /* @__PURE__ */ ui_default.quickh("label", { for: "targetDensity" }, "Target density"), /* @__PURE__ */ ui_default.quickh(
      "input",
      {
        type: "text",
        id: "targetDensity",
        placeholder: "640",
        onchange: (ev) => onExpressionField(ev, "targetDensity", asset, "Update asset density")
      }
    )))));
    const update2 = (a) => {
      asset = a;
      local5.constant.checked = asset.data.colorKind === "constant";
      local5.themed.checked = asset.data.colorKind === "themed";
      local5.tokenSelect.value = asset.data.backgroundToken;
      ["slicing", "padding", "gap"].forEach((a2) => {
        RectDirections.forEach((b) => {
          local5[a2 + b].value = asset.data[a2][b];
        });
      });
      local5.targetDensity.value = asset.data.targetDensity;
      state_default.ev.emit(EV_CONSTANT_COLOR_UPDATE);
    };
    const show = (a) => {
      asset = a;
      dom2.style.display = "";
    };
    return { show, update: update2, dom: dom2 };
  }
  function iconAssetConfig() {
    let asset = void 0;
    const dom2 = /* @__PURE__ */ ui_default.quickh("div", { className: "asset-categories", style: "display: none" }, replaceAssetOption(), /* @__PURE__ */ ui_default.quickh("div", { className: "asset-configurable" }, /* @__PURE__ */ ui_default.quickh("h3", null, "Density scaling"), /* @__PURE__ */ ui_default.quickh("div", null, /* @__PURE__ */ ui_default.quickh("label", { for: "iconDensityScaling" }, "Target density"), /* @__PURE__ */ ui_default.quickh(
      "input",
      {
        type: "text",
        id: "iconDensityScaling",
        placeholder: "640",
        onchange: (ev) => onExpressionField(ev, "targetDensity", asset, "Update asset density")
      }
    ))));
    const update2 = (a) => {
      asset = a;
      ui_default.id.iconDensityScaling.value = asset.data.targetDensity;
    };
    const show = (a) => {
      asset = a;
      dom2.style.display = "";
    };
    return { show, update: update2, dom: dom2 };
  }
  function otherAssetConfig() {
    let asset = void 0;
    const local5 = {};
    const dom2 = ui_default.namespaced(local5, () => /* @__PURE__ */ ui_default.quickh("div", { className: "asset-categories", style: "display: none" }, replaceAssetOption(), /* @__PURE__ */ ui_default.quickh("div", { className: "asset-configurable", id: "bgcropping" }, /* @__PURE__ */ ui_default.quickh("h3", null, "Background cropping"), /* @__PURE__ */ ui_default.quickh("button", { className: "tool-button", onclick: (_ev) => {
      workcanvas_default.changeAdjustTo("cropping");
    } }, ui_default.iconEl("crop")), inlineRect(() => asset, "cropping"))));
    const update2 = (a) => {
      asset = a;
      local5.bgcropping.style.display = asset.meta.type === "image" ? "unset" : "none";
      ["cropping"].forEach((a2) => {
        RectDirections.forEach((b) => {
          local5[a2 + b].value = asset.data[a2][b];
        });
      });
    };
    const show = (a) => {
      asset = a;
      dom2.style.display = "";
    };
    return { show, update: update2, dom: dom2 };
  }
  function buildAssetConfigPanel() {
    const configs = {
      background: backgroundAssetConfig(),
      icon: iconAssetConfig(),
      other: otherAssetConfig()
    };
    state_default.ev.listen(state_default.EV_EDITING_ASSET_CHANGE, () => {
      const fname = state_default.editingAsset;
      const isEditingAsset = fname !== void 0;
      Array.from(ui_default.id.assetConfigPanel.children).forEach((v) => v.style.display = "none");
      if (isEditingAsset) {
        const asset = assets_default.store[fname];
        const kind = asset.meta.kind;
        configs[kind].show(asset);
        configs[kind].update(asset);
      } else {
        ui_default.id.noAssetEditingMessage.style.display = "";
      }
    });
    state_default.ev.listen(state_default.EV_ASSET_EDITED, () => {
      const fname = state_default.editingAsset;
      const isEditingAsset = fname !== void 0;
      if (isEditingAsset) {
        const asset = assets_default.store[fname];
        const kind = asset.meta.kind;
        configs[kind].update(asset);
      }
    });
    return /* @__PURE__ */ ui_default.quickh("div", { id: "assetConfigPanel", style: "min-height: 100%" }, /* @__PURE__ */ ui_default.quickh("div", { id: "noAssetEditingMessage", className: "asset-categories" }, /* @__PURE__ */ ui_default.quickh("div", { className: "asset-configurable" }, /* @__PURE__ */ ui_default.quickh("p", null, "Click ", ui_default.iconEl("sliders"), " on an asset in the Assets tab to configure it"))), configs.background.dom, configs.icon.dom, configs.other.dom);
  }
  var assetconfig_default = AssetConfigPanel;

  // src/windows/GoogleFontPickerWindow.jsx
  var local = {};
  var fonts = {};
  var filteredFonts = [];
  var searchQuery = "";
  var selectedCategory = "ALL";
  var loadedFontFamilies = /* @__PURE__ */ new Set();
  var renderedCount = 0;
  var ITEMS_PER_PAGE = 30;
  var CATEGORIES = {
    ALL: "All",
    SANS_SERIF: "Sans Serif",
    SERIF: "Serif",
    DISPLAY: "Display",
    HANDWRITING: "Handwriting",
    MONOSPACE: "Monospace"
  };
  function fontPickerContents() {
    local = {};
    filteredFonts = [];
    searchQuery = "";
    selectedCategory = "ALL";
    loadedFontFamilies.clear();
    renderedCount = 0;
    if (Object.keys(fonts).length === 0) {
      fetch("fonts.json").then((v) => v.json()).then((v) => {
        fonts = v;
        updateContents();
      }).catch((err) => {
        console.error("Failed to load fonts:", err);
        if (local.contents) {
          local.contents.innerHTML = "Error loading fonts.";
        }
      });
    }
    return ui_default.namespaced(local, () => /* @__PURE__ */ ui_default.quickh("div", { id: "root", className: "font-picker-window" }, /* @__PURE__ */ ui_default.quickh("div", { id: "header", className: "font-picker-header" }, /* @__PURE__ */ ui_default.quickh(
      "input",
      {
        id: "search",
        type: "text",
        placeholder: "Search fonts...",
        oninput: (e) => {
          searchQuery = e.target.value.toLowerCase();
          renderedCount = 0;
          updateContents();
        }
      }
    ), /* @__PURE__ */ ui_default.quickh("div", { id: "categories", style: "display: flex; gap: 4px; flex-wrap: wrap;" }, Object.entries(CATEGORIES).map(
      ([key, label]) => /* @__PURE__ */ ui_default.quickh(
        "button",
        {
          id: `cat-${key}`,
          onclick: () => {
            selectedCategory = key;
            renderedCount = 0;
            updateContents();
          }
        },
        label
      )
    ))), /* @__PURE__ */ ui_default.quickh("div", { id: "contents", className: "font-picker-contents", oncreate: () => updateContents() }, /* @__PURE__ */ ui_default.quickh("div", { id: "sentinel", style: "height: 1px;" })), /* @__PURE__ */ ui_default.quickh("div", { id: "footer", className: "font-picker-footer" }, /* @__PURE__ */ ui_default.quickh("span", { id: "count" }), "\xA0|\xA0", /* @__PURE__ */ ui_default.quickh("span", null, "For more filtering options browse ", /* @__PURE__ */ ui_default.quickh("a", { style: "color:#2af;", href: "https://fonts.google.com/" }, "Google Fonts")))));
  }
  function getFilteredFonts() {
    let result = Object.values(fonts);
    if (selectedCategory !== "ALL") {
      result = result.filter((f) => f.category === selectedCategory);
    }
    if (searchQuery) {
      result = result.filter((f) => f.name.toLowerCase().includes(searchQuery));
    }
    return result;
  }
  var previewText = "AaBbCc QWERTYUIOP";
  function loadFontPreview(name) {
    const family = encodeURIComponent(name);
    if (loadedFontFamilies.has(family)) return Promise.resolve(true);
    loadedFontFamilies.add(family);
    return new Promise((resolve) => {
      const link = document.createElement("link");
      link.href = `https://fonts.googleapis.com/css?family=${family}&text=${encodeURIComponent(previewText)}`;
      link.rel = "stylesheet";
      link.onload = () => resolve(true);
      link.onerror = () => {
        loadedFontFamilies.delete(family);
        resolve(false);
      };
      document.head.appendChild(link);
    });
  }
  function createFontCard(font) {
    return /* @__PURE__ */ ui_default.quickh(
      "div",
      {
        className: "font-card",
        "data-font-name": font.name,
        onmouseenter: (e) => {
          e.target.style.borderColor = "var(--primary)";
        },
        onmouseleave: (e) => {
          e.target.style.borderColor = "var(--border-high)";
        },
        onclick: () => onFontSelected(font.name)
      },
      /* @__PURE__ */ ui_default.quickh("div", { className: "font-card-header" }, /* @__PURE__ */ ui_default.quickh("span", { className: "name" }, font.name), /* @__PURE__ */ ui_default.quickh("span", { className: "category" }, font.category.replace("_", " "))),
      /* @__PURE__ */ ui_default.quickh(
        "div",
        {
          className: "font-preview",
          "data-font": font.name,
          oncreate: (el) => local._fontObserver.observe(el)
        },
        previewText
      ),
      /* @__PURE__ */ ui_default.quickh("div", { className: "font-card-footer" }, font.designer)
    );
  }
  function setupIntersectionObserver() {
    if (local._fontObserver && local._scrollObserver) {
      return;
    }
    const fontObserver = new IntersectionObserver((entries) => {
      entries.forEach((entry) => {
        if (entry.isIntersecting) {
          const previewEl = entry.target;
          const fontName = previewEl.dataset.font;
          loadFontPreview(fontName).then(() => {
            previewEl.style.fontFamily = `'${fontName}', sans-serif`;
            previewEl.style.visibility = "visible";
          });
          fontObserver.unobserve(previewEl);
        }
      });
    }, {
      root: local.contents,
      rootMargin: "100px 0px",
      threshold: 0
    });
    const scrollObserver = new IntersectionObserver((entries) => {
      entries.forEach((entry) => {
        if (entry.isIntersecting && renderedCount < filteredFonts.length) {
          loadMoreItems();
        }
      });
    }, {
      root: local.contents,
      rootMargin: "200px 0px",
      threshold: 0
    });
    local._fontObserver = fontObserver;
    local._scrollObserver = scrollObserver;
  }
  function loadMoreItems() {
    const start = renderedCount;
    const end = Math.min(start + ITEMS_PER_PAGE, filteredFonts.length);
    const newItems = filteredFonts.slice(start, end);
    const fragment = document.createDocumentFragment();
    newItems.forEach((font) => {
      const card = createFontCard(font);
      fragment.appendChild(card);
    });
    if (start === 0) {
      local.contents.innerHTML = "";
    }
    local.contents.appendChild(fragment);
    renderedCount = end;
    updateCount();
    if (local.sentinel.parentElement === local.contents) {
      local.contents.removeChild(local.sentinel);
    }
    if (renderedCount < filteredFonts.length) {
      local.contents.appendChild(local.sentinel);
      local._scrollObserver.observe(local.sentinel);
    }
  }
  function updateContents() {
    if (!local.contents) return;
    if (local.sentinel.parentElement === local.contents) {
      local.contents.removeChild(local.sentinel);
    }
    if (Object.keys(fonts).length === 0) {
      local.contents.innerHTML = "Loading fonts...";
      if (local.count) local.count.textContent = "";
      return;
    }
    filteredFonts = getFilteredFonts();
    Object.keys(CATEGORIES).forEach((key) => {
      const btn = local[`cat-${key}`];
      if (btn) {
        const isSelected = key === selectedCategory;
        btn.style.fontWeight = isSelected ? "bold" : "normal";
        btn.style.background = isSelected ? "var(--primary)" : "var(--bg-lowest)";
        btn.style.color = isSelected ? "var(--on-primary)" : "var(--fg-high)";
      }
    });
    renderedCount = 0;
    local.contents.innerHTML = "";
    setupIntersectionObserver();
    if (filteredFonts.length === 0) {
      local.contents.replaceChildren(/* @__PURE__ */ ui_default.quickh("div", { style: "text-align: center; padding: 40px; color: var(--fg-highest);" }, "No fonts match your search."));
      updateCount();
      return;
    }
    loadMoreItems();
  }
  function updateCount() {
    if (local.count) {
      local.count.textContent = `Showing ${renderedCount} of ${filteredFonts.length} font${filteredFonts.length !== 1 ? "s" : ""}`;
    }
  }
  function onFontSelected(name) {
    const fontKey = Object.keys(fonts).find((f) => fonts[f].name === name);
    const filename = fontKey + ".ttf";
    const fontUrl = "https://sapples.net/google-fonts-ttf/" + filename;
    fetch(fontUrl).then((v) => v.blob()).then((v) => {
      assets_default.add(v, "other", filename);
      alert("Font asset added: " + filename + ". Set it in Config > Font");
    }).catch((e) => {
      alert("An error occurred while fetching: " + e);
    });
    ui_default.closeWindow(GoogleFontPickerWindow);
  }
  var GoogleFontPickerWindow = {
    name: "Font Picker",
    contents: fontPickerContents
  };
  var GoogleFontPickerWindow_default = GoogleFontPickerWindow;

  // src/panels/config.jsx
  var EV_CONFIG_UPDATE = "configUpdated";
  var local2 = {};
  function updatePanel() {
    local2.borders.checked = state_default.theme.options.autoBorders;
    local2.centerHints.checked = state_default.theme.options.centerHints;
    workcanvas_default.ev.emit("refresh", "config update");
  }
  function fileDragTarget(id, changeEvent, get, onSet) {
    const el = /* @__PURE__ */ ui_default.quickh("div", { id, className: `file highlight-on-drag-kind-other`, ondrop: (e) => {
      local2[id].classList.remove("dragover");
      const assetName = e.dataTransfer.getData("editor/asset-id");
      if (!assetName) return;
      const asset = assets_default.store[assetName];
      if (!asset) return;
      if (asset.meta.kind !== "other") return;
      onSet(assetName);
    }, ondragover: (e) => {
      if (!e.dataTransfer.types.includes("editor/asset-id") || !e.dataTransfer.types.includes("editor/kind-other")) return;
      e.preventDefault();
      local2[id].classList.add("dragover");
      e.dataTransfer.dropEffect = "link";
    }, ondragleave: (e) => {
      e.preventDefault();
      local2[id].classList.remove("dragover");
    } }, changeableFileImg("other", get()?.url, onSet), /* @__PURE__ */ ui_default.quickh("p", { className: "file-name" }, get()?.name ?? "[none]"), /* @__PURE__ */ ui_default.quickh("div", { style: "flex: 1" }), /* @__PURE__ */ ui_default.quickh("button", { onclick: () => {
      onSet(void 0);
    } }, ui_default.iconEl("xmark")));
    state_default.ev.listen([state_default.EV_LOADED, changeEvent, assets_default.EV_IMG_LOADED], () => {
      console.log(id, get());
      el.getElementsByTagName("img")[0].src = get()?.runtime?.preview ?? "";
      el.getElementsByTagName("p")[0].innerText = get()?.meta?.name ?? "[none]";
    });
    return el;
  }
  function capitalize(s) {
    return String(s[0]).toUpperCase() + String(s).slice(1);
  }
  function sliderFor(local5, name, id, get, set, limits) {
    const valId = id + "Val";
    state_default.ev.listen([EV_CONFIG_UPDATE, state_default.EV_LOADED], () => {
      local5[id].value = get();
      local5[valId].innerText = local5[id].value;
    });
    return /* @__PURE__ */ ui_default.quickh("div", null, /* @__PURE__ */ ui_default.quickh("label", { for: id }, capitalize(name), ": "), /* @__PURE__ */ ui_default.quickh(
      "input",
      {
        type: "range",
        id,
        min: limits?.min ?? 0,
        max: limits?.max ?? 1,
        step: limits?.step ?? 0.01,
        value: "1.0",
        onInput: (_ev) => {
          local5[valId].innerText = local5[id].value;
        },
        onChange: (_ev) => {
          const old = get();
          const newv = +local5[id].value;
          if (old === newv) return;
          state_default.execute("Set bg " + name, () => {
            set(newv);
          }, () => {
            set(old);
          }, EV_CONFIG_UPDATE);
        }
      }
    ), /* @__PURE__ */ ui_default.quickh("span", { id: valId, style: "min-width:36px" }, "1.0"));
  }
  function buildPanel() {
    state_default.ev.listen([state_default.EV_LOADED, EV_CONFIG_UPDATE], updatePanel);
    return ui_default.namespaced(
      local2,
      "configpanel",
      () => /* @__PURE__ */ ui_default.quickh("div", { className: "asset-categories" }, /* @__PURE__ */ ui_default.quickh("div", { className: "asset-configurable" }, /* @__PURE__ */ ui_default.quickh("h3", null, "Keyboard"), /* @__PURE__ */ ui_default.quickh("div", { className: "check-radio" }, /* @__PURE__ */ ui_default.quickh(
        "input",
        {
          type: "checkbox",
          id: "borders",
          onChange: (ev) => {
            const old = state_default.theme.options.autoBorders;
            const newv = ev.target.checked;
            state_default.execute("Toggle key borders", () => {
              state_default.theme.options.autoBorders = newv;
            }, () => {
              state_default.theme.options.autoBorders = old;
            }, EV_CONFIG_UPDATE);
          }
        }
      ), /* @__PURE__ */ ui_default.quickh("label", { for: "borders" }, "Key borders")), sliderFor(
        local2,
        "roundedness",
        "roundedness",
        () => state_default.theme.options.roundedness,
        (v) => {
          state_default.theme.options.roundedness = v;
        },
        { min: 0, max: 3, step: 0.1 }
      ), /* @__PURE__ */ ui_default.quickh("div", { className: "check-radio" }, /* @__PURE__ */ ui_default.quickh(
        "input",
        {
          type: "checkbox",
          id: "centerHints",
          onChange: (ev) => {
            const old = state_default.theme.options.centerHints;
            const newv = ev.target.checked;
            state_default.execute("Toggle center hints", () => {
              state_default.theme.options.centerHints = newv;
            }, () => {
              state_default.theme.options.centerHints = old;
            }, EV_CONFIG_UPDATE);
          }
        }
      ), /* @__PURE__ */ ui_default.quickh("label", { for: "centerHints" }, "Center hints"))), /* @__PURE__ */ ui_default.quickh("div", { className: "asset-configurable" }, /* @__PURE__ */ ui_default.quickh("h3", null, "Key text"), sliderFor(
        local2,
        "text scale",
        "scaleText",
        () => state_default.theme.options.scaleText,
        (v) => {
          state_default.theme.options.scaleText = v;
        },
        { min: 0, max: 2, step: 0.1 }
      ), sliderFor(
        local2,
        "hint scale",
        "scaleHints",
        () => state_default.theme.options.scaleHints,
        (v) => {
          state_default.theme.options.scaleHints = v;
        },
        { min: 0, max: 2, step: 0.1 }
      ), sliderFor(
        local2,
        "text weight",
        "weightText",
        () => state_default.theme.options.weightText,
        (v) => {
          state_default.theme.options.weightText = v;
        },
        { min: 100, max: 900, step: 100 }
      ), sliderFor(
        local2,
        "hint weight",
        "weightHints",
        () => state_default.theme.options.weightHints,
        (v) => {
          state_default.theme.options.weightHints = v;
        },
        { min: 100, max: 900, step: 100 }
      )), /* @__PURE__ */ ui_default.quickh("div", { className: "asset-configurable" }, /* @__PURE__ */ ui_default.quickh("h3", null, "Background image"), fileDragTarget(
        "background",
        EV_CONFIG_UPDATE,
        () => assets_default.store[state_default.theme.assets.background.image],
        (to) => {
          const old = state_default.theme.assets.background.image;
          if (to === old) return;
          const verb = to ? "Set" : "Unset";
          state_default.execute(`${verb} background`, () => {
            state_default.theme.assets.background.image = to;
          }, () => {
            state_default.theme.assets.background.image = old;
          }, EV_CONFIG_UPDATE);
        }
      ), sliderFor(
        local2,
        "opacity",
        "opacity",
        () => state_default.theme.assets.background.opacity,
        (v) => {
          state_default.theme.assets.background.opacity = v;
        }
      ), sliderFor(
        local2,
        "action bar opacity",
        "actionBarOpacity",
        () => state_default.theme.assets.background.actionBarOpacity,
        (v) => {
          state_default.theme.assets.background.actionBarOpacity = v;
        }
      ), /* @__PURE__ */ ui_default.quickh("div", null, /* @__PURE__ */ ui_default.quickh("button", { onclick: () => {
        if (!state_default.theme.assets.background.image) {
          alert("Set a background first!");
          return;
        }
        const aname = state_default.theme.assets.background.image;
        workcanvas_default.editAsset(aname);
        workcanvas_default.changeAdjustTo("cropping");
      } }, "Crop"))), /* @__PURE__ */ ui_default.quickh("div", { className: "asset-configurable" }, /* @__PURE__ */ ui_default.quickh("h3", null, "Font"), fileDragTarget(
        "font",
        EV_CONFIG_UPDATE,
        () => assets_default.store[state_default.theme.assets.font],
        (to) => {
          const old = state_default.theme.assets.font;
          if (to === old) return;
          const verb = to ? "Set" : "Unset";
          state_default.execute(`${verb} font`, () => {
            state_default.theme.assets.font = to;
          }, () => {
            state_default.theme.assets.font = old;
          }, EV_CONFIG_UPDATE);
        }
      ), /* @__PURE__ */ ui_default.quickh("div", null, /* @__PURE__ */ ui_default.quickh("button", { onclick: () => ui_default.showWindow(GoogleFontPickerWindow_default) }, "Browse Google fonts"))))
    );
  }
  var ConfigPanel = {
    build: buildPanel
  };
  var config_default = ConfigPanel;

  // src/keyboard/qualifiers-input.jsx
  var VALID_TOKENS = /* @__PURE__ */ new Set([
    "normal",
    "functional",
    "action",
    "spacebar",
    "pressed",
    "popup",
    "stickyoff",
    "stickyon",
    "nobackground",
    "morekey",
    "morekeysbox",
    "code",
    "label",
    "icon",
    "ratio",
    "outputtext",
    "layout",
    "row",
    "col",
    "rowmod",
    "colmod",
    "layer"
  ]);
  var KEY_KIND_TOKENS = /* @__PURE__ */ new Set([
    "normal",
    "functional",
    "action",
    "spacebar",
    "stickyoff",
    "stickyon",
    "nobackground",
    "morekey",
    "morekeysbox"
  ]);
  var ICON_NAMES = /* @__PURE__ */ new Set([
    "shift_key",
    "shift_key_shifted",
    "delete_key",
    "settings_key",
    "space_key",
    "space_key_for_number_layout",
    "enter_key",
    "go_key",
    "search_key",
    "send_key",
    "next_key",
    "done_key",
    "previous_key",
    "tab_key",
    "zwnj_key",
    "zwj_key",
    "numpad",
    "action_emoji",
    "action_settings",
    "action_paste",
    "action_text_edit",
    "action_themes",
    "action_undo",
    "action_redo",
    "action_voice_input",
    "action_system_voice_input",
    "action_switch_language",
    "action_clipboard_history",
    "action_mem_dbg",
    "action_cut",
    "action_copy",
    "action_select_all",
    "action_more",
    "action_bugs",
    "action_keyboard_modes",
    "action_up",
    "action_down",
    "action_left",
    "action_right"
  ]);
  var TOKEN_DESCRIPTIONS = {
    "normal": "- Typical light-colored letter keys (qwerty)",
    "functional": "- Darker-colored functional keys (shift, comma)",
    "action": "- Bright enter key",
    "spacebar": "- Light-colored spacebar",
    "pressed": "- Key is pressed",
    "popup": "- Key's popup",
    "stickyoff": "- Shift key without sticky",
    "stickyon": "- Shift key toggled",
    "nobackground": "- Keys without background (number row)",
    "morekey": "- Focused morekey",
    "morekeysbox": "- More keys box",
    "code": "%d - Match key by code ID",
    "label": "%s - Match key by its label",
    "icon": "%s - Match key by its icon",
    "outputtext": "%s - Match key by its output text",
    "layout": "%s - Match keys by keyboard layout",
    "row": "%d - Match keys by row index",
    "col": "%d - Match keys by column index",
    "rowmod": "%d %d - Row modulo condition",
    "colmod": "%d %d - Column modulo condition",
    "ratio": "%s - Match keys by aspect ratio",
    "layer": "%d"
  };
  var ARG_CONSUMERS = {
    "code": 1,
    "label": 1,
    "icon": 1,
    "outputtext": 1,
    "layout": 1,
    "row": 1,
    "col": 1,
    "ratio": 1,
    "rowmod": 2,
    "colmod": 2,
    "layer": 1
  };
  var RATIO_NAMES = /* @__PURE__ */ new Set(["Tallest", "Tall", "Squarish", "Wide", "ExtraWide", "Widest"]);
  var selectedIndex = -1;
  var currentSuggestions = [];
  function getCurrentTokenInfo(editor) {
    const sel = window.getSelection();
    if (!sel.rangeCount) return { textBefore: "", currentToken: "", tokenStart: 0 };
    const range = sel.getRangeAt(0);
    const preCaretRange = range.cloneRange();
    preCaretRange.selectNodeContents(editor);
    preCaretRange.setEnd(range.endContainer, range.endOffset);
    const offset = preCaretRange.toString().length;
    const fullText = editor.innerText;
    const textBefore = fullText.substring(0, offset);
    const lastSpace = textBefore.lastIndexOf(" ");
    const tokenStart = lastSpace === -1 ? 0 : lastSpace + 1;
    const currentToken = textBefore.substring(tokenStart).trim();
    const includesAnyKindTokens = [...KEY_KIND_TOKENS].some((v) => fullText.includes(v));
    return { textBefore, currentToken, tokenStart, offset, includesAnyKindTokens };
  }
  function needsArgument(editor) {
    const text = editor.innerText;
    const tokens = text.split(/\s+/).filter((t) => t.length);
    if (tokens.length === 0) return false;
    const lastToken = tokens[tokens.length - 1];
    if (text.endsWith(" ") && ARG_CONSUMERS[lastToken]) {
      const consumed = ARG_CONSUMERS[lastToken];
      let argCount = 0;
      for (let i = tokens.length - 1; i > tokens.indexOf(lastToken); i--) {
        if (!VALID_TOKENS.has(tokens[i]) || ARG_CONSUMERS[tokens[i - 1]]) argCount++;
        else break;
      }
      return argCount < consumed ? { token: lastToken, remaining: consumed - argCount } : false;
    }
    if (tokens.length >= 2) {
      const prevToken = tokens[tokens.length - 2];
      if (ARG_CONSUMERS[prevToken] && !text.endsWith(" ")) {
        const consumed = ARG_CONSUMERS[prevToken];
        let argCount = 1;
        for (let i = tokens.length - 2; i > tokens.indexOf(prevToken); i--) {
          if (!VALID_TOKENS.has(tokens[i]) || ARG_CONSUMERS[tokens[i - 1]]) argCount++;
          else break;
        }
        return argCount <= consumed ? { token: prevToken, remaining: consumed - argCount + 1 } : false;
      }
    }
    return false;
  }
  function getSuggestions(editor) {
    const { currentToken, includesAnyKindTokens } = getCurrentTokenInfo(editor);
    const argNeed = needsArgument(editor);
    if (argNeed) {
      const { token } = argNeed;
      if (token === "ratio") {
        return [...RATIO_NAMES].filter((r) => r.toLowerCase().startsWith(currentToken.toLowerCase())).map((r) => ({ text: r, desc: "Aspect ratio range", full: `ratio ${r}` }));
      }
      if (token === "icon") {
        return [...ICON_NAMES].filter((icon) => icon.toLowerCase().includes(currentToken.toLowerCase())).map((icon) => ({ text: icon, desc: "Icon ID", full: `icon ${icon}` }));
      }
      return [];
    }
    return [...VALID_TOKENS].filter(
      (t) => !includesAnyKindTokens || !KEY_KIND_TOKENS.has(t)
    ).filter((t) => t.toLowerCase().startsWith(currentToken.toLowerCase())).map((t) => ({ text: t, desc: TOKEN_DESCRIPTIONS[t] || "", full: t }));
  }
  function showAutocomplete(editor, listEl) {
    currentSuggestions = getSuggestions(editor);
    selectedIndex = -1;
    if (currentSuggestions.length === 0) {
      listEl.classList.remove("visible");
      editor.setAttribute("aria-expanded", "false");
      return;
    }
    listEl.replaceChildren(...currentSuggestions.map(
      (s, i) => /* @__PURE__ */ ui_default.quickh("li", { role: "option", "data-index": i, "data-text": s.text, onmouseenter: (_ev) => workcanvas_default.previewSelector(s.text) }, s.text, /* @__PURE__ */ ui_default.quickh("span", { class: "desc" }, s.desc))
    ));
    listEl.classList.add("visible");
    editor.setAttribute("aria-expanded", "true");
  }
  function insertSuggestion(editor, suggestion) {
    const { textBefore, tokenStart } = getCurrentTokenInfo(editor);
    const argNeed = needsArgument(editor);
    let newText;
    if (argNeed && !textBefore.endsWith(" ")) {
      newText = textBefore.substring(0, tokenStart) + suggestion + " ";
    } else if (argNeed && textBefore.endsWith(" ")) {
      newText = textBefore + suggestion + " ";
    } else {
      newText = textBefore.substring(0, tokenStart) + suggestion + " ";
    }
    const fullText = editor.innerText;
    const afterCursor = fullText.substring(textBefore.length);
    editor.innerText = newText + afterCursor;
    const newOffset = newText.length;
    restoreCursor(editor, newOffset);
    render2(editor, editor.parentElement.querySelector("input"));
  }
  function selectItem(listEl, index) {
    const items = listEl.querySelectorAll("li");
    items.forEach((item, i) => {
      item.setAttribute("aria-selected", i === index ? "true" : "false");
      if (i === index) item.scrollIntoView({ block: "nearest" });
    });
    selectedIndex = index;
    workcanvas_default.previewSelector(currentSuggestions[index].full);
  }
  function validate(tokens) {
    const errors = [];
    let i = 0;
    while (i < tokens.length) {
      const token = tokens[i];
      if (!VALID_TOKENS.has(token)) {
        errors.push({ pos: i, msg: `Unknown token "${token}"` });
        i++;
        continue;
      }
      const needed = ARG_CONSUMERS[token] || 0;
      const available = tokens.length - i - 1;
      if (needed > 0 && available < needed) {
        errors.push({ pos: i, msg: `"${token}" needs ${needed} argument${needed > 1 ? "s" : ""}, found ${available}` });
        break;
      }
      if (token === "ratio" && !RATIO_NAMES.has(tokens[i + 1])) {
        errors.push({ pos: i + 1, msg: `"${tokens[i + 1]}" is not a valid ratio name. Use: ${[...RATIO_NAMES].join(", ")}` });
      }
      if (token === "icon" && !ICON_NAMES.has(tokens[i + 1])) {
        errors.push({ pos: i + 1, msg: `"${tokens[i + 1]}" is not a valid icon. Use: ${[...ICON_NAMES].join(", ")}` });
      }
      if ((token === "row" || token === "col") && isNaN(parseInt(tokens[i + 1]))) {
        errors.push({ pos: i + 1, msg: `Expected integer, got "${tokens[i + 1]}"` });
      }
      if ((token === "rowmod" || token === "colmod") && (isNaN(parseInt(tokens[i + 1])) || isNaN(parseInt(tokens[i + 2])))) {
        const bad = isNaN(parseInt(tokens[i + 1])) ? i + 1 : i + 2;
        errors.push({ pos: bad, msg: `Expected integer, got "${tokens[bad]}"` });
      }
      i += 1 + needed;
    }
    if (i < tokens.length) {
      errors.push({ pos: i, msg: `Unexpected value "${tokens[i]}" without a parameter` });
    }
    return errors;
  }
  function render2(editor, hiddenInput, textOverride) {
    const text = textOverride ?? editor.innerText;
    hiddenInput.value = text;
    const hadFocus = document.activeElement === editor;
    let cursorOffset = -1;
    if (hadFocus) {
      const sel = window.getSelection();
      if (sel.rangeCount > 0) {
        const range = sel.getRangeAt(0);
        const preCaretRange = range.cloneRange();
        preCaretRange.selectNodeContents(editor);
        preCaretRange.setEnd(range.endContainer, range.endOffset);
        cursorOffset = preCaretRange.toString().length;
      }
    }
    const tokens = text.trim().split(/\s+/).filter((t) => t.length);
    const errors = validate(tokens);
    const errorSet = new Set(errors.map((e) => e.pos));
    const errorMap = Object.fromEntries(errors.map((e) => [e.pos, e.msg]));
    let html = "";
    tokens.forEach((token, idx) => {
      let cls = "token-valid";
      if (errorSet.has(idx)) cls = "token-invalid";
      else if (idx > 0 && errorSet.has(idx - 1) && ARG_CONSUMERS[tokens[idx - 1]]) cls = "token-string";
      else if (idx > 1 && errorSet.has(idx - 2) && ARG_CONSUMERS[tokens[idx - 2]] === 2) cls = "token-string";
      else if (idx > 0 && !errorSet.has(idx - 1) && ARG_CONSUMERS[tokens[idx - 1]]) cls = "token-arg";
      else if (idx > 1 && !errorSet.has(idx - 2) && ARG_CONSUMERS[tokens[idx - 2]] === 2) cls = "token-arg";
      const title = errorMap[idx] ? `title="${errorMap[idx].replace(/"/g, "&quot;")}"` : "";
      html += `<span class="${cls}" ${title}>${token.replace(/</g, "&lt;")}</span>`;
      if (idx < tokens.length - 1) html += " ";
    });
    if (text.endsWith(" ")) html += " ";
    if (text.startsWith(" ")) html = " " + html;
    editor.innerHTML = html || "<br>";
    if (hadFocus && cursorOffset != -1) {
      restoreCursor(editor, cursorOffset);
    }
  }
  function restoreCursor(editor, targetOffset) {
    const sel = window.getSelection();
    const range = document.createRange();
    let currentOffset = 0;
    let found = false;
    function traverse(node) {
      if (found) return;
      if (node.nodeType === Node.TEXT_NODE) {
        const nodeLength = node.textContent.length;
        if (currentOffset + nodeLength >= targetOffset) {
          const offsetInNode = Math.min(targetOffset - currentOffset, nodeLength);
          range.setStart(node, offsetInNode);
          range.collapse(true);
          found = true;
          return;
        }
        currentOffset += nodeLength;
      } else if (node.nodeType === Node.ELEMENT_NODE) {
        for (const child of node.childNodes) {
          traverse(child);
          if (found) return;
        }
      }
    }
    traverse(editor);
    if (!found) {
      const lastText = findLastTextNode(editor);
      if (lastText) {
        range.setStart(lastText, lastText.length);
        range.collapse(true);
      } else {
        range.selectNodeContents(editor);
        range.collapse(false);
      }
    }
    sel.removeAllRanges();
    sel.addRange(range);
  }
  function findLastTextNode(node) {
    if (node.nodeType === Node.TEXT_NODE) return node;
    for (let i = node.childNodes.length - 1; i >= 0; i--) {
      const found = findLastTextNode(node.childNodes[i]);
      if (found) return found;
    }
    return null;
  }
  function qualifierInput(v, kind, EV_MATCHRULE2) {
    const local5 = {};
    const dom2 = ui_default.namespaced(local5, () => /* @__PURE__ */ ui_default.quickh("div", { style: "display: contents;" }, /* @__PURE__ */ ui_default.quickh(
      "div",
      {
        class: "qualifier-editor",
        id: "editor",
        contenteditable: "true",
        spellcheck: "false",
        role: "combobox",
        "aria-autocomplete": "list",
        "aria-expanded": "false",
        "aria-controls": "autocomplete-list",
        oninput: (_ev) => {
          render2(local5.editor, local5.hiddenInput);
          showAutocomplete(local5.editor, local5.autocompleteList);
          workcanvas_default.previewSelector(local5.hiddenInput.value);
        },
        onfocus: (_ev) => {
          render2(local5.editor, local5.hiddenInput);
          showAutocomplete(local5.editor, local5.autocompleteList);
          workcanvas_default.previewSelector(local5.hiddenInput.value);
        },
        onkeydown: (e) => {
          const editor = local5.editor;
          const listEl = local5.autocompleteList;
          if (!listEl.classList.contains("visible") || currentSuggestions.length === 0) {
            if (e.key === "Enter") {
              e.preventDefault();
              local5.editor.blur();
            }
          } else {
            switch (e.key) {
              case "ArrowDown":
                e.preventDefault();
                selectItem(listEl, Math.min(selectedIndex + 1, currentSuggestions.length - 1));
                break;
              case "ArrowUp":
                e.preventDefault();
                selectItem(listEl, Math.max(selectedIndex - 1, 0));
                break;
              case "Enter":
              case "Tab":
                e.preventDefault();
                if (selectedIndex >= 0) {
                  insertSuggestion(editor, currentSuggestions[selectedIndex].text);
                } else if (currentSuggestions.length === 1) {
                  insertSuggestion(editor, currentSuggestions[0].text);
                  if (e.key === "Enter") local5.editor.blur();
                }
                listEl.classList.remove("visible");
                editor.setAttribute("aria-expanded", "false");
                break;
              case "Escape":
                listEl.classList.remove("visible");
                editor.setAttribute("aria-expanded", "false");
                break;
            }
          }
        },
        onblur: (_ev) => {
          local5.autocompleteList.classList.remove("visible");
          local5.editor.setAttribute("aria-expanded", "false");
          workcanvas_default.previewSelector("");
          const oldSelector = v.selector;
          const newSelector = local5.hiddenInput.value.trim();
          if (oldSelector !== newSelector)
            state_default.execute(
              `Edit ${kind} selector`,
              () => {
                v.selector = newSelector;
                render2(local5.editor, local5.hiddenInput, newSelector);
              },
              () => {
                v.selector = oldSelector;
                render2(local5.editor, local5.hiddenInput, oldSelector);
              },
              EV_MATCHRULE2
            );
        }
      }
    ), /* @__PURE__ */ ui_default.quickh(
      "ul",
      {
        class: "autocomplete-list",
        id: "autocompleteList",
        role: "listbox",
        onmousedown: (e) => {
          const li = e.target.closest("li");
          if (!li || !li.dataset?.text) return;
          e.preventDefault();
          insertSuggestion(local5.editor, li.dataset.text);
          local5.autocompleteList.classList.remove("visible");
          local5.editor.setAttribute("aria-expanded", "false");
        }
      }
    ), /* @__PURE__ */ ui_default.quickh("input", { type: "hidden", name: "qualifier", id: "hiddenInput", value: v.selector, oncreate: () => {
      render2(local5.editor, local5.hiddenInput, v.selector);
    } })));
    return dom2;
  }

  // src/windows/AssetPickerWindow.jsx
  var currentTarget = void 0;
  function onSelect(fname) {
    if (!currentTarget) return;
    if (!assets_default.store[fname] || assets_default.store[fname].meta.kind !== currentTarget.kind) return;
    currentTarget.callback(fname);
    currentTarget = void 0;
    WindowWrapper_default.close(AssetPickerWindow);
  }
  function contentsOfKind(kind) {
    let name;
    if (kind === "background") {
      name = "Border assets";
    } else if (kind === "icon") {
      name = "Icon assets";
    } else {
      name = "Other assets";
    }
    return /* @__PURE__ */ ui_default.quickh("div", { className: "asset-category" }, /* @__PURE__ */ ui_default.quickh("div", { className: "asset-category-header" }, /* @__PURE__ */ ui_default.quickh("h4", null, name), /* @__PURE__ */ ui_default.quickh("button", { title: ui_default.tooltipFor("insert.import"), onclick: () => openFilePickerWithKind(kind) }, ui_default.iconEl("plus"))), /* @__PURE__ */ ui_default.quickh("div", null, Object.keys(assets_default.store).filter((k) => assets_default.store[k].meta.kind === kind && !assets_default.store[k].meta.builtin).map((k) => {
      return /* @__PURE__ */ ui_default.quickh("div", { className: "file selectable", onclick: () => onSelect(k) }, /* @__PURE__ */ ui_default.quickh("img", { src: assets_default.store[k].runtime.preview ?? "" }), /* @__PURE__ */ ui_default.quickh("p", null, assets_default.store[k].meta.name));
    })));
  }
  var local3 = {};
  function assetPickerWindowContents() {
    state_default.ev.listen([assets_default.EV_FILE_ADDED, assets_default.EV_FILE_REMOVED, assets_default.EV_IMG_LOADED], refresh);
    return ui_default.namespaced(local3, () => /* @__PURE__ */ ui_default.quickh("div", { id: "root", style: "max-width: 400px;" }));
  }
  function refresh() {
    if (!local3.root) return;
    if (!currentTarget) return;
    local3.root.replaceChildren(contentsOfKind(currentTarget.kind));
  }
  function retarget(kind, callback) {
    currentTarget = { kind, callback };
    WindowWrapper_default.spawn(AssetPickerWindow);
    refresh();
  }
  var AssetPickerWindow = {
    name: "Asset Picker",
    contents: assetPickerWindowContents,
    show: retarget,
    persist: true,
    onClose: () => {
      currentTarget = void 0;
    }
  };
  var AssetPickerWindow_default = AssetPickerWindow;

  // src/panels/upper.jsx
  var UpperPanel = {
    build: makeUpperPanel
  };
  var BordersPanel = {
    build: borderContent
  };
  var KIND_BACKGROUND = "background";
  var KIND_ICON = "icon";
  var EV_MATCHRULE = "matchrule";
  function insertNewMatchrule(kind, idx, initial) {
    if (!state_default.isProjectLoaded) {
      alert("Load a project first! File > New project...");
      return;
    }
    const obj = {
      id: state_default.unique(),
      selector: initial ?? "",
      asset: ""
    };
    const arr = kind === KIND_ICON ? state_default.theme.assets.icon : state_default.theme.assets.key;
    state_default.execute(
      `Insert ${kind}`,
      () => {
        arr.splice(idx ?? 0, 0, obj);
        state_default.ev.emit(EV_MATCHRULE);
      },
      () => {
        const idx2 = arr.indexOf(obj);
        if (idx2 != -1) {
          arr.splice(idx2, 1);
        }
        state_default.ev.emit(EV_MATCHRULE);
      }
    );
  }
  function changeableFileImg(kind, src, updateToAsset) {
    return /* @__PURE__ */ ui_default.quickh("div", { className: "img-container" }, /* @__PURE__ */ ui_default.quickh("img", { title: `Drag a ${kind} asset from the assets panel here.`, draggable: false, src: src ?? "missing.png" }), /* @__PURE__ */ ui_default.quickh("button", { className: "change-button", onclick: (_ev) => {
      AssetPickerWindow_default.show(kind, (fname) => {
        updateToAsset(fname);
      });
    } }, ui_default.iconEl("pen-to-square")));
  }
  function borderContent() {
    const elems = {};
    const updateMatchruleElem = (el, v) => {
      const img = el.querySelector("img");
      img.src = "";
      if (v.asset && assets_default.store[v.asset]) {
        img.src = assets_default.store[v.asset].runtime.url;
      } else {
        img.src = "missing.png";
      }
      return el;
    };
    const highlightedElements = [];
    const makeElem = (kind, v) => {
      const local5 = {};
      const updateToAsset = (asset) => {
        if (asset && assets_default.store[asset] && assets_default.store[asset].meta.kind === kind) {
          const oldAsset = v.asset;
          state_default.execute(
            `Update ${kind} asset`,
            () => {
              v.asset = asset;
            },
            () => {
              v.asset = oldAsset;
            },
            EV_MATCHRULE
          );
        }
      };
      elems[v.id] = ui_default.namespaced(local5, () => /* @__PURE__ */ ui_default.quickh("div", { className: `file highlight-on-drag-kind-${kind}`, ondrop: (e) => {
        elems[v.id].classList.remove("dragover");
        const asset = e.dataTransfer.getData("editor/asset-id");
        updateToAsset(asset);
        e.preventDefault();
      }, ondragover: (e) => {
        if (!event.dataTransfer.types.includes("editor/asset-id") || !event.dataTransfer.types.includes("editor/kind-" + kind)) return;
        e.preventDefault();
        elems[v.id].classList.add("dragover");
        e.dataTransfer.dropEffect = "link";
      }, ondragleave: (e) => {
        e.preventDefault();
        elems[v.id].classList.remove("dragover");
      } }, /* @__PURE__ */ ui_default.quickh("div", { className: "file-grip", detectPointer: (ev, pk) => {
        ev.preventDefault();
        highlightedElements.forEach((el) => {
          el.classList.remove("highlight-above");
          el.classList.remove("highlight-below");
          el.classList.remove("highlight-dragging");
        });
        highlightedElements.splice(0, highlightedElements.length);
        const parentContainer = ui_default.id[kind === KIND_BACKGROUND ? "borderItems" : "iconItems"];
        let matchedChild = void 0;
        let isMatchingBottom = false;
        let i = 0;
        for (const child of parentContainer.children) {
          const rect = child.getBoundingClientRect();
          if (rect.top < ev.clientY && rect.bottom > ev.clientY) {
            matchedChild = child;
            isMatchingBottom = ev.clientY > (rect.bottom + rect.top) / 2;
            break;
          }
          i++;
        }
        if (isMatchingBottom) i++;
        if (matchedChild === void 0) {
          return;
        }
        if (pk === 0) {
          parentContainer.classList.add("dragging-file");
        }
        if (pk === 2) {
          parentContainer.classList.remove("dragging-file");
          const arr = kind === KIND_ICON ? state_default.theme.assets.icon : state_default.theme.assets.key;
          const idx = arr.indexOf(v);
          if (i > idx) i--;
          if (idx != -1 && idx != i) {
            state_default.execute(
              `Rearrange ${kind}`,
              () => {
                arr.splice(idx, 1);
                arr.splice(i, 0, v);
                state_default.ev.emit(EV_MATCHRULE);
              },
              () => {
                arr.splice(i, 1);
                arr.splice(idx, 0, v);
                state_default.ev.emit(EV_MATCHRULE);
              }
            );
          }
        } else {
          const selfEl = elems[v.id];
          if (matchedChild !== selfEl) {
            matchedChild.classList.add(isMatchingBottom ? "highlight-below" : "highlight-above");
            highlightedElements.push(matchedChild);
          }
          if (selfEl) {
            selfEl.classList.add("highlight-dragging");
            highlightedElements.push(selfEl);
          }
        }
      } }, ui_default.iconEl("grip-vertical")), changeableFileImg(kind, "", updateToAsset), /* @__PURE__ */ ui_default.quickh("div", { className: "labeled-input" }, /* @__PURE__ */ ui_default.quickh("label", null, "Matchrule"), qualifierInput(v, kind, EV_MATCHRULE)), /* @__PURE__ */ ui_default.quickh("button", { onclick: () => {
        const arr = kind === KIND_ICON ? state_default.theme.assets.icon : state_default.theme.assets.key;
        const idx = arr.indexOf(v);
        if (idx != -1) {
          state_default.execute(
            `Remove ${kind}`,
            () => {
              arr.splice(idx, 1);
              state_default.ev.emit(EV_MATCHRULE);
            },
            () => {
              arr.splice(idx, 0, v);
              state_default.ev.emit(EV_MATCHRULE);
            }
          );
        }
      } }, ui_default.iconEl("trash")), /* @__PURE__ */ ui_default.quickh("div", { className: "add-onhover-area" }, /* @__PURE__ */ ui_default.quickh("button", { className: "add-onhover", onClick: () => {
        const arr = kind === KIND_ICON ? state_default.theme.assets.icon : state_default.theme.assets.key;
        const idx = arr.indexOf(v);
        if (idx != -1) {
          insertNewMatchrule(kind, idx + 1);
        }
      } }, ui_default.iconEl("plus"))), /* @__PURE__ */ ui_default.quickh("div", { className: "add-onhover-area above" }, /* @__PURE__ */ ui_default.quickh("button", { className: "add-onhover", onClick: () => {
        const arr = kind === KIND_ICON ? state_default.theme.assets.icon : state_default.theme.assets.key;
        const idx = arr.indexOf(v);
        if (idx != -1) {
          insertNewMatchrule(kind, idx);
        }
      } }, ui_default.iconEl("plus")))));
      return elems[v.id];
    };
    const updateChildren = () => {
      ui_default.id.borderItems.replaceChildren(...state_default.theme.assets.key.map(
        (v) => updateMatchruleElem(elems[v] ?? makeElem(KIND_BACKGROUND, v), v)
      ));
      ui_default.id.iconItems.replaceChildren(...state_default.theme.assets.icon.map(
        (v) => updateMatchruleElem(elems[v] ?? makeElem(KIND_ICON, v), v)
      ));
    };
    state_default.ev.listen(EV_MATCHRULE, () => {
      workcanvas_default.ev.emit("refresh", EV_MATCHRULE);
      updateChildren();
    });
    state_default.ev.listen(state_default.EV_LOADED, () => {
      updateChildren();
    });
    return /* @__PURE__ */ ui_default.quickh("div", { className: "asset-categories" }, /* @__PURE__ */ ui_default.quickh("div", { className: "asset-category" }, /* @__PURE__ */ ui_default.quickh("div", { className: "asset-category-header" }, /* @__PURE__ */ ui_default.quickh("h4", null, "Border matchrules"), /* @__PURE__ */ ui_default.quickh("button", { onclick: () => insertNewMatchrule(KIND_BACKGROUND, 0) }, ui_default.iconEl("plus"))), /* @__PURE__ */ ui_default.quickh("div", { id: "borderItems" })), /* @__PURE__ */ ui_default.quickh("div", { className: "asset-category" }, /* @__PURE__ */ ui_default.quickh("div", { className: "asset-category-header" }, /* @__PURE__ */ ui_default.quickh("h4", null, "Icon matchrules"), /* @__PURE__ */ ui_default.quickh("button", { onclick: () => insertNewMatchrule(KIND_ICON, 0) }, ui_default.iconEl("plus"))), /* @__PURE__ */ ui_default.quickh("div", { id: "iconItems" })));
  }
  function makeUpperPanel() {
    const tabs = [
      { name: "Matchrules", content: BordersPanel.build() },
      { name: "Asset", content: assetconfig_default.build() },
      { name: "Colors", content: colors_default.build() },
      { name: "Config", content: config_default.build() }
    ];
    return /* @__PURE__ */ ui_default.quickh("div", { className: "config-panel" }, makeTabbedPanel("config", tabs));
  }
  var upper_default = UpperPanel;

  // src/panels/main.jsx
  var PanelManager = {
    build: makeMainPanel
  };
  function resizeVerticalFlexSplit() {
    return /* @__PURE__ */ ui_default.quickh(
      "div",
      {
        style: "width: 100%; height: 0.25rem; cursor: row-resize;",
        onmousedown: (e) => {
          const el = e.target;
          const par = el.parentElement;
          const prevEl = el.previousElementSibling;
          const nextEl = el.nextElementSibling;
          const move = (e2) => {
            const splitGap = (e2.clientY - par.offsetTop) / par.offsetHeight;
            prevEl.style.flex = splitGap;
            nextEl.style.flex = 1 - splitGap;
          };
          const up = () => {
            removeEventListener("mousemove", move);
            removeEventListener("mouseup", up);
          };
          addEventListener("mousemove", move);
          addEventListener("mouseup", up);
          e.preventDefault();
        }
      }
    );
  }
  function resizeHorizontalPxSplit() {
    return /* @__PURE__ */ ui_default.quickh(
      "div",
      {
        style: "width: 0.2rem; height: 100%; cursor: col-resize;",
        onmousedown: (e) => {
          const el = e.target;
          const par = el.parentElement;
          const prevEl = el.previousElementSibling;
          const nextEl = el.nextElementSibling;
          const move = (e2) => {
            const splitGap = (e2.clientX - par.offsetLeft) / par.offsetWidth;
            prevEl.style.flex = splitGap;
            nextEl.style.flex = 1 - splitGap;
          };
          const up = () => {
            removeEventListener("mousemove", move);
            removeEventListener("mouseup", up);
          };
          addEventListener("mousemove", move);
          addEventListener("mouseup", up);
          e.preventDefault();
        }
      }
    );
  }
  function makeMainPanel() {
    return /* @__PURE__ */ ui_default.quickh("div", { className: "workspace" }, /* @__PURE__ */ ui_default.quickh("div", { className: "left-panel" }, tools_default.build()), /* @__PURE__ */ ui_default.quickh("div", { className: "mid-area" }, workcanvas_default.build()), resizeHorizontalPxSplit(), /* @__PURE__ */ ui_default.quickh("div", { className: "right-panel" }, upper_default.build(), resizeVerticalFlexSplit(), assets_default2.build()));
  }
  var main_default = PanelManager;

  // src/windows/GenerateRectangleWindow.jsx
  function generateRoundedRect(width, height, roundPercent, tint, padding) {
    const canvas = document.createElement("canvas");
    canvas.width = width + padding * 2;
    canvas.height = height + padding * 2;
    const ctx = canvas.getContext("2d");
    const maxRadius = Math.min(width, height) / 2;
    const radius = maxRadius * (roundPercent / 100);
    ctx.fillStyle = tint;
    ctx.beginPath();
    ctx.roundRect(padding, padding, width, height, radius);
    ctx.fill();
    return canvas;
  }
  var local4 = {};
  var numRects = 0;
  function contents() {
    let backgroundColor = "#ffffff";
    let foregroundColor = "#000000";
    const previewBg = (newColor) => {
      backgroundColor = newColor;
      update2();
    };
    const previewFg = (newColor) => {
      foregroundColor = newColor;
      update2();
    };
    const dom2 = ui_default.namespaced(local4, "rectangleGenerator", () => /* @__PURE__ */ ui_default.quickh("div", { className: "rectanglegen-window" }, /* @__PURE__ */ ui_default.quickh("div", { className: "rectanglegen-preview", id: "preview" }), /* @__PURE__ */ ui_default.quickh("div", { className: "rectanglegen-opts" }, /* @__PURE__ */ ui_default.quickh("div", null, /* @__PURE__ */ ui_default.quickh("label", { className: "label-left", for: "scale" }, "Diagonal: "), /* @__PURE__ */ ui_default.quickh("input", { type: "range", id: "scale", min: "64", max: "256", value: "170" }), /* @__PURE__ */ ui_default.quickh("span", { id: "scaleVal" }, "170"), "px"), /* @__PURE__ */ ui_default.quickh("div", null, /* @__PURE__ */ ui_default.quickh("label", { className: "label-left", for: "aspect" }, "Aspect: "), /* @__PURE__ */ ui_default.quickh("input", { type: "range", id: "aspect", min: "0.5", max: "2.0", step: "0.01", value: "1.0" }), /* @__PURE__ */ ui_default.quickh("span", { id: "aspectVal" }, "0.5")), /* @__PURE__ */ ui_default.quickh("div", null, /* @__PURE__ */ ui_default.quickh("label", { className: "label-left", for: "round" }, "Roundedness: "), /* @__PURE__ */ ui_default.quickh("input", { type: "range", id: "round", min: "0", max: "100", value: "70" }), /* @__PURE__ */ ui_default.quickh("span", { id: "roundVal" }, "70"), "%"), /* @__PURE__ */ ui_default.quickh("div", null, /* @__PURE__ */ ui_default.quickh("label", { className: "label-left" }, "Background: "), colorField("BG color", "", {}, () => backgroundColor, previewBg, previewBg)), /* @__PURE__ */ ui_default.quickh("div", null, /* @__PURE__ */ ui_default.quickh("label", { className: "label-left" }, "Text: "), colorField("FG color", "", {}, () => foregroundColor, previewFg, previewFg)), /* @__PURE__ */ ui_default.quickh("div", null, /* @__PURE__ */ ui_default.quickh("label", { className: "label-left", for: "padding" }, "Padding: "), /* @__PURE__ */ ui_default.quickh("input", { type: "range", id: "padding", min: "0", max: "64", value: "0" }), /* @__PURE__ */ ui_default.quickh("span", { id: "paddingVal" }, "0"), "px"), /* @__PURE__ */ ui_default.quickh("div", { className: "action-buttons" }, /* @__PURE__ */ ui_default.quickh("button", { explicit: true, onClick: (_ev) => {
      ui_default.closeWindow(RectangleWindow);
    } }, "Cancel"), /* @__PURE__ */ ui_default.quickh("button", { explicit: true, onClick: (_ev) => {
      insertRectangle();
      ui_default.closeWindow(RectangleWindow);
    } }, "Insert")))));
    let prevCanvas = void 0;
    function insertRectangle() {
      if (prevCanvas === void 0) return;
      (async () => {
        const bg = backgroundColor;
        backgroundColor = "#ffffff";
        update2();
        const blob = await new Promise((res) => prevCanvas.toBlob(res));
        backgroundColor = bg;
        const round = +local4.round.value;
        const padding = +local4.padding.value;
        const width = prevCanvas.width;
        const height = prevCanvas.height;
        const rectWidth = width - 2 * padding;
        const rectHeight = height - 2 * padding;
        const xBegin = rectWidth / 2 * (round / 100) + padding;
        const xEnd = width - xBegin;
        const yBegin = rectHeight / 2 * (round / 100) + padding;
        const yEnd = height - yBegin;
        const override = {
          slicing: {
            left: xBegin / width,
            right: xEnd / width,
            top: yBegin / height,
            bottom: yEnd / height
          },
          padding: {
            left: padding / width,
            right: padding / width,
            top: padding / height,
            bottom: padding / height
          },
          colorKind: "constant",
          foregroundConstant: foregroundColor,
          backgroundConstant: backgroundColor
        };
        numRects += 1;
        assets_default.add(blob, "background", "rectangle" + numRects + ".png", override);
      })();
    }
    function update2() {
      const scale = +local4.scale.value;
      const aspect = +local4.aspect.value;
      const round = +local4.round.value;
      const padding = +local4.padding.value;
      local4.scaleVal.textContent = scale;
      local4.aspectVal.textContent = aspect;
      local4.roundVal.textContent = round;
      local4.paddingVal.textContent = padding;
      const diag = scale;
      const w = diag / Math.sqrt(1 + aspect * aspect);
      const h = w * aspect;
      const canvas = generateRoundedRect(w, h, round, backgroundColor, padding);
      const out = local4.preview;
      out.innerHTML = "";
      out.appendChild(canvas);
      out.appendChild(/* @__PURE__ */ ui_default.quickh("div", { className: "fg-text", style: `color: ${foregroundColor}; font-size: ${scale / 4}px;` }, "Abc"));
      prevCanvas = canvas;
    }
    dom2.querySelectorAll("input").forEach((i) => i.addEventListener("input", update2));
    update2();
    return dom2;
  }
  var RectangleWindow = {
    name: "Generate rectangle",
    contents,
    persist: true
  };
  var GenerateRectangleWindow_default = RectangleWindow;

  // core/vendor/UZIP.js
  var UZIP = {};
  (function() {
    var B = {
      readUshort: function(buff, p) {
        return buff[p] | buff[p + 1] << 8;
      },
      writeUshort: function(buff, p, n) {
        buff[p] = n & 255;
        buff[p + 1] = n >> 8 & 255;
      },
      readUint: function(buff, p) {
        return buff[p + 3] * (256 * 256 * 256) + (buff[p + 2] << 16 | buff[p + 1] << 8 | buff[p]);
      },
      writeUint: function(buff, p, n) {
        buff[p] = n & 255;
        buff[p + 1] = n >> 8 & 255;
        buff[p + 2] = n >> 16 & 255;
        buff[p + 3] = n >> 24 & 255;
      },
      readASCII: function(buff, p, l) {
        var s = "";
        for (var i = 0; i < l; i++) s += String.fromCharCode(buff[p + i]);
        return s;
      },
      writeASCII: function(data, p, s) {
        for (var i = 0; i < s.length; i++) data[p + i] = s.charCodeAt(i);
      },
      pad: function(n) {
        return n.length < 2 ? "0" + n : n;
      },
      readIBM: function(buff, p, l) {
        var codes = [
          199,
          252,
          233,
          226,
          228,
          224,
          229,
          231,
          234,
          235,
          232,
          239,
          238,
          236,
          196,
          197,
          201,
          230,
          198,
          244,
          246,
          242,
          251,
          249,
          255,
          214,
          220,
          162,
          163,
          165,
          167,
          402,
          225,
          237,
          243,
          250,
          241,
          209,
          170,
          186,
          191,
          8976,
          172,
          189,
          188,
          161,
          171,
          187
        ];
        var out = "";
        for (var i = 0; i < l; i++) {
          var cc = buff[p + i];
          if (cc < 128) cc = cc;
          else if (cc < 176) cc = codes[cc - 128];
          else return null;
          out += String.fromCharCode(cc);
        }
        return out;
      },
      readUTF8: function(buff, p, l) {
        var s = "", ns;
        for (var i = 0; i < l; i++) s += "%" + B.pad(buff[p + i].toString(16));
        try {
          ns = decodeURIComponent(s);
        } catch (e) {
          return B.readASCII(buff, p, l);
        }
        return ns;
      },
      writeUTF8: function(buff, p, str) {
        var strl = str.length, i = 0;
        for (var ci = 0; ci < strl; ci++) {
          var code = str.charCodeAt(ci);
          if ((code & 4294967295 - (1 << 7) + 1) == 0) {
            buff[p + i] = code;
            i++;
          } else if ((code & 4294967295 - (1 << 11) + 1) == 0) {
            buff[p + i] = 192 | code >> 6;
            buff[p + i + 1] = 128 | code >> 0 & 63;
            i += 2;
          } else if ((code & 4294967295 - (1 << 16) + 1) == 0) {
            buff[p + i] = 224 | code >> 12;
            buff[p + i + 1] = 128 | code >> 6 & 63;
            buff[p + i + 2] = 128 | code >> 0 & 63;
            i += 3;
          } else if ((code & 4294967295 - (1 << 21) + 1) == 0) {
            buff[p + i] = 240 | code >> 18;
            buff[p + i + 1] = 128 | code >> 12 & 63;
            buff[p + i + 2] = 128 | code >> 6 & 63;
            buff[p + i + 3] = 128 | code >> 0 & 63;
            i += 4;
          } else throw "e";
        }
        return i;
      },
      sizeUTF8: function(str) {
        var strl = str.length, i = 0;
        for (var ci = 0; ci < strl; ci++) {
          var code = str.charCodeAt(ci);
          if ((code & 4294967295 - (1 << 7) + 1) == 0) {
            i++;
          } else if ((code & 4294967295 - (1 << 11) + 1) == 0) {
            i += 2;
          } else if ((code & 4294967295 - (1 << 16) + 1) == 0) {
            i += 3;
          } else if ((code & 4294967295 - (1 << 21) + 1) == 0) {
            i += 4;
          } else throw "e";
        }
        return i;
      }
    };
    var crc = {
      table: (function() {
        var tab = new Uint32Array(256);
        for (var n = 0; n < 256; n++) {
          var c = n;
          for (var k = 0; k < 8; k++) {
            if (c & 1) c = 3988292384 ^ c >>> 1;
            else c = c >>> 1;
          }
          tab[n] = c;
        }
        return tab;
      })(),
      update: function(c, buf, off, len) {
        for (var i = 0; i < len; i++) c = crc.table[(c ^ buf[off + i]) & 255] ^ c >>> 8;
        return c;
      },
      crc: function(b, o, l) {
        return crc.update(4294967295, b, o, l) ^ 4294967295;
      }
    };
    function adler(data, o, len) {
      var a = 1, b = 0;
      var off = o, end = o + len;
      while (off < end) {
        var eend = Math.min(off + 5552, end);
        while (off < eend) {
          a += data[off++];
          b += a;
        }
        a = a % 65521;
        b = b % 65521;
      }
      return b << 16 | a;
    }
    function parseTar(data) {
      var off = 0, out = {};
      while (off + 1024 < data.length) {
        var no = off;
        while (data[no] != 0) no++;
        var nam = B.readASCII(data, off, no - off);
        off += 100;
        off += 24;
        var sz = parseInt(B.readASCII(data, off, 12), 8);
        off += 12;
        var tm = parseInt(B.readASCII(data, off, 12), 8);
        off += 12;
        off += 8 + 1 + 100;
        off += 6 + 2 + 32 + 32 + 8 + 8 + 155 + 12;
        out[nam] = data.slice(off, off + sz);
        off += sz;
        var ex = off & 511;
        if (ex != 0) off += 512 - ex;
      }
      return out;
    }
    function parse2(buf, onlyNames) {
      var rUs = B.readUshort, rUi = B.readUint, o = 0, out = {};
      var data = new Uint8Array(buf);
      if (data.length > 257 + 6 && B.readASCII(data, 257, 6) == "ustar ") return parseTar(data);
      var eocd = data.length - 4;
      while (rUi(data, eocd) != 101010256) eocd--;
      var o = eocd;
      o += 4;
      o += 4;
      var cnu = rUs(data, o);
      o += 2;
      var cnt = rUs(data, o);
      o += 2;
      var csize = rUi(data, o);
      o += 4;
      var coffs = rUi(data, o);
      o += 4;
      o = coffs;
      for (var i = 0; i < cnu; i++) {
        var sign = rUi(data, o);
        o += 4;
        o += 4;
        o += 4;
        var time = _readTime(data, o);
        o += 4;
        var crc32 = rUi(data, o);
        o += 4;
        var csize = rUi(data, o);
        o += 4;
        var usize = rUi(data, o);
        o += 4;
        var nl = rUs(data, o), el = rUs(data, o + 2), cl = rUs(data, o + 4);
        o += 6;
        o += 8;
        var roff = rUi(data, o);
        o += 4;
        o += nl;
        var lo = 0;
        while (lo < el) {
          var id = rUs(data, o + lo);
          lo += 2;
          var sz = rUs(data, o + lo);
          lo += 2;
          if (id == 1) {
            if (usize == 4294967295) {
              usize = rUi(data, o + lo);
              lo += 8;
            }
            if (csize == 4294967295) {
              csize = rUi(data, o + lo);
              lo += 8;
            }
            if (roff == 4294967295) {
              roff = rUi(data, o + lo);
              lo += 8;
            }
          } else lo += sz;
        }
        o += el + cl;
        _readLocal(data, roff, out, csize, usize, onlyNames);
      }
      return out;
    }
    function _readTime(data, o) {
      var time = B.readUshort(data, o), date = B.readUshort(data, o + 2);
      var year = 1980 + (date >>> 9);
      var mont = date >>> 5 & 15;
      var day = date & 31;
      var hour = time >>> 11;
      var minu = time >>> 5 & 63;
      var seco = 2 * (time & 31);
      var stamp = new Date(year, mont, day, hour, minu, seco).getTime();
      return stamp;
    }
    function _writeTime(data, o, stamp) {
      var dt = new Date(stamp);
      var date = dt.getFullYear() - 1980 << 9 | dt.getMonth() + 1 << 5 | dt.getDate();
      var time = dt.getHours() << 11 | dt.getMinutes() << 5 | dt.getSeconds() >>> 1;
      B.writeUshort(data, o, time);
      B.writeUshort(data, o + 2, date);
    }
    function _readLocal(data, o, out, csize, usize, onlyNames) {
      var rUs = B.readUshort, rUi = B.readUint;
      var sign = rUi(data, o);
      o += 4;
      var ver = rUs(data, o);
      o += 2;
      var gpflg = rUs(data, o);
      o += 2;
      var cmpr = rUs(data, o);
      o += 2;
      var time = _readTime(data, o);
      o += 4;
      var crc32 = rUi(data, o);
      o += 4;
      o += 8;
      var nlen = rUs(data, o);
      o += 2;
      var elen = rUs(data, o);
      o += 2;
      var name = (gpflg & 2048) == 0 ? B.readIBM(data, o, nlen) : B.readUTF8(data, o, nlen);
      if (name == null) name = B.readUTF8(data, o, nlen);
      o += nlen;
      o += elen;
      if (onlyNames) {
        out[name] = { size: usize, csize };
        return;
      }
      var file = new Uint8Array(data.buffer, o);
      if (gpflg & 1) {
        out[name] = new Uint8Array(0);
        alert("ZIPs with a password are not supported.", 3e3);
      } else if (cmpr == 0) out[name] = new Uint8Array(file.buffer.slice(o, o + csize));
      else if (cmpr == 8) {
        var buf = new Uint8Array(usize);
        inflateRaw(file, buf);
        out[name] = buf;
      } else if (cmpr == 14 && window["LZMA"]) {
        var vsn = rUs(file, 0);
        var siz = rUs(file, 2);
        if (siz != 5) throw "unknown LZMA header";
        var prp = file[4];
        var dictSize = rUi(file, 5);
        var lc = prp % 9;
        prp = ~~(prp / 9);
        var lp = prp % 5;
        var pb = ~~(prp / 5);
        var time = Date.now();
        var buf = out[name] = new Uint8Array(usize);
        var dec = new window["LZMA"]["Decoder"]();
        dec["setProperties"]({ "dsz": dictSize, "lc": lc, "lp": lp, "pb": pb });
        dec["decodeBody"](new Uint8Array(data.buffer, o + 9), buf, usize);
      } else throw "unknown compression method: " + cmpr;
    }
    function UStream(buf) {
      this.buf = buf;
      this.off = 0;
    }
    UStream.prototype["readByte"] = function() {
      return this.buf[this.off++];
    };
    UStream.prototype["writeByte"] = function(b) {
      this.buf[this.off++] = b;
    };
    UStream.prototype["writeBytes"] = function(a, s) {
      a = new Uint8Array(a.buffer, a.byteOffset, Math.min(a.length, this.buf.length - this.off));
      this.buf.set(a, this.off);
      this.off += a.length;
    };
    function inflateRaw(file, buf) {
      return UZIP["F"]["inflate"](file, buf);
    }
    function inflate(file, buf) {
      var CMF = file[0], FLG = file[1];
      if (CMF == 31 && FLG == 139) {
        var CM = file[2], FLG = file[3];
        if (CM != 8) throw CM;
        var off = 4;
        off += 4;
        off += 2;
        if ((FLG & 4) != 0) throw "e";
        if ((FLG & 8) != 0) {
          while (file[off] != 0) off++;
          off++;
        }
        if ((FLG & 16) != 0) throw "e";
        if ((FLG & 2) != 0) throw "e";
        return inflateRaw(new Uint8Array(file.buffer, file.byteOffset + off, file.length - off - 8), buf);
      }
      var CM = CMF & 15, CINFO = CMF >>> 4;
      return inflateRaw(new Uint8Array(file.buffer, file.byteOffset + 2, file.length - 6), buf);
    }
    function deflate(data, opts) {
      if (opts == null) opts = { "level": 6 };
      var off = 0, buf = new Uint8Array(50 + Math.floor(data.length * 1.1));
      buf[off] = 120;
      buf[off + 1] = 156;
      off += 2;
      off = UZIP["F"]["deflateRaw"](data, buf, off, opts["level"]);
      var crc2 = adler(data, 0, data.length);
      buf[off + 0] = crc2 >>> 24 & 255;
      buf[off + 1] = crc2 >>> 16 & 255;
      buf[off + 2] = crc2 >>> 8 & 255;
      buf[off + 3] = crc2 >>> 0 & 255;
      return new Uint8Array(buf.buffer, 0, off + 4);
    }
    function deflateRaw(data, opts) {
      if (opts == null) opts = { "level": 6 };
      var buf = new Uint8Array(50 + Math.floor(data.length * 1.1));
      var off = UZIP["F"]["deflateRaw"](data, buf, off, opts["level"]);
      return new Uint8Array(buf.buffer, 0, off);
    }
    function encode(obj, noCmpr) {
      if (noCmpr == null) noCmpr = false;
      var tot = 0, wUi = B.writeUint, wUs = B.writeUshort;
      var zpd = {};
      for (var p in obj) {
        var cpr = !_noNeed(p) && !noCmpr, buf = obj[p], cr = crc.crc(buf, 0, buf.length);
        zpd[p] = { cpr, usize: buf.length, crc: cr, file: cpr ? deflateRaw(buf) : buf };
      }
      for (var p in zpd) tot += zpd[p].file.length + 30 + 46 + 2 * B.sizeUTF8(p);
      tot += 22;
      var data = new Uint8Array(tot), o = 0;
      var fof = [];
      for (var p in zpd) {
        var file = zpd[p];
        fof.push(o);
        o = _writeHeader(data, o, p, file, 0);
      }
      var i = 0, ioff = o;
      for (var p in zpd) {
        var file = zpd[p];
        fof.push(o);
        o = _writeHeader(data, o, p, file, 1, fof[i++]);
      }
      var csize = o - ioff;
      wUi(data, o, 101010256);
      o += 4;
      o += 4;
      wUs(data, o, i);
      o += 2;
      wUs(data, o, i);
      o += 2;
      wUi(data, o, csize);
      o += 4;
      wUi(data, o, ioff);
      o += 4;
      o += 2;
      return data.buffer;
    }
    function _noNeed(fn) {
      var ext = fn.split(".").pop().toLowerCase();
      return ["png", "jpg", "jpeg", "webp", "zip", "mp3", "mp4"].indexOf(ext) != -1;
    }
    function _writeHeader(data, o, p, obj, t, roff) {
      var wUi = B.writeUint, wUs = B.writeUshort;
      var file = obj.file;
      wUi(data, o, t == 0 ? 67324752 : 33639248);
      o += 4;
      if (t == 1) o += 2;
      wUs(data, o, 20);
      o += 2;
      wUs(data, o, 2048);
      o += 2;
      wUs(data, o, obj.cpr ? 8 : 0);
      o += 2;
      _writeTime(data, o, Date.now());
      o += 4;
      wUi(data, o, obj.crc);
      o += 4;
      wUi(data, o, file.length);
      o += 4;
      wUi(data, o, obj.usize);
      o += 4;
      wUs(data, o, B.sizeUTF8(p));
      o += 2;
      wUs(data, o, 0);
      o += 2;
      if (t == 1) {
        o += 2;
        o += 2;
        o += 6;
        wUi(data, o, roff);
        o += 4;
      }
      var nlen = B.writeUTF8(data, o, p);
      o += nlen;
      if (t == 0) {
        data.set(file, o);
        o += file.length;
      }
      return o;
    }
    UZIP["crc"] = crc;
    UZIP["adler"] = adler;
    UZIP["inflate"] = inflate;
    UZIP["inflateRaw"] = inflateRaw;
    UZIP["deflate"] = deflate;
    UZIP["deflateRaw"] = deflateRaw;
    UZIP["parse"] = parse2;
    UZIP["encode"] = encode;
  })();
  (function() {
    var U = (function() {
      var u16 = Uint16Array, u32 = Uint32Array;
      return {
        next_code: new u16(16),
        bl_count: new u16(16),
        ordr: [16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15],
        of0: [3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258, 999, 999, 999],
        exb: [0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0, 0, 0, 0],
        ldef: new u16(32),
        df0: [1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577, 65535, 65535],
        dxb: [0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13, 0, 0],
        ddef: new u32(32),
        flmap: new u16(512),
        fltree: [],
        fdmap: new u16(32),
        fdtree: [],
        lmap: new u16(32768),
        ltree: [],
        ttree: [],
        dmap: new u16(32768),
        dtree: [],
        imap: new u16(512),
        itree: [],
        //rev9 : new u16(  512)
        rev15: new u16(1 << 15),
        lhst: new u32(286),
        dhst: new u32(30),
        ihst: new u32(19),
        lits: new u32(15e3),
        strt: new u16(1 << 16),
        prev: new u16(1 << 15)
      };
    })();
    function makeCodes(tree, MAX_BITS) {
      var max_code = tree.length;
      var code, bits, n, i, len;
      var bl_count = U.bl_count;
      for (var i = 0; i <= MAX_BITS; i++) bl_count[i] = 0;
      for (i = 1; i < max_code; i += 2) bl_count[tree[i]]++;
      var next_code = U.next_code;
      code = 0;
      bl_count[0] = 0;
      for (bits = 1; bits <= MAX_BITS; bits++) {
        code = code + bl_count[bits - 1] << 1;
        next_code[bits] = code;
      }
      for (n = 0; n < max_code; n += 2) {
        len = tree[n + 1];
        if (len != 0) {
          tree[n] = next_code[len];
          next_code[len]++;
        }
      }
    }
    function codes2map(tree, MAX_BITS, map) {
      var max_code = tree.length;
      var r15 = U.rev15;
      for (var i = 0; i < max_code; i += 2) if (tree[i + 1] != 0) {
        var lit = i >> 1;
        var cl = tree[i + 1], val = lit << 4 | cl;
        var rest = MAX_BITS - cl, i0 = tree[i] << rest, i1 = i0 + (1 << rest);
        while (i0 != i1) {
          var p0 = r15[i0] >>> 15 - MAX_BITS;
          map[p0] = val;
          i0++;
        }
      }
    }
    function revCodes(tree, MAX_BITS) {
      var r15 = U.rev15, imb = 15 - MAX_BITS;
      for (var i = 0; i < tree.length; i += 2) {
        var i0 = tree[i] << MAX_BITS - tree[i + 1];
        tree[i] = r15[i0] >>> imb;
      }
    }
    function _putsE(dt, pos, val) {
      val = val << (pos & 7);
      var o = pos >>> 3;
      dt[o] |= val;
      dt[o + 1] |= val >>> 8;
    }
    function _putsF(dt, pos, val) {
      val = val << (pos & 7);
      var o = pos >>> 3;
      dt[o] |= val;
      dt[o + 1] |= val >>> 8;
      dt[o + 2] |= val >>> 16;
    }
    function _bitsE(dt, pos, length) {
      return (dt[pos >>> 3] | dt[(pos >>> 3) + 1] << 8) >>> (pos & 7) & (1 << length) - 1;
    }
    function _bitsF(dt, pos, length) {
      return (dt[pos >>> 3] | dt[(pos >>> 3) + 1] << 8 | dt[(pos >>> 3) + 2] << 16) >>> (pos & 7) & (1 << length) - 1;
    }
    function _get17(dt, pos) {
      return (dt[pos >>> 3] | dt[(pos >>> 3) + 1] << 8 | dt[(pos >>> 3) + 2] << 16) >>> (pos & 7);
    }
    function _get25(dt, pos) {
      return (dt[pos >>> 3] | dt[(pos >>> 3) + 1] << 8 | dt[(pos >>> 3) + 2] << 16 | dt[(pos >>> 3) + 3] << 24) >>> (pos & 7);
    }
    (function() {
      var len = 1 << 15;
      for (var i = 0; i < len; i++) {
        var x = i;
        x = (x & 2863311530) >>> 1 | (x & 1431655765) << 1;
        x = (x & 3435973836) >>> 2 | (x & 858993459) << 2;
        x = (x & 4042322160) >>> 4 | (x & 252645135) << 4;
        x = (x & 4278255360) >>> 8 | (x & 16711935) << 8;
        U.rev15[i] = (x >>> 16 | x << 16) >>> 17;
      }
      function pushV(tgt, n, sv) {
        while (n-- != 0) tgt.push(0, sv);
      }
      for (var i = 0; i < 32; i++) {
        U.ldef[i] = U.of0[i] << 3 | U.exb[i];
        U.ddef[i] = U.df0[i] << 4 | U.dxb[i];
      }
      pushV(U.fltree, 144, 8);
      pushV(U.fltree, 255 - 143, 9);
      pushV(U.fltree, 279 - 255, 7);
      pushV(U.fltree, 287 - 279, 8);
      makeCodes(U.fltree, 9);
      codes2map(U.fltree, 9, U.flmap);
      revCodes(U.fltree, 9);
      pushV(U.fdtree, 32, 5);
      makeCodes(U.fdtree, 5);
      codes2map(U.fdtree, 5, U.fdmap);
      revCodes(U.fdtree, 5);
      pushV(U.itree, 19, 0);
      pushV(U.ltree, 286, 0);
      pushV(U.dtree, 30, 0);
      pushV(U.ttree, 320, 0);
    })();
    function deflateRaw(data, out, opos, lvl) {
      var opts = [
        /*
         *			 ush good_length; /* reduce lazy search above this match length
         *			 ush max_lazy;    /* do not perform lazy search above this match length
         *			 ush nice_length; /* quit search above this match length
         */
        /*      good lazy nice chain */
        /* 0 */
        [0, 0, 0, 0, 0],
        /* store only */
        /* 1 */
        [4, 4, 8, 4, 0],
        /* max speed, no lazy matches */
        /* 2 */
        [4, 5, 16, 8, 0],
        /* 3 */
        [4, 6, 16, 16, 0],
        /* 4 */
        [4, 10, 16, 32, 0],
        /* lazy matches */
        /* 5 */
        [8, 16, 32, 32, 0],
        /* 6 */
        [8, 16, 128, 128, 0],
        /* 7 */
        [8, 32, 128, 256, 0],
        /* 8 */
        [32, 128, 258, 1024, 1],
        /* 9 */
        [32, 258, 258, 4096, 1]
      ];
      var opt = opts[lvl];
      var i = 0, pos = opos << 3, cvrd = 0, dlen = data.length;
      if (lvl == 0) {
        while (i < dlen) {
          var len = Math.min(65535, dlen - i);
          _putsE(out, pos, i + len == dlen ? 1 : 0);
          pos = _copyExact(data, i, len, out, pos + 8);
          i += len;
        }
        return pos >>> 3;
      }
      var lits = U.lits, strt = U.strt, prev = U.prev, li = 0, lc = 0, bs = 0, ebits = 0, c = 0, nc = 0;
      if (dlen > 2) {
        nc = _hash(data, 0);
        strt[nc] = 0;
      }
      var nmch = 0, nmci = 0;
      for (i = 0; i < dlen; i++) {
        c = nc;
        if (i + 1 < dlen - 2) {
          nc = _hash(data, i + 1);
          var ii = i + 1 & 32767;
          prev[ii] = strt[nc];
          strt[nc] = ii;
        }
        if (cvrd <= i) {
          if ((li > 14e3 || lc > 26697) && dlen - i > 100) {
            if (cvrd < i) {
              lits[li] = i - cvrd;
              li += 2;
              cvrd = i;
            }
            pos = _writeBlock(i == dlen - 1 || cvrd == dlen ? 1 : 0, lits, li, ebits, data, bs, i - bs, out, pos);
            li = lc = ebits = 0;
            bs = i;
          }
          var mch = 0;
          if (i < dlen - 2) mch = _bestMatch(data, i, prev, c, Math.min(opt[2], dlen - i), opt[3]);
          var len = mch >>> 16, dst = mch & 65535;
          if (mch != 0) {
            var len = mch >>> 16, dst = mch & 65535;
            var lgi = _goodIndex(len, U.of0);
            U.lhst[257 + lgi]++;
            var dgi = _goodIndex(dst, U.df0);
            U.dhst[dgi]++;
            ebits += U.exb[lgi] + U.dxb[dgi];
            lits[li] = len << 23 | i - cvrd;
            lits[li + 1] = dst << 16 | lgi << 8 | dgi;
            li += 2;
            cvrd = i + len;
          } else {
            U.lhst[data[i]]++;
          }
          lc++;
        }
      }
      if (bs != i || data.length == 0) {
        if (cvrd < i) {
          lits[li] = i - cvrd;
          li += 2;
          cvrd = i;
        }
        pos = _writeBlock(1, lits, li, ebits, data, bs, i - bs, out, pos);
        li = 0;
        lc = 0;
        li = lc = ebits = 0;
        bs = i;
      }
      while ((pos & 7) != 0) pos++;
      return pos >>> 3;
    }
    function _bestMatch(data, i, prev, c, nice, chain) {
      var ci = i & 32767, pi = prev[ci];
      var dif = ci - pi + (1 << 15) & 32767;
      if (pi == ci || c != _hash(data, i - dif)) return 0;
      var tl = 0, td = 0;
      var dlim = Math.min(32767, i);
      while (dif <= dlim && --chain != 0 && pi != ci) {
        if (tl == 0 || data[i + tl] == data[i + tl - dif]) {
          var cl = _howLong(data, i, dif);
          if (cl > tl) {
            tl = cl;
            td = dif;
            if (tl >= nice) break;
            if (dif + 2 < cl) cl = dif + 2;
            var maxd = 0;
            for (var j = 0; j < cl - 2; j++) {
              var ei = i - dif + j + (1 << 15) & 32767;
              var li = prev[ei];
              var curd = ei - li + (1 << 15) & 32767;
              if (curd > maxd) {
                maxd = curd;
                pi = ei;
              }
            }
          }
        }
        ci = pi;
        pi = prev[ci];
        dif += ci - pi + (1 << 15) & 32767;
      }
      return tl << 16 | td;
    }
    function _howLong(data, i, dif) {
      if (data[i] != data[i - dif] || data[i + 1] != data[i + 1 - dif] || data[i + 2] != data[i + 2 - dif]) return 0;
      var oi = i, l = Math.min(data.length, i + 258);
      i += 3;
      while (i < l && data[i] == data[i - dif]) i++;
      return i - oi;
    }
    function _hash(data, i) {
      return (data[i] << 8 | data[i + 1]) + (data[i + 2] << 4) & 65535;
    }
    function _writeBlock(BFINAL, lits, li, ebits, data, o0, l0, out, pos) {
      var T, ML, MD, MH, numl, numd, numh, lset, dset;
      U.lhst[256]++;
      T = getTrees();
      ML = T[0];
      MD = T[1];
      MH = T[2];
      numl = T[3];
      numd = T[4];
      numh = T[5];
      lset = T[6];
      dset = T[7];
      var cstSize = ((pos + 3 & 7) == 0 ? 0 : 8 - (pos + 3 & 7)) + 32 + (l0 << 3);
      var fxdSize = ebits + contSize(U.fltree, U.lhst) + contSize(U.fdtree, U.dhst);
      var dynSize = ebits + contSize(U.ltree, U.lhst) + contSize(U.dtree, U.dhst);
      dynSize += 14 + 3 * numh + contSize(U.itree, U.ihst) + (U.ihst[16] * 2 + U.ihst[17] * 3 + U.ihst[18] * 7);
      for (var j = 0; j < 286; j++) U.lhst[j] = 0;
      for (var j = 0; j < 30; j++) U.dhst[j] = 0;
      for (var j = 0; j < 19; j++) U.ihst[j] = 0;
      var BTYPE = cstSize < fxdSize && cstSize < dynSize ? 0 : fxdSize < dynSize ? 1 : 2;
      _putsF(out, pos, BFINAL);
      _putsF(out, pos + 1, BTYPE);
      pos += 3;
      var opos = pos;
      if (BTYPE == 0) {
        while ((pos & 7) != 0) pos++;
        pos = _copyExact(data, o0, l0, out, pos);
      } else {
        var ltree, dtree;
        if (BTYPE == 1) {
          ltree = U.fltree;
          dtree = U.fdtree;
        }
        if (BTYPE == 2) {
          makeCodes(U.ltree, ML);
          revCodes(U.ltree, ML);
          makeCodes(U.dtree, MD);
          revCodes(U.dtree, MD);
          makeCodes(U.itree, MH);
          revCodes(U.itree, MH);
          ltree = U.ltree;
          dtree = U.dtree;
          _putsE(out, pos, numl - 257);
          pos += 5;
          _putsE(out, pos, numd - 1);
          pos += 5;
          _putsE(out, pos, numh - 4);
          pos += 4;
          for (var i = 0; i < numh; i++) _putsE(out, pos + i * 3, U.itree[(U.ordr[i] << 1) + 1]);
          pos += 3 * numh;
          pos = _codeTiny(lset, U.itree, out, pos);
          pos = _codeTiny(dset, U.itree, out, pos);
        }
        var off = o0;
        for (var si = 0; si < li; si += 2) {
          var qb = lits[si], len = qb >>> 23, end = off + (qb & (1 << 23) - 1);
          while (off < end) pos = _writeLit(data[off++], ltree, out, pos);
          if (len != 0) {
            var qc = lits[si + 1], dst = qc >> 16, lgi = qc >> 8 & 255, dgi = qc & 255;
            pos = _writeLit(257 + lgi, ltree, out, pos);
            _putsE(out, pos, len - U.of0[lgi]);
            pos += U.exb[lgi];
            pos = _writeLit(dgi, dtree, out, pos);
            _putsF(out, pos, dst - U.df0[dgi]);
            pos += U.dxb[dgi];
            off += len;
          }
        }
        pos = _writeLit(256, ltree, out, pos);
      }
      return pos;
    }
    function _copyExact(data, off, len, out, pos) {
      var p8 = pos >>> 3;
      out[p8] = len;
      out[p8 + 1] = len >>> 8;
      out[p8 + 2] = 255 - out[p8];
      out[p8 + 3] = 255 - out[p8 + 1];
      p8 += 4;
      out.set(new Uint8Array(data.buffer, off, len), p8);
      return pos + (len + 4 << 3);
    }
    function getTrees() {
      var ML = _hufTree(U.lhst, U.ltree, 15);
      var MD = _hufTree(U.dhst, U.dtree, 15);
      var lset = [], numl = _lenCodes(U.ltree, lset);
      var dset = [], numd = _lenCodes(U.dtree, dset);
      for (var i = 0; i < lset.length; i += 2) U.ihst[lset[i]]++;
      for (var i = 0; i < dset.length; i += 2) U.ihst[dset[i]]++;
      var MH = _hufTree(U.ihst, U.itree, 7);
      var numh = 19;
      while (numh > 4 && U.itree[(U.ordr[numh - 1] << 1) + 1] == 0) numh--;
      return [ML, MD, MH, numl, numd, numh, lset, dset];
    }
    function getSecond(a) {
      var b = [];
      for (var i = 0; i < a.length; i += 2) b.push(a[i + 1]);
      return b;
    }
    function nonZero(a) {
      var b = "";
      for (var i = 0; i < a.length; i += 2) if (a[i + 1] != 0) b += (i >> 1) + ",";
      return b;
    }
    function contSize(tree, hst) {
      var s = 0;
      for (var i = 0; i < hst.length; i++) s += hst[i] * tree[(i << 1) + 1];
      return s;
    }
    function _codeTiny(set, tree, out, pos) {
      for (var i = 0; i < set.length; i += 2) {
        var l = set[i], rst = set[i + 1];
        pos = _writeLit(l, tree, out, pos);
        var rsl = l == 16 ? 2 : l == 17 ? 3 : 7;
        if (l > 15) {
          _putsE(out, pos, rst, rsl);
          pos += rsl;
        }
      }
      return pos;
    }
    function _lenCodes(tree, set) {
      var len = tree.length;
      while (len != 2 && tree[len - 1] == 0) len -= 2;
      for (var i = 0; i < len; i += 2) {
        var l = tree[i + 1], nxt = i + 3 < len ? tree[i + 3] : -1, nnxt = i + 5 < len ? tree[i + 5] : -1, prv = i == 0 ? -1 : tree[i - 1];
        if (l == 0 && nxt == l && nnxt == l) {
          var lz = i + 5;
          while (lz + 2 < len && tree[lz + 2] == l) lz += 2;
          var zc = Math.min(lz + 1 - i >>> 1, 138);
          if (zc < 11) set.push(17, zc - 3);
          else set.push(18, zc - 11);
          i += zc * 2 - 2;
        } else if (l == prv && nxt == l && nnxt == l) {
          var lz = i + 5;
          while (lz + 2 < len && tree[lz + 2] == l) lz += 2;
          var zc = Math.min(lz + 1 - i >>> 1, 6);
          set.push(16, zc - 3);
          i += zc * 2 - 2;
        } else set.push(l, 0);
      }
      return len >>> 1;
    }
    function _hufTree(hst, tree, MAXL) {
      var list = [], hl = hst.length, tl = tree.length, i = 0;
      for (i = 0; i < tl; i += 2) {
        tree[i] = 0;
        tree[i + 1] = 0;
      }
      for (i = 0; i < hl; i++) if (hst[i] != 0) list.push({ lit: i, f: hst[i] });
      var end = list.length, l2 = list.slice(0);
      if (end == 0) return 0;
      if (end == 1) {
        var lit = list[0].lit, l2 = lit == 0 ? 1 : 0;
        tree[(lit << 1) + 1] = 1;
        tree[(l2 << 1) + 1] = 1;
        return 1;
      }
      list.sort(function(a2, b2) {
        return a2.f - b2.f;
      });
      var a = list[0], b = list[1], i0 = 0, i1 = 1, i2 = 2;
      list[0] = { lit: -1, f: a.f + b.f, l: a, r: b, d: 0 };
      while (i1 != end - 1) {
        if (i0 != i1 && (i2 == end || list[i0].f < list[i2].f)) {
          a = list[i0++];
        } else {
          a = list[i2++];
        }
        if (i0 != i1 && (i2 == end || list[i0].f < list[i2].f)) {
          b = list[i0++];
        } else {
          b = list[i2++];
        }
        list[i1++] = { lit: -1, f: a.f + b.f, l: a, r: b };
      }
      var maxl = setDepth(list[i1 - 1], 0);
      if (maxl > MAXL) {
        restrictDepth(l2, MAXL, maxl);
        maxl = MAXL;
      }
      for (i = 0; i < end; i++) tree[(l2[i].lit << 1) + 1] = l2[i].d;
      return maxl;
    }
    function setDepth(t, d) {
      if (t.lit != -1) {
        t.d = d;
        return d;
      }
      return Math.max(setDepth(t.l, d + 1), setDepth(t.r, d + 1));
    }
    function restrictDepth(dps, MD, maxl) {
      var i = 0, bCost = 1 << maxl - MD, dbt = 0;
      dps.sort(function(a, b) {
        return b.d == a.d ? a.f - b.f : b.d - a.d;
      });
      for (i = 0; i < dps.length; i++) if (dps[i].d > MD) {
        var od = dps[i].d;
        dps[i].d = MD;
        dbt += bCost - (1 << maxl - od);
      } else break;
      dbt = dbt >>> maxl - MD;
      while (dbt > 0) {
        var od = dps[i].d;
        if (od < MD) {
          dps[i].d++;
          dbt -= 1 << MD - od - 1;
        } else i++;
      }
      for (; i >= 0; i--) if (dps[i].d == MD && dbt < 0) {
        dps[i].d--;
        dbt++;
      }
      if (dbt != 0) console.log("debt left");
    }
    function _goodIndex(v, arr) {
      var i = 0;
      if (arr[i | 16] <= v) i |= 16;
      if (arr[i | 8] <= v) i |= 8;
      if (arr[i | 4] <= v) i |= 4;
      if (arr[i | 2] <= v) i |= 2;
      if (arr[i | 1] <= v) i |= 1;
      return i;
    }
    function _writeLit(ch, ltree, out, pos) {
      _putsF(out, pos, ltree[ch << 1]);
      return pos + ltree[(ch << 1) + 1];
    }
    function inflate(data, buf) {
      var u8 = Uint8Array;
      if (data[0] == 3 && data[1] == 0) return buf ? buf : new u8(0);
      var noBuf = buf == null;
      if (noBuf) buf = new u8(data.length >>> 2 << 3);
      var BFINAL = 0, BTYPE = 0, HLIT = 0, HDIST = 0, HCLEN = 0, ML = 0, MD = 0;
      var off = 0, pos = 0;
      var lmap, dmap;
      while (BFINAL == 0) {
        BFINAL = _bitsF(data, pos, 1);
        BTYPE = _bitsF(data, pos + 1, 2);
        pos += 3;
        if (BTYPE == 0) {
          if ((pos & 7) != 0) pos += 8 - (pos & 7);
          var p8 = (pos >>> 3) + 4, len = data[p8 - 4] | data[p8 - 3] << 8;
          if (noBuf) buf = _check(buf, off + len);
          buf.set(new u8(data.buffer, data.byteOffset + p8, len), off);
          pos = p8 + len << 3;
          off += len;
          continue;
        }
        if (noBuf) buf = _check(buf, off + (1 << 17));
        if (BTYPE == 1) {
          lmap = U.flmap;
          dmap = U.fdmap;
          ML = (1 << 9) - 1;
          MD = (1 << 5) - 1;
        }
        if (BTYPE == 2) {
          HLIT = _bitsE(data, pos, 5) + 257;
          HDIST = _bitsE(data, pos + 5, 5) + 1;
          HCLEN = _bitsE(data, pos + 10, 4) + 4;
          pos += 14;
          var ppos = pos;
          for (var i = 0; i < 38; i += 2) {
            U.itree[i] = 0;
            U.itree[i + 1] = 0;
          }
          var tl = 1;
          for (var i = 0; i < HCLEN; i++) {
            var l = _bitsE(data, pos + i * 3, 3);
            U.itree[(U.ordr[i] << 1) + 1] = l;
            if (l > tl) tl = l;
          }
          pos += 3 * HCLEN;
          makeCodes(U.itree, tl);
          codes2map(U.itree, tl, U.imap);
          lmap = U.lmap;
          dmap = U.dmap;
          pos = _decodeTiny(U.imap, (1 << tl) - 1, HLIT + HDIST, data, pos, U.ttree);
          var mx0 = _copyOut(U.ttree, 0, HLIT, U.ltree);
          ML = (1 << mx0) - 1;
          var mx1 = _copyOut(U.ttree, HLIT, HDIST, U.dtree);
          MD = (1 << mx1) - 1;
          makeCodes(U.ltree, mx0);
          codes2map(U.ltree, mx0, lmap);
          makeCodes(U.dtree, mx1);
          codes2map(U.dtree, mx1, dmap);
        }
        while (true) {
          var code = lmap[_get17(data, pos) & ML];
          pos += code & 15;
          var lit = code >>> 4;
          if (lit >>> 8 == 0) {
            buf[off++] = lit;
          } else if (lit == 256) {
            break;
          } else {
            var end = off + lit - 254;
            if (lit > 264) {
              var ebs = U.ldef[lit - 257];
              end = off + (ebs >>> 3) + _bitsE(data, pos, ebs & 7);
              pos += ebs & 7;
            }
            var dcode = dmap[_get17(data, pos) & MD];
            pos += dcode & 15;
            var dlit = dcode >>> 4;
            var dbs = U.ddef[dlit], dst = (dbs >>> 4) + _bitsF(data, pos, dbs & 15);
            pos += dbs & 15;
            if (noBuf) buf = _check(buf, off + (1 << 17));
            while (off < end) {
              buf[off] = buf[off++ - dst];
              buf[off] = buf[off++ - dst];
              buf[off] = buf[off++ - dst];
              buf[off] = buf[off++ - dst];
            }
            off = end;
          }
        }
      }
      return buf.length == off ? buf : buf.slice(0, off);
    }
    function _check(buf, len) {
      var bl = buf.length;
      if (len <= bl) return buf;
      var nbuf = new Uint8Array(Math.max(bl << 1, len));
      nbuf.set(buf, 0);
      return nbuf;
    }
    function _decodeTiny(lmap, LL, len, data, pos, tree) {
      var i = 0;
      while (i < len) {
        var code = lmap[_get17(data, pos) & LL];
        pos += code & 15;
        var lit = code >>> 4;
        if (lit <= 15) {
          tree[i] = lit;
          i++;
        } else {
          var ll = 0, n = 0;
          if (lit == 16) {
            n = 3 + _bitsE(data, pos, 2);
            pos += 2;
            ll = tree[i - 1];
          } else if (lit == 17) {
            n = 3 + _bitsE(data, pos, 3);
            pos += 3;
          } else if (lit == 18) {
            n = 11 + _bitsE(data, pos, 7);
            pos += 7;
          }
          var ni = i + n;
          while (i < ni) {
            tree[i] = ll;
            i++;
          }
        }
      }
      return pos;
    }
    function _copyOut(src, off, len, tree) {
      var mx = 0, i = 0, tl = tree.length >>> 1;
      while (i < len) {
        var v = src[i + off];
        tree[i << 1] = 0;
        tree[(i << 1) + 1] = v;
        if (v > mx) mx = v;
        i++;
      }
      while (i < tl) {
        tree[i << 1] = 0;
        tree[(i << 1) + 1] = 0;
        i++;
      }
      return mx;
    }
    UZIP["F"] = { "inflate": inflate, "deflateRaw": deflateRaw };
  })();

  // src/windows/ExportWindow.jsx
  function formatBytes(bytes, decimals = 1) {
    if (bytes === 0) return "0 Bytes";
    const k = 1024;
    const sizes = ["Bytes", "KB", "MB", "GB", "TB"];
    const i = Math.floor(Math.log(bytes) / Math.log(k));
    return parseFloat((bytes / Math.pow(k, i)).toFixed(decimals)) + " " + sizes[i];
  }
  var HEADER = `
#  \u2584\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588                   \u2584\u2584\u2584\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2592\u2591      \u2584\u2584\u2584
# \u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2592\u2591      \u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2592\u2591   \u2584\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2584
# \u2591\u2592\u2592\u2592\u2592\u2592\u2588\u2588\u2588\u2588\u2588\u2592\u2592\u2592\u2592\u2592\u2588\u2588\u2588\u2592\u2591        \u2592\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2592\u2592\u2592\u2592\u2592\u2591  \u2584\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2584
#      \u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2591\u2591\u2592\u2592\u2592\u2591\u2588\u2588\u2588\u2591   \u2588\u2588\u2588\u2592\u2591\u2592\u2592\u2592\u2592\u2588\u2588\u2588\u2588\u2588\u2592\u2591\u2591\u2591\u2591  \u2588\u2588\u2588\u2588\u2588\u2588\u2580   \u2580\u2588\u2588\u2588\u2588\u2588\u2588\u2591
#     \u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2592\u2592\u2591 \u2591\u2591\u2591 \u2588\u2588\u2588\u2592\u2591  \u2588\u2588\u2588\u2592 \u2591\u2591\u2591\u2591\u2588\u2588\u2588\u2588\u2588\u2592\u2591    \u2588\u2588\u2588\u2588\u2588\u2588       \u2588\u2588\u2588\u2588\u2588\u2588\u2592
#    \u2584\u2588\u2588\u2588\u2592\u2592\u2592\u2592\u2592\u2591\u2591     \u2588\u2588\u2588\u2592\u2591  \u2588\u2588\u2588\u2592\u2591     \u2588\u2588\u2588\u2588\u2588\u2592\u2591    \u2591\u2588\u2588\u2588\u2588\u2588\u2588\u2584   \u2584\u2588\u2588\u2588\u2588\u2588\u2588\u2592\u2591
#    \u2588\u2588\u2588\u2592\u2591\u2591\u2591\u2591\u2591      \u2590\u2588\u2588\u2588\u2588\u2584\u2584\u2588\u2588\u2588\u2592\u2591      \u2591\u2588\u2588\u2588\u2588\u2588\u2592\u2591    \u2591\u2592\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2592\u2592\u2591
#    \u2588\u2588\u2592\u2591            \u2590\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2592\u2591        \u2591\u2592\u2588\u2588\u2592\u2591      \u2591\u2591\u2592\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2592\u2592\u2591
#    \u2591\u2592\u2591              \u2592\u2592\u2592\u2592\u2592\u2592\u2592\u2591          \u2591\u2592\u2592\u2591         \u2591\u2591\u2592\u2592\u2592\u2592\u2592\u2592\u2592\u2591\u2591\u2591
#     \u2591               \u2591\u2591\u2591\u2591\u2591\u2591\u2591            \u2591\u2591            \u2591\u2591\u2591\u2591\u2591\u2591\u2591
#          \u2584\u2588\u2588\u2588\u2588\u2588\u2588\u2584\u2591 \u2584\u2588\u2588\u2588\u2588\u2588\u2588\u2584\u2591 \u2584\u2588\u2588\u2588\u2588\u2588\u2588\u2584\u2591 \u2584\u2588\u2588\u2588\u2588\u2588\u2588\u2584\u2591 \u2584\u2588\u2588\u2588\u2588\u2588\u2588\u2584\u2591
#          \u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2592\u2591\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2592\u2591\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2592\u2591\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2592\u2591\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2592\u2591
#          \u2580\u2588\u2588\u2588\u2588\u2588\u2588\u2580\u2591 \u2580\u2588\u2588\u2588\u2588\u2588\u2588\u2580\u2591 \u2580\u2588\u2588\u2588\u2588\u2588\u2588\u2580\u2591 \u2580\u2588\u2588\u2588\u2588\u2588\u2588\u2580\u2591 \u2580\u2588\u2588\u2588\u2588\u2588\u2588\u2580\u2591
#           \u2591\u2592\u2592\u2592\u2592\u2592\u2591   \u2591\u2592\u2592\u2592\u2592\u2592\u2591   \u2591\u2592\u2592\u2592\u2592\u2592\u2591   \u2591\u2592\u2592\u2592\u2592\u2592\u2591   \u2591\u2592\u2592\u2592\u2592\u2592\u2591
#          \u2584\u2588\u2588\u2588\u2588\u2588\u2588\u2584\u2591 \u2584\u2588\u2588\u2588\u2588\u2588\u2588\u2584\u2591 \u2584\u2588\u2588\u2588\u2588\u2588\u2588\u2584\u2591 \u2584\u2588\u2588\u2588\u2588\u2588\u2588\u2584\u2591 \u2584\u2588\u2588\u2588\u2588\u2588\u2588\u2584\u2591
#          \u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2592\u2591\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2592\u2591\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2592\u2591\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2592\u2591\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2592\u2591
#          \u2580\u2588\u2588\u2588\u2588\u2588\u2588\u2580\u2591 \u2580\u2588\u2588\u2588\u2588\u2588\u2588\u2580\u2591 \u2580\u2588\u2588\u2588\u2588\u2588\u2588\u2580\u2591 \u2580\u2588\u2588\u2588\u2588\u2588\u2588\u2580\u2591 \u2580\u2588\u2588\u2588\u2588\u2588\u2588\u2580\u2591
#           \u2591\u2592\u2592\u2592\u2592\u2592\u2591   \u2591\u2592\u2592\u2592\u2592\u2592\u2591   \u2591\u2592\u2592\u2592\u2592\u2592\u2591   \u2591\u2592\u2592\u2592\u2592\u2592\u2591   \u2591\u2592\u2592\u2592\u2592\u2592\u2591
#            \u2591\u2591\u2591\u2591\u2591  \u2584\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2584\u2591 \u2591\u2591\u2591\u2591\u2591
#                   \u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2592\u2591
#                   \u2580\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2588\u2580\u2591
#                    \u2591\u2592\u2592\u2592\u2592\u2592\u2592\u2592\u2592\u2592\u2592\u2592\u2592\u2592\u2592\u2592\u2592\u2592\u2592\u2592\u2592\u2592\u2592\u2592\u2592\u2592\u2592\u2592\u2592\u2591
#                     \u2591\u2591\u2591\u2591\u2591\u2591\u2591\u2591\u2591\u2591\u2591\u2591\u2591\u2591\u2591\u2591\u2591\u2591\u2591\u2591\u2591\u2591\u2591\u2591\u2591\u2591\u2591\u2591
#
#                  FUTO Keyboard Theme Configuration
#                        Format version: 1.0
#
# Although there are comments to help you, please check our guide for
# more information. It can be found at:
#                      https://docs.keyboard.futo.tech/theme/advanced
#
# If blindly editing configuration files isn't your thing, there is a
# much easier way which is our theme editor web app. You can see live
# realtime previews of the keyboard with different sizes or languages
# as well as an easy editing interface. Try it out at:
#                             https://keyboard.futo.tech/theme-editor
#
# Have fun theming!
# -------------------------------------------------------------------
`.trim();
  var toSnake = (str) => str.replace(/[A-Z]/g, (letter) => `_${letter.toLowerCase()}`);
  function makeToml(theme, store) {
    let output = "";
    const add = (l) => {
      output = output.trimEnd() + "\n" + l;
    };
    const s = (v) => JSON.stringify(v);
    const asset = (v) => s(store[v].meta.name);
    const rn = (v) => Math.round(v * 1e3) / 1e3;
    const rect = (v) => `[${rn(v.left)}, ${rn(v.top)}, ${rn(v.right)}, ${rn(v.bottom)}]`;
    add(HEADER);
    add("\n" + `
name = ${s(theme.name)}
author = ${s(theme.author)}
id = ${s(theme.id)}
version = ${theme.version}
description = ${/*s(theme.description)*/
    '""'}
`.trim());
    add("\n[options]");
    Object.keys(theme.options).forEach((k) => {
      if (theme.options[k] !== void 0) {
        add(`${toSnake(k)} = ${s(theme.options[k])}`);
      }
    });
    add("\n" + `
# -------------------------------------------------------------------
# There are many colors here, so it'll likely be difficult for you to
# edit them by hand. We would recommend you to use a Material 3 color
# generator or our theme editor linked above. Color format: #RRGGBBAA
# If you change a color, remove its "# inherited" comment if present.
# -------------------------------------------------------------------

[colors]
	`.trim());
    const gapAt = {
      secondary: true,
      tertiary: true,
      background: true,
      surface: true,
      surfaceBright: true,
      error: true,
      outline: true,
      keyboardSurface: true
    };
    Object.keys(theme.colors).forEach((k) => {
      add(`${gapAt[k] ? "\n" : ""}${toSnake(k)} = ${s(theme.colors[k])} ${theme.internal.inheritedColors[k] ? "# inherited" : ""}`);
    });
    if (theme.assets.font) {
      add("\n[options.font]");
      add(`font = ${asset(theme.assets.font)}`);
    }
    if (theme.assets.background.image) {
      add("\n[options.background]");
      add(`image = ${asset(theme.assets.background.image)}`);
      add(`opacity = ${s(theme.assets.background.opacity)}`);
      add(`action_bar_opacity = ${s(theme.assets.background.actionBarOpacity)}`);
      add(`cropping = ${rect(store[theme.assets.background.image].data.cropping)}`);
    }
    if (theme.assets.key.length + theme.assets.icon.length > 0) {
      add("\n" + `
# -------------------------------------------------------------------
# Matchrules will apply a key border or icon to a group of keys based
# on the selector.  They are order-dependent, only the first matching
# rule will be applied.
# -------------------------------------------------------------------
`.trim());
    }
    theme.assets.key.forEach((v) => {
      add("\n[[matchrules.border]]");
      add(`selector = ${s(v.selector)}`);
      add(`asset = ${asset(v.asset)}`);
    });
    theme.assets.icon.forEach((v) => {
      add("\n[[matchrules.icon]]");
      add(`selector = ${s(v.selector)}`);
      add(`asset = ${asset(v.asset)}`);
    });
    if (Object.keys(store).filter((k) => store[k].meta.kind !== "other").length > 0) {
      add("\n" + `
# -------------------------------------------------------------------
# All image assets used above should have a corresponding config here
# -------------------------------------------------------------------
`.trim());
    }
    Object.keys(store).forEach((k) => {
      const asset2 = store[k];
      if (asset2.meta.kind === "background") {
        add(`
[[asset.border]]`);
        add(`name = ${s(asset2.meta.name)}`);
        add(`background_tint = ${s(asset2.data.colorKind === "constant" ? asset2.data.backgroundConstant : toSnake(asset2.data.backgroundToken))}`);
        add(`foreground_tint = ${s(asset2.data.colorKind === "constant" ? asset2.data.foregroundConstant : toSnake(asset2.data.foregroundToken))}`);
        add(`padding = ${rect(asset2.data.padding)}`);
        add(`slicing = ${rect(asset2.data.slicing)}`);
        add(`gap = ${rect(asset2.data.gap)}`);
        add(`target_density = ${s(asset2.data.targetDensity)}`);
      } else if (asset2.meta.kind === "icon") {
        add(`
[[asset.icon]]`);
        add(`name = ${s(asset2.meta.name)}`);
        add(`target_density = ${s(asset2.data.targetDensity)}`);
      }
    });
    return output;
  }
  function isValidPackageName(str) {
    const regex = /^[a-zA-Z][a-zA-Z0-9_-]*(\.[a-zA-Z][a-zA-Z0-9_-]*)+$/;
    return regex.test(str);
  }
  var isValidVer = (s) => /^\d+$/.test(s);
  function exportWindowContents() {
    let warnings = [];
    const usedAssetNames = [];
    const assets = {};
    const usedFilenames = {};
    for (let k of Object.keys(assets_default.store)) {
      const v = assets_default.store[k];
      if (v.meta.builtin) continue;
      if (v.meta.kind === "background" || v.meta.kind === "icon") {
        if (!v.runtime.img || v.meta.type !== "image") {
          warnings.push({
            message: `Asset ${v.meta.name} has no image. Skipping. There may be subsequent errors as a result of this.`
          });
          continue;
        }
        const maxDimension = Math.max(v.runtime.img.width, v.runtime.img.height) * (640 / v.data.targetDensity);
        if (maxDimension > 4096) {
          warnings.push({
            preview: v.runtime.preview,
            message: `Asset ${v.meta.name} has a too-large scaled dimension of ${maxDimension} pixels. Consider limiting the size and keeping target density at 640. Skipping. There may be subsequent errors as a result of this.`
          });
          continue;
        }
      }
      const name = v.meta.name.toLowerCase();
      if (v.meta.type === "image") {
        if (v.runtime.img) {
          const area = v.runtime.img.width * v.runtime.img.height;
          const limit = imageSizeLimits[v.meta.kind];
          if (area > limit * limit) {
            warnings.push({
              preview: v.runtime.preview,
              message: `Asset ${v.meta.name} is too big (size ${v.runtime.img.width} x ${v.runtime.img.height}, max area limit ${limit} x ${limit}). Skipping. There may be subsequent errors as a result of this.`
            });
            continue;
          }
        }
        if (!name.endsWith(".png") && !name.endsWith(".jpg") && !name.endsWith(".jpeg") && !name.endsWith(".webp")) {
          warnings.push({
            preview: v.runtime.preview,
            message: `Asset ${v.meta.name} should be a png, jpeg  or webp file, and end with .png, .jpeg or .webp. Skipping. There may be subsequent errors as a result of this.`
          });
          continue;
        }
      } else if (v.meta.type === "font") {
        if (!name.endsWith(".ttf") && !name.endsWith(".otf")) {
          warnings.push({
            preview: v.runtime.preview,
            message: `Asset ${v.meta.name} should be a ttf/otf file, and end with .ttf or .otf. Skipping. There may be subsequent errors as a result of this.`
          });
          continue;
        }
      }
      if (usedFilenames[name]) {
        warnings.push({
          preview: v.runtime.preview,
          message: `There are multiple assets named ${name}. Please ensure this is not the case! Skipping all but one. There may be subsequent errors as a result of this.`
        });
        continue;
      }
      usedFilenames[name] = true;
      assets[k] = v;
    }
    const clean = structuredClone(state_default.theme);
    const isAsset = (name, t, k) => assets[name] && assets[name].meta.type === t && assets[name].meta.kind === k;
    if (clean.assets.background.image) {
      if (isAsset(clean.assets.background.image, "image", "other")) {
        usedAssetNames.push(clean.assets.background.image);
      } else {
        warnings.push({
          preview: "missing.png",
          message: "Background asset does not exist, or is not a valid image, and will not be set."
        });
        clean.assets.background.image = void 0;
      }
    }
    if (clean.assets.font) {
      if (isAsset(clean.assets.font, "font", "other")) {
        usedAssetNames.push(clean.assets.font);
      } else {
        warnings.push({
          preview: "missing.png",
          message: "Font asset does not exist, or is not a valid font, and will not be set."
        });
        clean.assets.font = void 0;
      }
    }
    const layers = [];
    clean.assets.key = clean.assets.key.filter((v) => {
      if (!v.selector) {
        warnings.push({
          preview: assets[v.asset]?.runtime?.preview ?? "missing.png",
          message: `A background matchrule is blank, and will not be included.`
        });
        return false;
      }
      if (!v.asset) {
        warnings.push({
          preview: "missing.png",
          message: `Background matchrule [${v.selector}] has no asset, and will not be included.`
        });
        return false;
      }
      if (!isAsset(v.asset, "image", "background")) {
        warnings.push({
          preview: "missing.png",
          message: `Background matchrule [${v.selector}] asset does not exist or is not a valid image, and will not be included.`
        });
        return false;
      }
      try {
        const parsedSelector = parseQualifiers(v.selector, true);
        if (parsedSelector === void 0) throw new Error();
        let layer = parsedSelector.filter((v2) => v2.layer !== void 0)[0]?.layer ?? 0;
        layers.push(layer);
      } catch {
        warnings.push({
          preview: assets[v.asset]?.runtime?.preview ?? "missing.png",
          message: `The selector ${v.selector} is invalid and will not be included.`
        });
      }
      usedAssetNames.push(v.asset);
      return true;
    });
    const layerSet = new Set(layers);
    if (layerSet.size > 3) {
      warnings.push({
        style: "opacity:0",
        message: `There are more than 3 layers used in total (${layerSet.size} layers). Please reduce this number if possible. Using layers may make your theme more laggy.`,
        ignorableForExportError: true
      });
    } else if (layerSet.size > 1) {
      warnings.push({
        style: "opacity:0",
        message: `Using layers may make your theme more laggy, consider carefully whether to use them.`,
        ignorableForExportError: true
      });
    }
    clean.assets.icon = clean.assets.icon.filter((v) => {
      if (!v.selector) {
        warnings.push({
          preview: assets[v.asset]?.runtime?.preview ?? "missing.png",
          message: `An icon matchrule is blank, and will not be included.`
        });
        return false;
      }
      if (!v.asset) {
        warnings.push({
          preview: "missing.png",
          message: `Icon matchrule [${v.selector}] has no asset, and will not be included.`
        });
        return false;
      }
      if (!isAsset(v.asset, "image", "icon")) {
        warnings.push({
          preview: "missing.png",
          message: `Icon matchrule [${v.filter}] asset does not exist or is not a valid image, and will not be included.`
        });
        return false;
      }
      usedAssetNames.push(v.asset);
      return true;
    });
    const unusedKeys = Object.keys(assets).filter((v) => {
      const idx = usedAssetNames.indexOf(v);
      if (idx == -1) {
        warnings.push({
          preview: assets[v].runtime.preview,
          message: `Asset ${assets[v].meta.name} is unused and will not be included.`,
          ignorableForExportError: true
        });
        return true;
      } else {
        return false;
      }
    });
    unusedKeys.forEach((v) => delete assets[v]);
    Object.keys(colorPairs).forEach((bgName) => {
      const fgName = colorPairs[bgName];
      const bgColor = toHCT(clean.colors[bgName]);
      const fgColor = toHCT(clean.colors[fgName]);
      let fgColorC = fgColor;
      if (fgColorC.a != 1) {
        const bgColorRGB = HEXtoRGB(clean.colors[bgName]);
        const fgColorRGB = HEXtoRGB(clean.colors[fgName]);
        const fgR = fgColorRGB.r * fgColorRGB.a;
        const fgG = fgColorRGB.g * fgColorRGB.a;
        const fgB = fgColorRGB.b * fgColorRGB.a;
        const bgR = bgColorRGB.r * bgColorRGB.a;
        const bgG = bgColorRGB.g * bgColorRGB.a;
        const bgB = bgColorRGB.b * bgColorRGB.a;
        const outA = fgColorRGB.a + bgColorRGB.a * (1 - fgColorRGB.a);
        const newColor = {
          r: (fgR + bgR * (1 - fgColorRGB.a)) / outA,
          g: (fgG + bgG * (1 - fgColorRGB.a)) / outA,
          b: (fgB + bgB * (1 - fgColorRGB.a)) / outA,
          a: outA
        };
        fgColorC = toHCT(RGBtoHEX(newColor));
      }
      const toneDelta = Math.abs(bgColor.t - fgColorC.t);
      const renderPreview = (txt) => {
        const canvas = document.createElement("canvas");
        canvas.width = 64;
        canvas.height = 64;
        const ctx = canvas.getContext("2d");
        ctx.fillStyle = clean.colors[bgName];
        ctx.fillRect(0, 0, 64, 64);
        ctx.fillStyle = clean.colors[fgName];
        ctx.textAlign = "center";
        ctx.textBaseline = "middle";
        ctx.font = "24px sans-serif";
        ctx.fillText(txt, 32, 32);
        return canvas.toDataURL("image/png");
      };
      if (toneDelta < 25) {
        warnings.push({
          style: "background:var(--tg-checker);",
          preview: renderPreview(`\u0394${Math.floor(toneDelta)}`),
          message: `Insufficient contrast for color ${fgName} against background ${bgName}! (\u0394${Math.floor(toneDelta)}, recommended >\u039425)`
        });
      }
      if (fgColorC.a < 0.9) {
        warnings.push({
          style: "background:var(--tg-checker);",
          preview: renderPreview(`a=${Math.round(fgColorC.a * 10) / 10}`),
          message: `Colors ${fgName}+${bgName} are rather translucent! (${Math.round(bgColor.a * 10) / 10} to ${Math.round(fgColorC.a * 10) / 10}, recommended >0.9)`
        });
      }
    });
    const isMetadataError = () => {
      warnings = warnings.filter((v) => v.metadataError !== true);
      clean.name = state_default.theme.name;
      clean.version = state_default.theme.version;
      clean.author = state_default.theme.author;
      clean.id = state_default.theme.id;
      clean.description = state_default.theme.description;
      if (!isValidVer(clean.version)) {
        warnings.push({
          style: "opacity:0",
          message: `Make sure the version in metadata is an integer, for example 1, 2, 3...`,
          metadataError: true
        });
        return true;
      } else if (parseInt(clean.version) < -2147483648 || parseInt(clean.version) > 2147483647) {
        warnings.push({
          style: "opacity:0",
          message: `Make sure the version in metadata is within range of a 32-bit signed integer (between -2147483648 and 2147483647)`,
          metadataError: true
        });
        return true;
      }
      if (!isValidPackageName(clean.id)) {
        warnings.push({
          style: "opacity:0",
          message: `The ID "${clean.id}" in metadata is invalid. It should use rDNS notation. Example: "p.alex1234.MyTheme" or "com.mywebsite.MyTheme"`,
          metadataError: true
        });
        return true;
      }
      if (clean.name.startsWith("Untitled Theme")) {
        warnings.push({
          style: "opacity:0",
          message: `The name is still "Untitled Theme", please change it.`,
          metadataError: true
        });
        return true;
      }
      if (clean.author === "Anonymous") {
        warnings.push({
          style: "opacity:0",
          message: `The author is still "Anonymous", please change it.`,
          metadataError: true
        });
        return true;
      }
      if (clean.id.startsWith("com.example")) {
        warnings.push({
          style: "opacity:0",
          message: `The id starts with "com.example". Please try automatically picking a new one`,
          metadataError: true
        });
        return true;
      }
      return false;
    };
    let metadataError = isMetadataError();
    const renderWarnings = () => warnings.map(
      (v) => /* @__PURE__ */ ui_default.quickh("div", { className: "file" }, /* @__PURE__ */ ui_default.quickh("img", { src: v.preview, style: v.style ?? "" }), /* @__PURE__ */ ui_default.quickh("p", null, v.message))
    );
    const renderWarningsLabel = () => warnings.length > 0 ? "Please resolve these errors:" : "";
    const local5 = {};
    let pending = /* @__PURE__ */ new Set();
    let totalSize = 0;
    let forceExport = false;
    return ui_default.namespaced(local5, () => /* @__PURE__ */ ui_default.quickh("div", { style: "width: 400px; max-height: 700px; overflow: scroll; padding: 8px;" }, /* @__PURE__ */ ui_default.quickh("p", { id: "warningsLabel" }, renderWarningsLabel()), /* @__PURE__ */ ui_default.quickh("div", { id: "warnings", className: "" }, renderWarnings()), metadataError && /* @__PURE__ */ ui_default.quickh("div", { id: "metaPanel" }, buildMetadataPanel(false), /* @__PURE__ */ ui_default.quickh("div", { className: "action-buttons" }, /* @__PURE__ */ ui_default.quickh("button", { explicit: true, onclick: (_ev) => {
      ui_default.closeWindow(ExportWindow);
    } }, "Cancel"), /* @__PURE__ */ ui_default.quickh("button", { explicit: true, onclick: (_ev) => {
      metadataError = isMetadataError();
      console.log(warnings);
      local5.warningsLabel.innerText = renderWarningsLabel();
      local5.warnings.replaceChildren(...renderWarnings());
      if (!metadataError) {
        local5.requiresNoError.style.display = "inherit";
        local5.metaPanel.innerHTML = "<p>Metadata issues resolved.</p>";
      }
    } }, "Refresh"))), /* @__PURE__ */ ui_default.quickh("div", { id: "requiresNoError", style: metadataError ? "display: none" : "" }, /* @__PURE__ */ ui_default.quickh("p", null, Object.keys(assets).length, " asset files will be included ", /* @__PURE__ */ ui_default.quickh("span", { id: "totalText" })), /* @__PURE__ */ ui_default.quickh("div", { id: "fileBreakdown", className: "" }, Object.keys(assets).map((k) => {
      const asset = assets[k];
      return /* @__PURE__ */ ui_default.quickh("div", { className: "file" }, /* @__PURE__ */ ui_default.quickh("img", { src: asset.runtime.preview }), /* @__PURE__ */ ui_default.quickh("p", null, asset.meta.name), /* @__PURE__ */ ui_default.quickh("div", { style: "flex: 1" }), /* @__PURE__ */ ui_default.quickh("p", { oncreate: (el) => {
        const blobUrl = assets[k].runtime.url;
        pending.add(el);
        fetch(blobUrl).then((response) => response.blob()).then((blob) => {
          totalSize += blob.size;
          el.innerText = formatBytes(blob.size);
          el.parentElement.setAttribute("data-size", blob.size);
          pending.delete(el);
          if (pending.size === 0) {
            local5.totalText.innerText = `(total ${formatBytes(totalSize)} uncompressed)`;
            el.parentElement.parentElement.replaceChildren(...Array.from(el.parentElement.parentElement.children).sort((b, a) => {
              return (parseInt(a.getAttribute("data-size")) || 0) - (parseInt(b.getAttribute("data-size")) || 0);
            }));
          }
        });
      } }, "..."));
    })), /* @__PURE__ */ ui_default.quickh("div", { className: "action-buttons" }, /* @__PURE__ */ ui_default.quickh("button", { explicit: true, onclick: (_ev) => {
      ui_default.closeWindow(ExportWindow);
    } }, "Cancel"), /* @__PURE__ */ ui_default.quickh("button", { explicit: true, onclick: (_ev) => {
      const importantWarnings = warnings.filter((v) => v.ignorableForExportError !== true);
      if (metadataError) {
        alert("Please resolve the metadata errors before exporting!");
        return;
      } else if (importantWarnings.length > 0 && !forceExport) {
        alert("Please resolve the errors before exporting. Hit export again to force lossy export with errors");
        forceExport = true;
        return;
      }
      const obj = {};
      obj["theme.txt"] = new TextEncoder().encode(makeToml(clean, assets));
      let graph = getTokenProject();
      if (!graph) {
        graph = createRootTokenProject(clean.colors, "base");
        state_default.tokenProject = graph;
      }
      obj["theme-project.json"] = new TextEncoder().encode(encodeTokenProjectJson(graph));
      if (importantWarnings.length > 0) {
        obj["errors.txt"] = new TextEncoder().encode(importantWarnings.map((v) => v.message).join("\n"));
      }
      const promises = [];
      Object.keys(assets).forEach((k) => {
        const asset = assets[k];
        promises.push(fetch(asset.runtime.url).then((v) => v.arrayBuffer()).then((buffer) => {
          obj[asset.meta.name] = new Uint8Array(buffer);
          return true;
        }));
      });
      Promise.all(promises).then(() => {
        const zip = UZIP.encode(obj);
        const blob = new Blob([zip], { type: "application/zip" });
        const url = URL.createObjectURL(blob);
        const a = document.createElement("a");
        a.href = url;
        let zipName = clean.name.replace(/(?:^|\s|_|-)(\w)/g, (_, c) => c ? c.toUpperCase() : "");
        if (!zipName.includes("Theme") && !zipName.includes("theme")) {
          zipName = zipName + "Theme";
        }
        zipName = zipName + ".zip";
        a.download = zipName;
        document.body.appendChild(a);
        a.click();
        document.body.removeChild(a);
        URL.revokeObjectURL(url);
        ui_default.closeWindow(ExportWindow);
      });
    } }, "Export")))));
  }
  var ExportWindow = {
    name: "Export",
    contents: exportWindowContents
  };
  var ExportWindow_default = ExportWindow;

  // node_modules/smol-toml/dist/error.js
  function getLineColFromPtr(string, ptr) {
    let lines = string.slice(0, ptr).split(/\r?\n/);
    return [lines.length, lines.pop().length + 1];
  }
  function makeCodeBlock(string, line, column) {
    let lines = string.split(/\r?\n/);
    let codeblock = "";
    let numberLen = (Math.log10(line + 1) | 0) + 1;
    for (let i = line - 1; i <= line + 1; i++) {
      let l = lines[i - 1];
      if (!l)
        continue;
      codeblock += i.toString().padEnd(numberLen, " ");
      codeblock += ":  ";
      codeblock += l;
      codeblock += "\n";
      if (i === line) {
        codeblock += " ".repeat(numberLen + column + 2);
        codeblock += "^\n";
      }
    }
    return codeblock;
  }
  var TomlError = class _TomlError extends Error {
    line;
    column;
    codeblock;
    constructor(message, options) {
      const [line, column] = getLineColFromPtr(options.toml, options.ptr);
      const codeblock = makeCodeBlock(options.toml, line, column);
      super(`Invalid TOML document: ${message}

${codeblock}`, options);
      this.line = line;
      this.column = column;
      this.codeblock = codeblock;
    }
    /** @internal */
    static x(message, ctx, ptr) {
      throw new _TomlError(message, { toml: ctx.s, ptr: ptr ?? ctx.p });
    }
  };

  // node_modules/smol-toml/dist/primitive.js
  function parseString(ctx) {
    let startPtr = ctx.p;
    let c = ctx.s.charCodeAt(ctx.p++);
    let first = c;
    let isLiteral = c === 39;
    let isMultiline = c === ctx.s.charCodeAt(ctx.p) && c === ctx.s.charCodeAt(ctx.p + 1);
    if (isMultiline) {
      if ((c = ctx.s.charCodeAt(ctx.p += 2)) === 10)
        ctx.p++;
      else if (c === 13 && ctx.s.charCodeAt(ctx.p + 1) === 10)
        ctx.p += 2;
    }
    let parsed = "";
    let sliceStart = ctx.p;
    let state = 0;
    for (; ctx.p < ctx.s.length; ctx.p++) {
      c = ctx.s.charCodeAt(ctx.p);
      if (isMultiline && (c === 10 || c === 13 && ctx.s.charCodeAt(ctx.p + 1) === 10)) {
        state = state && 3;
      } else if (c < 32 && c !== 9 || c === 127) {
        TomlError.x("control characters are not allowed in strings", ctx);
      } else if ((!state || state === 3) && c === first && (!isMultiline || ctx.s.charCodeAt(ctx.p + 1) === first && ctx.s.charCodeAt(ctx.p + 2) === first)) {
        if (isMultiline) {
          if (ctx.s.charCodeAt(ctx.p + 3) === first)
            ctx.p++;
          if (ctx.s.charCodeAt(ctx.p + 3) === first)
            ctx.p++;
        }
        if (!state) {
          let s = ctx.s.slice(sliceStart, ctx.p);
          parsed = parsed ? parsed + s : s;
        }
        ctx.p += isMultiline ? 3 : 1;
        return parsed;
      } else if (!state) {
        if (!isLiteral && c === 92) {
          parsed += ctx.s.slice(sliceStart, sliceStart = ctx.p);
          state = 1;
        }
      } else if (state === 1) {
        if (c === 120 || c === 117 || c === 85) {
          let errPtr = ctx.p++ - 1;
          let value = 0;
          let len = c === 120 ? 2 : c === 117 ? 4 : 8;
          for (let j = 0; j < len; j++, ctx.p++) {
            let hex = ctx.s.charCodeAt(ctx.p);
            let digit = (
              /* 0-9 */
              hex >= 48 && hex <= 57 ? hex - 48 : (
                /* A-F */
                hex >= 65 && hex <= 70 ? hex - 65 + 10 : (
                  /* a-f */
                  hex >= 97 && hex <= 102 ? hex - 97 + 10 : -1
                )
              )
            );
            if (digit < 0)
              TomlError.x("invalid non-hex character in unicode escape", ctx);
            value = value << 4 | digit;
          }
          if (value < 0 || value > 1114111 || value >= 55296 && value <= 57343) {
            TomlError.x("invalid unicode escape", ctx, errPtr);
          }
          parsed += String.fromCodePoint(value);
          sliceStart = ctx.p--;
          state = 0;
        } else if (isMultiline && (c === 32 || c === 9)) {
          state = 2;
        } else {
          if (c === 98)
            parsed += "\b";
          else if (c === 116)
            parsed += "	";
          else if (c === 110)
            parsed += "\n";
          else if (c === 102)
            parsed += "\f";
          else if (c === 114)
            parsed += "\r";
          else if (c === 101)
            parsed += "\x1B";
          else if (c === 34)
            parsed += '"';
          else if (c === 92)
            parsed += "\\";
          else
            TomlError.x("unrecognised escape sequence", ctx);
          sliceStart = ctx.p + 1;
          state = 0;
        }
      } else if (c !== 32 && c !== 9) {
        if (state === 2)
          TomlError.x("invalid escape: only line-ending whitespace may be escaped", ctx, sliceStart);
        state = !isLiteral && c === 92 ? 1 : 0;
        sliceStart = ctx.p;
      }
    }
    TomlError.x("unfinished string", ctx, startPtr);
  }

  // node_modules/smol-toml/dist/date.js
  var DATE_TIME_RE = /^(\d{4}-\d{2}-\d{2})?[Tt ]?(?:(\d{2}):\d{2}(?::\d{2}(?:\.\d+)?)?)?(Z|z|[-+]\d{2}:\d{2})?$/i;
  var TomlDate = class _TomlDate extends Date {
    #hasDate = false;
    #hasTime = false;
    #offset = null;
    constructor(date, fasttype, unsafeDelim) {
      let hasDate = true;
      let hasTime = true;
      let offset = "Z";
      let c;
      if (typeof date === "string") {
        if (fasttype)
          prep: {
            if (fasttype < 3) {
              if (+date.slice(11, 13) > 23) {
                date = "";
                break prep;
              }
              if (fasttype === 2) {
                offset = null;
                date += "Z";
              } else if ((c = date.charCodeAt(date.length - 1)) !== 90 && c !== 122) {
                offset = date.slice(date.length - 6);
              }
              if (unsafeDelim)
                date = date.slice(0, 10) + "T" + date.slice(11);
            } else if (fasttype === 4) {
              date = +date.slice(0, 2) > 23 ? "" : `0000-01-01T${date}Z`;
            }
            hasDate = fasttype !== 4;
            hasTime = fasttype !== 3;
          }
        else {
          let match = date.match(DATE_TIME_RE);
          if (match) {
            if (!match[1]) {
              hasDate = false;
              date = `0000-01-01T${date}`;
            }
            hasTime = !!match[2];
            hasTime && date[10] === " " && (date = date.replace(" ", "T"));
            if (match[2] && +match[2] > 23) {
              date = "";
            } else {
              offset = match[3] || null;
              if (!offset && hasTime)
                date += "Z";
            }
          } else {
            date = "";
          }
        }
      }
      super(date);
      if (!isNaN(this.getTime())) {
        this.#hasDate = hasDate;
        this.#hasTime = hasTime;
        this.#offset = offset;
      }
    }
    isDateTime() {
      return this.#hasDate && this.#hasTime;
    }
    isLocal() {
      return !this.#hasDate || !this.#hasTime || !this.#offset;
    }
    isDate() {
      return this.#hasDate && !this.#hasTime;
    }
    isTime() {
      return this.#hasTime && !this.#hasDate;
    }
    isValid() {
      return this.#hasDate || this.#hasTime;
    }
    toISOString() {
      let iso = super.toISOString();
      if (this.isDate())
        return iso.slice(0, 10);
      if (this.isTime())
        return iso.slice(11, 23);
      if (this.#offset === null)
        return iso.slice(0, -1);
      if (this.#offset === "Z" || this.#offset === "z")
        return iso;
      let offset = +this.#offset.slice(1, 3) * 60 + +this.#offset.slice(4, 6);
      offset = this.#offset[0] === "-" ? offset : -offset;
      let offsetDate = new Date(this.getTime() - offset * 6e4);
      return offsetDate.toISOString().slice(0, -1) + this.#offset;
    }
    static wrapAsOffsetDateTime(jsDate, offset = "Z") {
      let date = new _TomlDate(jsDate);
      date.#offset = offset;
      return date;
    }
    static wrapAsLocalDateTime(jsDate) {
      let date = new _TomlDate(jsDate);
      date.#offset = null;
      return date;
    }
    static wrapAsLocalDate(jsDate) {
      let date = new _TomlDate(jsDate);
      date.#hasTime = false;
      date.#offset = null;
      return date;
    }
    static wrapAsLocalTime(jsDate) {
      let date = new _TomlDate(jsDate);
      date.#hasDate = false;
      date.#offset = null;
      return date;
    }
  };

  // node_modules/smol-toml/dist/extract.js
  function isDigit(char, base = 10) {
    return base === 16 ? char > 47 && char < 58 || char > 64 && char < 71 || char > 96 && char < 103 : char > 47 && char < 48 + base;
  }
  function isEndOfValue(char, delim) {
    return char === 32 || char === 9 || char === 10 || char === 13 || // Structure end or next value delimiter
    delim && (char === delim || char === 44) || // Comment
    char === 35;
  }
  function extractValue(ctx, end) {
    let errPtr = ctx.p;
    let c = ctx.s.charCodeAt(ctx.p);
    if (c === 91 || c === 123) {
      ctx.d-- || TomlError.x("document contains excessively nested structures. aborting.", ctx);
      let value = c === 91 ? parseArray(ctx) : parseInlineTable(ctx);
      ctx.d++;
      return value;
    }
    if (c === 34 || c === 39) {
      return parseString(ctx);
    }
    if (c === 116) {
      if (ctx.s.charCodeAt(++ctx.p) !== 114 || ctx.s.charCodeAt(++ctx.p) !== 117 || ctx.s.charCodeAt(++ctx.p) !== 101)
        TomlError.x("invalid value", ctx, errPtr);
      return ctx.p++, true;
    }
    if (c === 102) {
      if (ctx.s.charCodeAt(++ctx.p) !== 97 || ctx.s.charCodeAt(++ctx.p) !== 108 || ctx.s.charCodeAt(++ctx.p) !== 115 || ctx.s.charCodeAt(++ctx.p) !== 101)
        TomlError.x("invalid value", ctx, errPtr);
      return ctx.p++, false;
    }
    if (c === 43 || c === 45) {
      return parseNumber(ctx, ctx.p, ctx.s.charCodeAt(++ctx.p), 44 - c, end);
    }
    if (ctx.s.charCodeAt(ctx.p + 4) === 45 && ctx.s.charCodeAt(ctx.p + 7) === 45) {
      return parseDate(ctx, c, end);
    }
    if (ctx.s.charCodeAt(ctx.p + 2) === 58) {
      return parseTime(ctx, c, end);
    }
    return parseNumber(ctx, ctx.p, c, 0, end);
  }
  function parseNumber(ctx, startPtr, startChr, sign, endChr) {
    let c = startChr;
    let state = 0;
    let hasUnderscores = false;
    if (c === 105) {
      if (ctx.s.charCodeAt(++ctx.p) !== 110 || ctx.s.charCodeAt(++ctx.p) !== 102)
        TomlError.x("invalid value", ctx, startPtr);
      return ctx.p++, (sign || 1) / 0;
    }
    if (c === 110) {
      if (ctx.s.charCodeAt(++ctx.p) !== 97 || ctx.s.charCodeAt(++ctx.p) !== 110)
        TomlError.x("invalid value", ctx, startPtr);
      return ctx.p++, NaN;
    }
    if (c === 48) {
      if (++ctx.p >= ctx.s.length || isEndOfValue(c = ctx.s.charCodeAt(ctx.p), endChr))
        return ctx.bi === true ? 0n : 0;
      if (!sign) {
        if (c === 120)
          return parseIntegerBaseN(ctx, startPtr, 16, endChr);
        else if (c === 98)
          return parseIntegerBaseN(ctx, startPtr, 2, endChr);
        else if (c === 111)
          return parseIntegerBaseN(ctx, startPtr, 8, endChr);
      }
      if (c === 46)
        state = 2;
      else if (c === 101 || c === 69)
        state = 4;
      else
        TomlError.x("illegal leading zero", ctx, startPtr);
    } else if (!isDigit(c))
      TomlError.x("invalid value", ctx, startPtr);
    while (++ctx.p < ctx.s.length && (c = ctx.s.charCodeAt(ctx.p), !isEndOfValue(c, endChr))) {
      if (!state)
        state = 1;
      if (c === 95) {
        if (!(state & 1))
          TomlError.x("illegal underscore", ctx);
        state += 11;
        hasUnderscores = true;
      } else if (state === 1 && c === 46)
        state = 2;
      else if ((state === 1 || state === 3) && (c === 101 || c === 69))
        state = 4;
      else if (state === 4 && (c === 43 || c === 45)) {
      } else if (!isDigit(c))
        TomlError.x(`illegal character in numeric literal`, ctx);
      else if (state > 9)
        state -= 11;
      else if (!(state & 1))
        state++;
    }
    if (!state) {
      let val = (startChr - 48) * (sign || 1);
      return ctx.bi === true ? BigInt(val) : val;
    }
    if (!(state & 1))
      TomlError.x("unfinished numeric value", ctx, startPtr);
    let str = ctx.s.slice(startPtr, ctx.p);
    if (hasUnderscores)
      str = str.replaceAll("_", "");
    return state > 1 ? parseFloat(str) : parseInteger(ctx, str, 10, startPtr);
  }
  function parseIntegerBaseN(ctx, startPtr, base, endChr) {
    let c, underscore = 1;
    while (++ctx.p < ctx.s.length && (c = ctx.s.charCodeAt(ctx.p), !isEndOfValue(c, endChr))) {
      if (c === 95) {
        if (underscore & 1)
          TomlError.x("illegal underscore", ctx);
        underscore = 3;
      } else if (!isDigit(c, base))
        TomlError.x(`illegal character in numeric literal`, ctx);
      else if (underscore & 1)
        underscore--;
    }
    if (underscore & 1)
      TomlError.x("unfinished numeric value", ctx);
    let str = ctx.s.slice(startPtr + 2, ctx.p);
    if (underscore)
      str = str.replaceAll("_", "");
    return parseInteger(ctx, str, base, startPtr);
  }
  function parseInteger(ctx, str, base, startPtr) {
    if (ctx.bi !== true)
      int: {
        let val = parseInt(str, base);
        if (!Number.isSafeInteger(val)) {
          if (ctx.bi)
            break int;
          TomlError.x("integer value cannot be represented losslessly", ctx, startPtr);
        }
        return val;
      }
    return base === 10 ? BigInt(str) : BigInt((base === 2 ? "0b" : base === 8 ? "0o" : "0x") + str);
  }
  function parseDate(ctx, c, endChr) {
    let startPtr = ctx.p++, unsafeSeparator;
    if (!isDigit(c) || !isDigit(ctx.s.charCodeAt(ctx.p++)) || !isDigit(ctx.s.charCodeAt(ctx.p++)) || !isDigit(ctx.s.charCodeAt(ctx.p++))) {
      return parseNumber(ctx, ctx.p = startPtr, c, 0, endChr);
    }
    ctx.p += 5;
    if (!isDigit(ctx.s.charCodeAt(ctx.p++)))
      TomlError.x("invalid date-time: date part is malformed", ctx, startPtr);
    if (ctx.p >= ctx.s.length || ((c = ctx.s.charCodeAt(ctx.p)) !== 32 || (unsafeSeparator = true, !isDigit(ctx.s.charCodeAt(ctx.p + 1)))) && c !== 84 && c !== 116) {
      let t2 = ctx.s.slice(startPtr, ctx.p);
      return readDate(ctx, t2, 3, false, startPtr);
    }
    if (ctx.s.charCodeAt(ctx.p += 3) !== 58)
      TomlError.x("invalid date-time: time part is malformed", ctx, startPtr);
    if (ctx.s.charCodeAt(ctx.p += 3) === 58)
      ctx.p += 3;
    if (ctx.s.charCodeAt(ctx.p) === 46)
      while (isDigit(ctx.s.charCodeAt(++ctx.p)))
        ;
    if (c = ctx.s.charCodeAt(ctx.p)) {
      if (c === 90 || c === 122) {
        let t2 = ctx.s.slice(startPtr, ++ctx.p);
        return readDate(ctx, t2, 1, unsafeSeparator, startPtr, "[+00:00]");
      }
      if (c === 43 || c === 45) {
        let t2 = ctx.s.slice(startPtr, ctx.p += 6);
        return readDate(ctx, t2, 1, unsafeSeparator, startPtr, !ctx.ld && "[" + ctx.s.slice(ctx.p - 6, ctx.p) + "]");
      }
    }
    let t = ctx.s.slice(startPtr, ctx.p);
    return readDate(ctx, t, 2, unsafeSeparator, startPtr);
  }
  function parseTime(ctx, c, endChr) {
    let start = ctx.p;
    if (!isDigit(c) || !isDigit(ctx.s.charCodeAt(++ctx.p))) {
      return parseNumber(ctx, --ctx.p, c, 0, endChr);
    }
    if (ctx.s.charCodeAt(ctx.p += 4) === 58)
      ctx.p += 3;
    if (ctx.s.charCodeAt(ctx.p) === 46)
      while (isDigit(ctx.s.charCodeAt(++ctx.p)))
        ;
    let t = ctx.s.slice(start, ctx.p);
    return readDate(ctx, t, 4, false, start);
  }
  function readDate(ctx, str, type, unsafeDelim, errPtr, temporalSuffix) {
    if (ctx.ld) {
      let date = new TomlDate(str, type, unsafeDelim);
      if (!date.isValid())
        TomlError.x("invalid date", ctx, errPtr);
      return date;
    }
    try {
      if (temporalSuffix)
        str += temporalSuffix;
      switch (type) {
        case 1:
          return Temporal.ZonedDateTime.from(str);
        case 2:
          return Temporal.PlainDateTime.from(str);
        case 3:
          return Temporal.PlainDate.from(str);
        case 4:
          return Temporal.PlainTime.from(str);
      }
    } catch (e) {
      TomlError.x(e instanceof Error ? e.message : "" + e, ctx, errPtr);
    }
  }

  // node_modules/smol-toml/dist/util.js
  function skipComment(ctx) {
    for (; ctx.p < ctx.s.length; ctx.p++) {
      let c = ctx.s.charCodeAt(ctx.p);
      if (c === 10)
        break;
      if (c === 13 && ctx.s.charCodeAt(ctx.p + 1) === 10) {
        ctx.p++;
        break;
      }
      if (c < 32 && c !== 9 || c === 127) {
        TomlError.x("control characters are not allowed in comments", ctx);
      }
    }
  }
  function skipVoid(ctx, banNewLines, banComments) {
    let c;
    while (ctx.p < ctx.s.length) {
      while (ctx.p < ctx.s.length && ((c = ctx.s.charCodeAt(ctx.p)) === 32 || c === 9 || !banNewLines && (c === 10 || c === 13 && ctx.s.charCodeAt(ctx.p + 1) === 10)))
        ctx.p++;
      if (banComments || c !== 35)
        break;
      skipComment(ctx);
    }
  }

  // node_modules/smol-toml/dist/struct.js
  function parseKey(ctx, end = 61) {
    let startPtr;
    let state = 0;
    let parsed = [];
    let sliceStart;
    let c = ctx.s.charCodeAt(startPtr = ctx.p);
    do {
      if (c === end) {
        if (!state)
          TomlError.x("unexpected end of key", ctx);
        if (state === 1)
          parsed.push(ctx.s.slice(sliceStart, ctx.p));
        return ctx.p++, parsed;
      } else if (c === 46) {
        if (!state)
          TomlError.x("illegal empty bare key", ctx);
        if (state === 1)
          parsed.push(ctx.s.slice(sliceStart, ctx.p));
        state = 0;
      } else if (!state && (c === 34 || c === 39)) {
        if (c === ctx.s.charCodeAt(ctx.p + 1) && c === ctx.s.charCodeAt(ctx.p + 2))
          TomlError.x("illegal quoted key: multiline strings are not allowed", ctx);
        parsed.push(parseString(ctx));
        state = 2;
        ctx.p--;
      } else if (c === 32 || c === 9) {
        if (state === 1) {
          parsed.push(ctx.s.slice(sliceStart, ctx.p));
          state = 2;
        }
      } else if (state === 2 || c < 48 && c !== 45 || c > 57 && c < 65 || c > 90 && c < 97 && c !== 95 || c > 122) {
        TomlError.x("illegal character in key", ctx);
      } else if (!state) {
        state = 1;
        sliceStart = ctx.p;
      }
    } while (c = ctx.s.charCodeAt(++ctx.p));
    TomlError.x("incomplete key-value: cannot find end of key", ctx, startPtr);
  }
  function parseInlineTable(ctx) {
    let startPtr = ctx.p++;
    let res = /* @__PURE__ */ Object.create(null);
    let seen = /* @__PURE__ */ new Set();
    let c;
    while (ctx.p < ctx.s.length) {
      skipVoid(ctx);
      if ((c = ctx.s.charCodeAt(ctx.p)) === 125) {
        ctx.p++;
        return res;
      }
      let k;
      let t = res;
      let hasOwn = false;
      let errPtr = ctx.p;
      let key = parseKey(ctx);
      for (let i = 0; i < key.length; i++) {
        if (i)
          t = hasOwn ? t[k] : t[k] = /* @__PURE__ */ Object.create(null);
        k = key[i];
        if ((hasOwn = Object.hasOwn(t, k)) && (typeof t[k] !== "object" || seen.has(t[k]))) {
          TomlError.x("trying to redefine an already defined value", ctx, errPtr);
        }
        let unsafe = k === "__proto__";
        if (ctx.uk && (unsafe || k === "constructor")) {
          t = ctx.uk !== 1 && TomlError.x("document contains an unsafe property", ctx, errPtr);
          break;
        }
        if (!hasOwn && unsafe) {
          Object.defineProperty(t, k, { enumerable: true, configurable: true, writable: true });
        }
      }
      if (hasOwn) {
        TomlError.x("trying to redefine an already defined value", ctx, errPtr);
      }
      skipVoid(ctx, true, true);
      let value = extractValue(
        ctx,
        125
        /* } */
      );
      if (t && typeof (t[k] = value) === "object")
        seen.add(value);
      skipVoid(ctx);
      if ((c = ctx.s.charCodeAt(ctx.p++)) === 125) {
        return res;
      }
      if (c !== 44)
        TomlError.x("expected comma or end of structure", ctx, ctx.p - 1);
    }
    TomlError.x("unfinished table", ctx, startPtr);
  }
  function parseArray(ctx) {
    let startPtr = ctx.p++;
    let res = [];
    let c;
    while (ctx.p < ctx.s.length) {
      skipVoid(ctx);
      if ((c = ctx.s.charCodeAt(ctx.p)) === 93) {
        ctx.p++;
        return res;
      }
      res.push(extractValue(
        ctx,
        93
        /* ] */
      ));
      skipVoid(ctx);
      if ((c = ctx.s.charCodeAt(ctx.p++)) === 93) {
        return res;
      }
      if (c !== 44)
        TomlError.x("expected comma or end of structure", ctx, ctx.p - 1);
    }
    TomlError.x("unfinished array", ctx, startPtr);
  }

  // node_modules/smol-toml/dist/parse.js
  function peekTable(ctx, key, table, meta, type) {
    let t = table;
    let m = meta;
    let k;
    let hasOwn = false;
    let state;
    for (let i = 0; i < key.length; i++) {
      if (i) {
        t = hasOwn ? t[k] : t[k] = /* @__PURE__ */ Object.create(null);
        m = (state = m[k]).c;
        if (type === 0 && (state.t === 1 || state.t === 2)) {
          return null;
        }
        if (state.t === 2) {
          let l = t.length - 1;
          t = t[l];
          m = m[l].c;
        }
      }
      k = key[i];
      if ((hasOwn = Object.hasOwn(t, k)) && m[k]?.t === 0 && m[k]?.d) {
        return null;
      }
      if (!hasOwn) {
        let unsafe = k === "__proto__";
        if (ctx.uk && (unsafe || k === "constructor"))
          return false;
        if (unsafe) {
          Object.defineProperty(t, k, { enumerable: true, configurable: true, writable: true });
          Object.defineProperty(m, k, { enumerable: true, configurable: true, writable: true });
        }
        m[k] = {
          t: i < key.length - 1 && type === 2 ? 3 : type,
          d: false,
          i: 0,
          c: /* @__PURE__ */ Object.create(null)
        };
      }
    }
    state = m[k];
    if (state.t !== type && !(type === 1 && state.t === 3)) {
      return null;
    }
    if (type === 2) {
      if (!state.d) {
        state.d = true;
        t[k] = [];
      }
      t[k].push(t = /* @__PURE__ */ Object.create(null));
      state.c[state.i++] = state = { t: 1, d: false, i: 0, c: /* @__PURE__ */ Object.create(null) };
    }
    if (state.d) {
      return null;
    }
    state.d = true;
    if (type === 1) {
      t = hasOwn ? t[k] : t[k] = /* @__PURE__ */ Object.create(null);
    } else if (type === 0 && hasOwn) {
      return null;
    }
    return [k, t, state.c];
  }
  function validateTablePeek(ctx, peek, ptr) {
    if (peek === null || ctx.uk === 2)
      TomlError.x(peek === null ? "trying to redefine an already defined table or value" : "document contains an unsafe property", ctx, ptr);
  }
  function parse(toml, options = {}) {
    let ctx = {
      s: toml,
      p: 0,
      d: options.maxDepth ?? 1e3,
      bi: options.integersAsBigInt ?? false,
      ld: options.useLegacyDate ?? true,
      uk: options.unsafeKeyBehaviour === "throw" ? 2 : options.unsafeKeyBehaviour === "drop" ? 1 : 0
    };
    let res = /* @__PURE__ */ Object.create(null);
    let meta = /* @__PURE__ */ Object.create(null);
    let tmp;
    let skipping = false;
    let tbl = res;
    let m = meta;
    if (toml.charCodeAt(0) === 65279)
      ctx.p++;
    skipVoid(ctx);
    while (ctx.p < toml.length) {
      if (toml.charCodeAt(ctx.p) === 91) {
        let isTableArray = toml.charCodeAt(++ctx.p) === 91;
        tmp = ctx.p += +isTableArray;
        skipping = false;
        let k = parseKey(
          ctx,
          93
          /* ] */
        );
        if (isTableArray) {
          if (toml.charCodeAt(ctx.p) !== 93) {
            TomlError.x("expected end of table array declaration", ctx);
          }
          ctx.p++;
        }
        let p = peekTable(
          ctx,
          k,
          res,
          meta,
          isTableArray ? 2 : 1
          /* Type.EXPLICIT */
        );
        if (!p) {
          validateTablePeek(ctx, p, tmp);
          skipping = true;
        } else {
          m = p[2];
          tbl = p[1];
        }
      } else {
        tmp = ctx.p;
        let k = parseKey(ctx);
        let p = peekTable(
          ctx,
          k,
          tbl,
          m,
          0
          /* Type.DOTTED */
        );
        if (!p && !skipping)
          validateTablePeek(ctx, p, tmp);
        skipVoid(ctx, true, true);
        let v = extractValue(ctx, void 0);
        if (p && !skipping)
          p[1][p[0]] = v;
      }
      skipVoid(ctx, true);
      if (ctx.p < toml.length && (tmp = toml.charCodeAt(ctx.p)) !== 10 && (tmp !== 13 || toml.charCodeAt(ctx.p + 1) !== 10)) {
        TomlError.x("each key-value declaration must be followed by an end-of-line", ctx);
      }
      skipVoid(ctx);
    }
    return res;
  }

  // node_modules/smol-toml/dist/stringify.js
  var HAS_WELLFORMED = !!"".isWellFormed;

  // core/toml.ts
  function readTokenProjectFile(fdata) {
    const member = fdata[TOKEN_PROJECT_FILE_NAME] ?? fdata["theme-project.json"];
    if (!member) return null;
    const text = new TextDecoder("utf-8").decode(member);
    try {
      return JSON.parse(text);
    } catch (e) {
      throw new Error(`${TOKEN_PROJECT_FILE_NAME} is present but is not valid JSON: ${e.message}`);
    }
  }
  function importToml(file, allowErrors) {
    if (file === void 0) throw new Error("Undefined file!");
    const fdata = UZIP.parse(file);
    if (!allowErrors && fdata["errors.txt"]) {
      throw new Error("Theme export had errors and cannot be used. Please resolve the errors and re-export.");
    }
    const tokenProjectData = readTokenProjectFile(fdata);
    const tomlData = fdata["theme.txt"] ?? fdata["theme.toml"];
    if (!tomlData) {
      throw new Error("No theme data found");
    }
    const toml = new TextDecoder("utf-8").decode(tomlData);
    const versionMatch = toml.match(/Format version: (\d\.?\d?)/);
    const version = versionMatch ? versionMatch[1] : null;
    if (version === null) {
      throw new Error("File must have a comment like this:  # Format version: 1.0");
    }
    if (version !== "1.0") {
      throw new Error("Unsupported version " + version);
    }
    const data = parse(toml);
    const snakeToCamel = (str) => str.replace(/_([a-z])/g, (_, letter) => letter.toUpperCase());
    const newStore = {};
    const newTheme = structuredClone(DEFAULT_THEME);
    newTheme.name = data.name ?? "imported theme";
    newTheme.author = data.author ?? "unknown author";
    newTheme.id = data.id;
    newTheme.version = data.version ?? 1;
    newTheme.description = data.description ?? "unknown description";
    newTheme.options = {
      autoBorders: data.options.auto_borders ?? true,
      centerHints: data.options.center_hints ?? false,
      roundedness: data.options.roundedness ?? 1,
      scaleText: data.options.scale_text ?? 1,
      scaleHints: data.options.scale_hints ?? 1,
      weightText: data.options.weight_text ?? 400,
      weightHints: data.options.weight_hints ?? 500
    };
    const shouldInherit = new Set(Object.keys(newTheme.colors));
    for (const snake_name of Object.keys(data.colors)) {
      const camelName = snakeToCamel(snake_name);
      newTheme.colors[camelName] = data.colors[snake_name];
      shouldInherit.delete(camelName);
    }
    for (const line of toml.split("[colors]")[1].split("\n")) {
      if (!line.includes("# inherited")) continue;
      const snake_name = line.trim().split(" ")[0];
      if (!snake_name) continue;
      const camelName = snakeToCamel(snake_name);
      if (!Object.keys(newTheme.colors).includes(camelName)) continue;
      shouldInherit.add(camelName);
    }
    newTheme.internal = { inheritedColors: {} };
    for (const col of shouldInherit) {
      newTheme.internal.inheritedColors[col] = true;
    }
    const assignedAssetNames = {};
    const assetInfoFor = (name, kind) => {
      const asset = structuredClone(DefaultAssets[kind]);
      if (!data.asset) {
        console.error("data.asset is absent");
        return asset;
      }
      const list = data.asset[kind == "background" ? "border" : kind];
      if (!list) {
        console.error("data.asset[" + kind + "] is absent");
        return asset;
      }
      let found = false;
      for (const v of list) {
        if (v.name !== name) continue;
        found = true;
        if (kind === "background") {
          const a = asset;
          if (v.foreground_tint && v.background_tint) {
            if (v.foreground_tint.startsWith("#") || v.background_tint.startsWith("#")) {
              a.colorKind = "constant";
              a.backgroundConstant = v.background_tint;
              a.foregroundConstant = v.foreground_tint;
            } else {
              a.colorKind = "themed";
              a.backgroundToken = v.background_tint;
              a.foregroundToken = v.foreground_tint;
            }
          }
          if (v.padding && v.padding.length === 4) {
            a.padding = {
              left: v.padding[0],
              top: v.padding[1],
              right: v.padding[2],
              bottom: v.padding[3]
            };
          }
          if (v.slicing && v.slicing.length === 4) {
            a.slicing = {
              left: v.slicing[0],
              top: v.slicing[1],
              right: v.slicing[2],
              bottom: v.slicing[3]
            };
          }
          if (v.gap && v.gap.length === 4) {
            a.gap = {
              left: v.gap[0],
              top: v.gap[1],
              right: v.gap[2],
              bottom: v.gap[3]
            };
          }
          if (v.target_density) {
            a.targetDensity = v.target_density;
          }
        }
        if (kind === "icon") {
          const a = asset;
          if (v.target_density) {
            a.targetDensity = v.target_density;
          }
        }
        break;
      }
      if (!found) {
        console.error("asset config not found: " + name);
      }
      return asset;
    };
    const lookupAsset = (name, kind) => {
      if (assignedAssetNames[name] !== void 0) {
        return assignedAssetNames[name];
      } else {
        const assetname = genUniqueName(name);
        const assetbuffer = fdata[name];
        if (!assetbuffer) return void 0;
        const blob = new Blob([assetbuffer]);
        const assetinfo = assetInfoFor(name, kind);
        newStore[assetname] = [{ name, kind, type: getFileType(name), builtin: false }, assetinfo, blob];
        assignedAssetNames[name] = assetname;
        return assetname;
      }
    };
    for (const { selector, asset } of data.matchrules?.border ?? []) {
      const name = lookupAsset(asset, "background");
      if (!name) continue;
      newTheme.assets.key.push({
        selector,
        asset: name
      });
    }
    for (const { selector, asset } of data.matchrules?.icon ?? []) {
      const name = lookupAsset(asset, "icon");
      if (!name) continue;
      newTheme.assets.icon.push({
        selector,
        asset: name
      });
    }
    if (data.options?.font?.font) {
      newTheme.assets.font = lookupAsset(data.options?.font?.font, "other");
    }
    if (data.options?.background?.image) {
      const aname = lookupAsset(data.options?.background?.image, "other");
      if (aname) {
        newTheme.assets.background.image = aname;
        const cropping = data.options?.background?.cropping;
        if (cropping && cropping.length === 4) {
          newStore[aname][1].cropping = {
            left: cropping[0],
            top: cropping[1],
            right: cropping[2],
            bottom: cropping[3]
          };
        }
      }
      if (data.options?.background?.opacity !== void 0)
        newTheme.assets.background.opacity = data.options?.background?.opacity;
      if (data.options?.background?.action_bar_opacity !== void 0)
        newTheme.assets.background.actionBarOpacity = data.options?.background?.action_bar_opacity;
    }
    return { newTheme, newStore, tokenProjectData };
  }

  // src/systems/toml.ts
  function openTomlImportPicker() {
    if (state_default.isDirty()) {
      alert("Note: The current project will be replaced if you proceed. You may want to cancel then save it first.");
    }
    const input = document.createElement("input");
    input.type = "file";
    input.accept = ".zip,application/zip,application/x-zip,application/x-zip-compressed";
    input.onchange = (e) => {
      const file = e.target.files?.[0];
      if (file) {
        const reader = new FileReader();
        reader.onload = () => {
          try {
            const { newTheme, newStore, tokenProjectData } = importToml(reader.result, true);
            for (const v of Object.values(newStore)) {
              if (v[0].kind === "background") {
                const info = v[1];
                if (info.backgroundToken.startsWith("system_") || info.foregroundToken.startsWith("system_")) {
                  throw new Error("Themes with dynamic colors aren't supported for editing yet");
                }
              }
            }
            for (const v of Object.values(newTheme.colors)) {
              if (v.startsWith("system_")) {
                throw new Error("Themes with dynamic colors aren't supported for editing yet");
              }
            }
            let importedGraph = null;
            if (tokenProjectData !== null && tokenProjectData !== void 0) {
              try {
                importedGraph = normalizeTokenProject(tokenProjectData);
                assertValidTokenProject(importedGraph, COLOR_ROLE_KEYS);
                reconcileGraphWithFlatColors(importedGraph, newTheme.colors, COLOR_ROLE_KEYS);
              } catch (err) {
                if (err instanceof TokenProjectError) {
                  throw new Error("Import rejected: " + err.message);
                }
                throw err;
              }
            }
            state_default.newProject("load", () => {
              state_default.theme = newTheme;
              state_default.tokenProject = importedGraph;
              state_default.tokenResolution = null;
              for (const [k, v] of Object.entries(newStore)) {
                assets_default.loadSaved(k, v[0], v[1], v[2]);
              }
            });
            alert("Project imported: " + newTheme.name + (importedGraph ? " (theme inheritance graph)" : ""));
          } catch (e2) {
            alert("Import failed. " + e2);
          }
        };
        reader.readAsArrayBuffer(file);
      }
    };
    input.click();
  }

  // src/ui.js
  var loaded = () => state_default.isProjectLoaded;
  var menu = [
    { name: "&File", items: [
      { name: "&New / open project...", action: () => Ui.showWindow(NewProjectWindow_default) },
      { name: "&Save", shortcut: "Ctrl+S", enabled: loaded, action: state_default.saveProject },
      { name: "&Import theme...", enabled: () => true, action: () => {
        openTomlImportPicker();
      } },
      { name: "&Export theme...", shortcut: "Ctrl+E", enabled: loaded, action: () => Ui.showWindow(ExportWindow_default) },
      { name: "&Publish", enabled: loaded, action: () => {
        alert("Export the theme, and then submit it here...");
        open("https://keyboard-themes.futo.tech/themes/new");
      } }
    ] },
    // should move these to State
    { name: "&Edit", items: [
      { name: "&Undo", shortcut: "Ctrl+Z", enabled: state_default.canUndo, action: state_default.undo },
      { name: "&Redo", shortcut: "Ctrl+Y", enabled: state_default.canRedo, action: state_default.redo },
      { name: "&Copy render", enabled: loaded, action: workcanvas_default.copy }
      //{ name: "&Paste", shortcut: "Ctrl+V", enabled: State.canPaste, action: State.paste },
    ] },
    // should move these to WorkCanvas
    { name: "&View", items: [
      { name: "&Reset to Center", shortcut: "Alt+R", enabled: loaded, action: workcanvas_default.resetZoom },
      { name: "Toggle Pixel &Grid", shortcut: "Alt+G", enabled: loaded, action: workcanvas_default.toggleGrid },
      { name: "Zoom &In", shortcut: "Ctrl+=", enabled: loaded, action: () => workcanvas_default.increaseZoom(-1) },
      { name: "Zoom &Out", shortcut: "Ctrl+-", enabled: loaded, action: () => workcanvas_default.increaseZoom(1) }
    ] },
    // should move these to Assets(State?)
    { name: "&Insert", items: [
      { name: "&Import from Filesystem...", shortcut: "Ctrl+I", enabled: loaded, action: assets_default2.openFilePicker },
      { name: "Generate &Rectangle...", action: () => Ui.showWindow(GenerateRectangleWindow_default) },
      { name: "Insert Google &Font...", action: () => Ui.showWindow(GoogleFontPickerWindow_default) }
    ] },
    // should add {name: "Tools", from ./panels/tools
    { name: "&Help", items: [
      { name: "&About", action: () => Ui.showWindow(AboutWindow_default) }
    ] }
  ];
  function getIdFromMenu(name) {
    let words = name.split(" ").filter((v) => v.includes("&"));
    if (words.length == 0) return void 0;
    return words[0].replace("&", "").toLowerCase();
  }
  function initUi() {
    menu.forEach((v) => {
      const prefix = getIdFromMenu(v.name);
      v.items.forEach((v2) => {
        const id = getIdFromMenu(v2.name);
        Ui.menusById[`${prefix}.${id}`] = v2;
      });
    });
    Ui.coreElement = document.getElementById("__core");
    Ui.coreElement.appendChild(buildMenuBar(menu));
    Ui.coreElement.appendChild(quickh("div", { "id": "windowRoot" }));
    Ui.coreElement.appendChild(main_default.build());
  }
  function tooltipFor(id) {
    const menu2 = Ui.menusById[id];
    if (menu2 === void 0) return "";
    return `${menu2["name"]} (${menu2["shortcut"]})`;
  }
  var Ui = {
    init: initUi,
    id: {},
    quickh,
    query: (q) => Array.from(document.querySelectorAll(q)),
    showWindow: WindowWrapper_default.spawn,
    closeWindow: WindowWrapper_default.close,
    iconEl: (i, style) => quickh("i", { "className": `fa-${style ?? "solid"} fa-${i}` }),
    namespaced,
    menusById: {},
    tooltipFor
  };
  var ui_default = Ui;
  globalThis.Ui = Ui;

  // src/main.js
  function main() {
    state_default.init();
    ui_default.init();
  }
  window.addEventListener("DOMContentLoaded", main);
})();
/*! Bundled license information:

@material/material-color-utilities/utils/math_utils.js:
@material/material-color-utilities/utils/color_utils.js:
@material/material-color-utilities/hct/viewing_conditions.js:
@material/material-color-utilities/hct/cam16.js:
@material/material-color-utilities/hct/hct_solver.js:
@material/material-color-utilities/hct/hct.js:
@material/material-color-utilities/blend/blend.js:
@material/material-color-utilities/palettes/tonal_palette.js:
@material/material-color-utilities/palettes/core_palette.js:
@material/material-color-utilities/quantize/lab_point_provider.js:
@material/material-color-utilities/quantize/quantizer_wsmeans.js:
@material/material-color-utilities/quantize/quantizer_map.js:
@material/material-color-utilities/quantize/quantizer_wu.js:
@material/material-color-utilities/quantize/quantizer_celebi.js:
@material/material-color-utilities/scheme/scheme.js:
@material/material-color-utilities/scheme/scheme_android.js:
@material/material-color-utilities/score/score.js:
@material/material-color-utilities/utils/string_utils.js:
@material/material-color-utilities/utils/image_utils.js:
@material/material-color-utilities/utils/theme_utils.js:
@material/material-color-utilities/index.js:
  (**
   * @license
   * Copyright 2021 Google LLC
   *
   * Licensed under the Apache License, Version 2.0 (the "License");
   * you may not use this file except in compliance with the License.
   * You may obtain a copy of the License at
   *
   *      http://www.apache.org/licenses/LICENSE-2.0
   *
   * Unless required by applicable law or agreed to in writing, software
   * distributed under the License is distributed on an "AS IS" BASIS,
   * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
   * See the License for the specific language governing permissions and
   * limitations under the License.
   *)

@material/material-color-utilities/contrast/contrast.js:
@material/material-color-utilities/dynamiccolor/dynamic_color.js:
@material/material-color-utilities/dynamiccolor/variant.js:
@material/material-color-utilities/dynamiccolor/material_dynamic_colors.js:
@material/material-color-utilities/dynamiccolor/dynamic_scheme.js:
@material/material-color-utilities/scheme/scheme_expressive.js:
@material/material-color-utilities/scheme/scheme_fruit_salad.js:
@material/material-color-utilities/scheme/scheme_monochrome.js:
@material/material-color-utilities/scheme/scheme_neutral.js:
@material/material-color-utilities/scheme/scheme_rainbow.js:
@material/material-color-utilities/scheme/scheme_tonal_spot.js:
@material/material-color-utilities/scheme/scheme_vibrant.js:
  (**
   * @license
   * Copyright 2022 Google LLC
   *
   * Licensed under the Apache License, Version 2.0 (the "License");
   * you may not use this file except in compliance with the License.
   * You may obtain a copy of the License at
   *
   *      http://www.apache.org/licenses/LICENSE-2.0
   *
   * Unless required by applicable law or agreed to in writing, software
   * distributed under the License is distributed on an "AS IS" BASIS,
   * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
   * See the License for the specific language governing permissions and
   * limitations under the License.
   *)

@material/material-color-utilities/dislike/dislike_analyzer.js:
@material/material-color-utilities/temperature/temperature_cache.js:
@material/material-color-utilities/dynamiccolor/contrast_curve.js:
@material/material-color-utilities/dynamiccolor/tone_delta_pair.js:
@material/material-color-utilities/scheme/scheme_content.js:
@material/material-color-utilities/scheme/scheme_fidelity.js:
  (**
   * @license
   * Copyright 2023 Google LLC
   *
   * Licensed under the Apache License, Version 2.0 (the "License");
   * you may not use this file except in compliance with the License.
   * You may obtain a copy of the License at
   *
   *      http://www.apache.org/licenses/LICENSE-2.0
   *
   * Unless required by applicable law or agreed to in writing, software
   * distributed under the License is distributed on an "AS IS" BASIS,
   * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
   * See the License for the specific language governing permissions and
   * limitations under the License.
   *)

@material/material-color-utilities/dynamiccolor/color_spec_2021.js:
@material/material-color-utilities/dynamiccolor/color_spec_2025.js:
  (**
   * @license
   * Copyright 2025 Google LLC
   *
   * Licensed under the Apache License, Version 2.0 (the "License");
   * you may not use this file except in compliance with the License.
   * You may obtain a copy of the License at
   *
   *      http://www.apache.org/licenses/LICENSE-2.0
   *
   * Unless required by applicable law or agreed to in writing, software
   * distributed under the License is distributed on an "AS IS" BASIS,
   * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
   * See the License for the specific language governing permissions and
   * limitations under the License.
   *)

smol-toml/dist/error.js:
smol-toml/dist/primitive.js:
smol-toml/dist/date.js:
smol-toml/dist/extract.js:
smol-toml/dist/util.js:
smol-toml/dist/struct.js:
smol-toml/dist/parse.js:
smol-toml/dist/stringify.js:
smol-toml/dist/index.js:
  (*!
   * Copyright (c) Squirrel Chat et al., All rights reserved.
   * SPDX-License-Identifier: BSD-3-Clause
   *
   * Redistribution and use in source and binary forms, with or without
   * modification, are permitted provided that the following conditions are met:
   *
   * 1. Redistributions of source code must retain the above copyright notice, this
   *    list of conditions and the following disclaimer.
   * 2. Redistributions in binary form must reproduce the above copyright notice,
   *    this list of conditions and the following disclaimer in the
   *    documentation and/or other materials provided with the distribution.
   * 3. Neither the name of the copyright holder nor the names of its contributors
   *    may be used to endorse or promote products derived from this software without
   *    specific prior written permission.
   *
   * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
   * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
   * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
   * DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
   * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
   * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
   * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
   * CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
   * OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
   * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
   *)
*/
