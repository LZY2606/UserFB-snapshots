Use Node.js 22.15 or newer. Run `node task_support/baseline.mjs` for the offline DOM production baseline. All imported runtime dependencies are bundled. The baseline checks model and event behavior; Happy DOM does not provide browser layout.

`run.mjs <module> <marker>` executes a run(check) module in local Chrome/Chromium; set CHROME_BIN if necessary. check(condition,message) throws on a false condition. Target modules must perform at least ten checks. DOM_HOST_ONLY=1 explicitly selects the offline model host instead; it does not verify browser layout or native gestures.

The offline DOM host omits its optional HTTPS certificate capability and throws if used. It uses no external HTTP/HTTPS services. Application code is unchanged.
