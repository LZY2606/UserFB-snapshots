This export uses the unmodified ContentTools browser distribution. LICENSE covers that code; README.upstream.md is its original documentation. build/content-tools.js contains the executable, unminified production modules; the old Grunt/Sass build is not required.

Node 22 or later is sufficient. Extract the offline DOM dependency with `tar -xzf task_support/vendor.tgz`. Each dependency retains its npm package metadata and license; dependency-lock.json pins versions and integrity. No npm install is required.

Run `node task_support/run.mjs baseline` for the existing HTMLString, Enter split and History paths. The requested replacement API is absent. Run `node task_support/run.mjs target` after adding the named checks. These commands run the actual production editor in happy-dom; they do not verify Chromium rendering. The check context includes assert, window, document, editor, ContentTools, ContentEdit, ContentSelect and HTMLString. Each target group must execute at least three assertions.

To edit manually, serve this directory using a static HTTP server and open examples/document.html. It initially exposes the upstream editor; add the requested panel there. No account or remote service is used.
