Run from the restored source root with Node.js 24+ and Chromium or Google Chrome installed. On macOS the default is Google Chrome.app; on Linux it is chromium. CHROME_BIN overrides the executable.

Normal-source baseline: node task_support/browser.mjs task_support/baseline.browser.js

The runner serves the original modules over localhost and reads results from a real headless browser. A test module exports async run(check). Each check must pass and at least one check must execute. Import failures, exceptions, zero checks and missing results fail.

Feature entry requested by the user: node task_support/browser.mjs test/undo-close.browser.js. That module is to be added by the implementer. No feature implementation is included here.
