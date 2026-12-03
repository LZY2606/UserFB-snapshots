Use Go 1.21 or newer. All runtime modules are present under third_party; no download step is needed. The runner disables the module proxy and checksum service and uses a separate module/build cache. Set TASK_CACHE_DIR to reuse only build results when desired.

bash task_support/run.sh baseline runs the original handler tests and a production HTTP check. The added check sends JSON, URL-encoded and GET requests through Handler, checks explicit context and callback behavior, and records the current disabled-mode multipart behavior. It does not implement or establish multipart upload support.

bash task_support/run.sh target requires upload_contract_test.go and cmd/upload-demo. Put TestUploadAssociation, TestUploadLifetime and TestUploadHTTP in package handler_test (or handler), importing github.com/graphql-go/handler/task_support/taskcheck. Each top-level group must call taskcheck.Run(t, func(c *taskcheck.C) { ... }) and use c.Check(condition, message, args...) on actual behavior. The runner requires all three groups to pass, refuses skips and empty groups, and runs the demonstration and baseline suite. Tests and the demonstration must use the production handler APIs.

The taskcheck helper records assertion counts and normal completion. This establishes that checks ran; it does not establish that the chosen assertions cover the upload contract. Use actual bytes, resolver calls, error identities, independent reader cursors and temporary directory contents as observations. Channel-coordinated scheduling is preferable to timing guesses for cancellation tests.

The new upload API and its feature tests are intentionally absent from the starting source.
