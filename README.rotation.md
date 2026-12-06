The root Go package and tests are from golangcollege/sessions. LICENSE contains the MIT license. The vendor directory contains the exact required Go dependencies and their licenses; go.sum includes the resolved x/sys sums missing from the older source checkout. No application source is patched in this export.

Use a Go toolchain with race detector support and CGO available. No network service, credentials, npm, Python or external session store is needed. All Go commands use -mod=vendor and GOPROXY=off. Run `bash task_support/run.sh baseline` to exercise the original middleware, real secretbox cookies, static key fallback, independent request data and expiry. source_baseline_test.go records the initial capability gap and is excluded from the target command.

The requested API and demo do not exist initially. Add task_support/target_test.go in package tasksupport; import github.com/golangcollege/sessions/task_support/taskcheck and use taskcheck.Run(t, func(c *taskcheck.C){ c.Check(condition, message) }). The four group names are TestKeyPublication, TestRequestGroups, TestResponseRekey and TestRequestIsolation. Then `bash task_support/target.sh` runs the race tests and cmd/rotation-demo, and checks the demo JSON. Neither missing/empty tests nor skipped or assertion-free groups pass the runner.

## Online key rotation

### Cookie compatibility

Session cookies keep the original `nacl/secretbox` format: a random 24-byte
nonce followed by the ciphertext, encoded with base64 Raw URL encoding. Cookies
written by earlier versions, and by `SecretboxCodec`, remain readable. A cookie
is considered valid when any key in the read generation authenticates it:

* No cookie: a fresh empty session is created.
* Unknown, corrupt or truncated token: the request receives an empty session
  and business handlers still run; it is not treated as an application error.
* Expired token (its absolute `Expiry` is in the past): empty session.
* Valid token: the cookie's stored `Expiry` is preserved; the session is never
  renewed by reading it.

`New(primary, oldKeys...)` accepts static old keys as before. Online rotation
publishes new generations with `RotateKeys`.

### API

`(*Session).RotateKeys(primary []byte, oldKeys ...[]byte) error`

* Every key must be exactly 32 bytes. If any key is invalid the error is
  returned and the published generation is left untouched.
* On success the primary key seals new cookies and all old keys stay valid for
  reading. Each successful call creates a new generation.
* All input slices are copied. Callers may mutate or reuse them afterwards.
* In-flight requests keep the full generation snapshot they captured when they
  entered the outermost `Enable`; requests that start after publication use the
  new snapshot. Requests never borrow authentication performed against an old
  generation.
* `RotateKeys` never waits for blocked authentication or sealing work.

`Session.Codec TokenCodec` selects the token implementation. `nil` means
`SecretboxCodec{}`, which implements the original format. Configure it before
serving requests; at runtime only `RotateKeys` changes session state.

```go
type TokenCodec interface {
    Open(token string, keys [][32]byte) ([]byte, int, error)
    Seal(plain []byte, key [32]byte) (string, error)
}
```

`Open` returns the authenticated plaintext and the index of the key that
matched. Implementations must report unauthenticated tokens with an error that
wraps the package's invalid-token error so that they produce an empty session.
The middleware passes fresh copies of both the token bytes and the key array to
the codec.

### Shared groups and lifecycle

Requests carrying exactly the same `Cookie` header string share work within one
`Session` instance and one read generation:

1. The first request to enter authentication opens the token once. A record
   holds the plaintext bytes and the index of the key that matched.
2. Requests that arrive while the record exists — including requests that arrive
   after the first one decrypted and is still running its handler — join it and
   wait only for the single `Open` result.
3. Each request decodes the shared plaintext into its own `cache`. Business
   handlers always run in full, and maps, `[]byte` values and other mutable
   values are never shared between requests.
4. On a read-only response whose cookie was authenticated with a non-primary
   key, or whose primary key changed before the response committed, the cookie
   is reissued with the original data, absolute `Expiry` and cookie attributes.
   The remaining `MaxAge` is recomputed from the original expiry; the session is
   not extended.
5. Read-only members of one group and one write generation share one `Seal`
   result, so they receive the same cookie value. A `Seal` result is only
   registered if its generation is still published at that instant; otherwise
   the value is discarded and sealed again under the newest generation. `Set-Cookie`
   is the commit point and earlier responses are never withdrawn.
6. When the last member finishes the outermost `Enable`, the record is released.
   The next request with the same cookie authenticates again. Different
   cookies, different `Session` instances and different generations never merge.

Authentication or encoding errors affect only the request that hit them through
the configured `ErrorHandler`. Failed work is not cached, does not lock other
groups, and later requests retry. Modified requests (after `Put`, `Pop` or
`Remove`) seal their own value independently and never reuse the read-only
shared ciphertext; `Destroy` still sends the deletion cookie. Nested `Enable`
calls on the same instance reuse one request cache, and only the outermost call
owns the group and performs the single commit. The middleware keeps buffering
the response body until the cookie work succeeds, so a wrapping failure never
leaks already-buffered business content.

### Demo

`cmd/rotation-demo/main.go` drives two concurrent reads of an old-key cookie
through real `Enable` routes, rotates online, edits the session, and writes
`.task-output/rotation.json`. The counters come from a wrapper around the real
`SecretboxCodec`: `readResponses`, `sharedOpenCalls`, `sharedSealCalls` and
`isolatedWrites` are `2`, `1`, `1` and `true`.

```bash
bash task_support/target.sh
```
