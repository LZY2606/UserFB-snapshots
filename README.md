# Gorilla Sessions

> [!IMPORTANT]
> The latest version of this repository requires go 1.23 because of the new partitioned attribute. The last version that is compatible with older versions of go is v1.3.0.

![testing](https://github.com/gorilla/sessions/actions/workflows/test.yml/badge.svg)
[![codecov](https://codecov.io/github/gorilla/sessions/branch/main/graph/badge.svg)](https://codecov.io/github/gorilla/sessions)
[![godoc](https://godoc.org/github.com/gorilla/sessions?status.svg)](https://godoc.org/github.com/gorilla/sessions)
[![sourcegraph](https://sourcegraph.com/github.com/gorilla/sessions/-/badge.svg)](https://sourcegraph.com/github.com/gorilla/sessions?badge)

![Gorilla Logo](https://github.com/gorilla/.github/assets/53367916/d92caabf-98e0-473e-bfbf-ab554ba435e5)

gorilla/sessions provides cookie and filesystem sessions and infrastructure for
custom session backends.

The key features are:

- Simple API: use it as an easy way to set signed (and optionally
  encrypted) cookies.
- Built-in backends to store sessions in cookies or the filesystem.
- Flash messages: session values that last until read.
- Convenient way to switch session persistency (aka "remember me") and set
  other attributes.
- Mechanism to rotate authentication and encryption keys.
- Multiple sessions per request, even using different backends.
- Interfaces and infrastructure for custom session backends: sessions from
  different stores can be retrieved and batch-saved using a common API.

Let's start with an example that shows the sessions API in a nutshell:

```go
	import (
		"net/http"
		"github.com/gorilla/sessions"
	)

	// Note: Don't store your key in your source code. Pass it via an
	// environmental variable, or flag (or both), and don't accidentally commit it
	// alongside your code. Ensure your key is sufficiently random - i.e. use Go's
	// crypto/rand or securecookie.GenerateRandomKey(32) and persist the result.
	var store = sessions.NewCookieStore([]byte(os.Getenv("SESSION_KEY")))

	func MyHandler(w http.ResponseWriter, r *http.Request) {
		// Get a session. We're ignoring the error resulted from decoding an
		// existing session: Get() always returns a session, even if empty.
		session, _ := store.Get(r, "session-name")
		// Set some session values.
		session.Values["foo"] = "bar"
		session.Values[42] = 43
		// Save it before we write to the response/return from the handler.
		err := session.Save(r, w)
		if err != nil {
			http.Error(w, err.Error(), http.StatusInternalServerError)
			return
		}
	}
```

First we initialize a session store calling `NewCookieStore()` and passing a
secret key used to authenticate the session. Inside the handler, we call
`store.Get()` to retrieve an existing session or create a new one. Then we set
some session values in session.Values, which is a `map[interface{}]interface{}`.
And finally we call `session.Save()` to save the session in the response.

More examples are available at [package documentation](https://pkg.go.dev/github.com/gorilla/sessions).

## Sharded Cookie Sessions

A single cookie is limited to roughly 4 KB in browsers. If some sessions
legitimately outgrow that, `CookieStore` can be switched explicitly into
sharded mode. Nothing changes for callers: `store.Get`, `session.Save`, and
`Registry` keep their signatures. Only the way `CookieStore` writes cookies
differs.

```go
store := sessions.NewCookieStore([]byte(os.Getenv("SESSION_KEY")))
store.Options.Secure = true            // applied to every fragment
err := store.EnableSharding(sessions.ShardOptions{
    MaxBytes:  3800, // encoded bytes per fragment cookie
    MaxShards: 16,   // at most 16 fragment cookies per save
})
```

Call `EnableSharding` once at startup, before the store serves requests. It
rejects invalid options and disables securecookie's per-value `MaxLength` on
the store's own `*securecookie.SecureCookie` codecs, because the session is
encoded in full and then split. Custom `Codec` implementations must be able
to encode and decode the full session value. To leave sharded mode, create a
new store without calling `EnableSharding`; there is no toggle on a live
store.

### How fragments are written

* `Save` encodes the session once with the store's codecs. It then splits the
  resulting base64 string into chunks and wraps each chunk in its own
  signed (and optionally encrypted) envelope. Splitting happens after
  encoding, so chunk boundaries never fall inside a JSON/gob value or an AES
  block.
* Every fragment cookie is named `__gorilla_sessions__<base64url(session
  name)>~<index>`. Encoding the session name in the prefix keeps fragments
  of different sessions (and different stores) from being mixed; `~` cannot
  occur in base64url, so the name/index boundary is unambiguous.
* Each envelope carries a format version, a random generation identifier
  shared by all fragments of one `Save`, the fragment total, the fragment
  index, and the chunk. All of it is authenticated by securecookie and the
  cookie name is part of the MAC input, so fragments cannot be renamed or
  edited without detection.
* `Path`, `Domain`, `MaxAge`, `Secure`, `HttpOnly`, `SameSite`, and
  `Partitioned` are identical on every fragment, since each one is created
  with the same `sessions.Options`.

### How fragments are read

If a request carries **any** fragment cookie for the session name, only the
fragment group is considered. The group is accepted only when all of the
following hold; otherwise `Get` returns an error wrapping
`ErrInvalidShardGroup` and the session is left empty:

* every fragment authenticates and parses;
* all fragments carry the same generation and the same total;
* the indexes are exactly `0 .. total-1`, once each (duplicates and missing
  indexes are rejected);
* the number of fragments present equals the advertised total (an extra
  fragment rejects the group);
* the reassembled string decodes as a session.

The group is **never** accepted from a prefix that happens to decode, and a
rejected fragment group is **never** retried as a legacy single cookie. That
ordering is deliberate: fragments are newer data, and silently downgrading
would let a stale legacy cookie bypass fragment validation.

When no fragment cookie is present, the legacy single cookie under the
session name is decoded as before. This makes an upgrade non-breaking: old
cookies keep working until the next `Save`, which writes fragments and expires
the legacy cookie.

### Shrinking, rotation, and deletion

* A `Save` that produces fewer fragments than the previous save expires the
  surplus fragments with `Max-Age=-1` (the request must carry them for this
  to happen, which is what a browser does).
* Deleting a session (`Options.MaxAge = -1`) expires every fragment and the
  legacy cookie.
* Key rotation works unchanged: every fragment is authenticated with the
  store's codec list in order, so a store configured with
  `NewCookieStore(newKey, oldKey)` reads fragments signed with either key.
  A store that has dropped the old key rejects the whole group instead of
  accepting part of it.

Sharding stores nothing on the server: the generation identifier and all
metadata travel inside the authenticated fragments, and reassembly needs only
the cookies in the request.

## Capacity planning

The budget is expressed in **encoded cookie-value bytes** (`ShardOptions.MaxBytes`),
which is what browsers actually limit. It is not the size of your Go values.

A fragment value is the base64 of `version|generation|total|index|chunk` plus
securecookie's `timestamp|signature` (and AES ciphertext when an encryption
key is configured), then base64-encoded again. In practice, with the default
codecs:

* fragment envelope overhead (version, 22-character generation, total,
  index, securecookie timestamp, MAC, base64) is roughly **90-100 bytes**;
* the session's encoded value grows about **1.85-1.9x** relative to the raw
  gob-encoded payload (gob adds its own framing first, so compare
  `len(securecookie.EncodeMulti(...))` if you need precision).

`CookieStore.ShardCapacity()` returns the maximum number of encoded
session characters that fit in one complete save under the configured
options:

```go
capacity, err := store.ShardCapacity()
// Compare with len(securecookie.EncodeMulti(name, values, store.Codecs...))
```

For example, with `MaxBytes: 4096`, `MaxShards: 32`, a 32-byte
authentication key and no encryption key, `ShardCapacity` is 71,424 encoded
characters. That is enough for about 40 KB of raw string values, or 32
fragments of roughly 2.2 KB of encoded session each. Raising `MaxShards`
raises the capacity but also the per-request cookie count; browsers limit
cookies per domain (RFC 6265 requires at least 50, current browsers allow
more), and Go's net/http drops a `Cookie` header containing more than a few
thousand cookies. `MaxSupportedShards` caps the setting at 512, and
`DefaultMaxShards` is 32.

Practical guidance:

1. **Measure, do not guess.** Encode your largest realistic session
   (`securecookie.EncodeMulti`) and compare its length to `ShardCapacity`.
2. **Keep one fragment comfortably under the browser's limit.** Browsers also
   count cookie names and attributes; 3800 bytes of encoded value is a
   common choice when the 4 KB limit applies.
3. **Account for growth.** Sessions are saved in full each time, so a
   workspace that grows past the budget starts returning `ErrTooManyShards`
   from `Save` instead of silently dropping data. `Save` emits nothing on
   error.

## Store Implementations

Other implementations of the `sessions.Store` interface:

- [github.com/starJammer/gorilla-sessions-arangodb](https://github.com/starJammer/gorilla-sessions-arangodb) - ArangoDB
- [github.com/yosssi/boltstore](https://github.com/yosssi/boltstore) - Bolt
- [github.com/srinathgs/couchbasestore](https://github.com/srinathgs/couchbasestore) - Couchbase
- [github.com/denizeren/dynamostore](https://github.com/denizeren/dynamostore) - Dynamodb on AWS
- [github.com/savaki/dynastore](https://github.com/savaki/dynastore) - DynamoDB on AWS (Official AWS library)
- [github.com/bradleypeabody/gorilla-sessions-memcache](https://github.com/bradleypeabody/gorilla-sessions-memcache) - Memcache
- [github.com/dsoprea/go-appengine-sessioncascade](https://github.com/dsoprea/go-appengine-sessioncascade) - Memcache/Datastore/Context in AppEngine
- [github.com/kidstuff/mongostore](https://github.com/kidstuff/mongostore) - MongoDB
- [github.com/srinathgs/mysqlstore](https://github.com/srinathgs/mysqlstore) - MySQL
- [github.com/danielepintore/gorilla-sessions-mysql](https://github.com/danielepintore/gorilla-sessions-mysql) - MySQL
- [github.com/EnumApps/clustersqlstore](https://github.com/EnumApps/clustersqlstore) - MySQL Cluster
- [github.com/antonlindstrom/pgstore](https://github.com/antonlindstrom/pgstore) - PostgreSQL
- [github.com/boj/redistore](https://github.com/boj/redistore) - Redis
- [github.com/rbcervilla/redisstore](https://github.com/rbcervilla/redisstore) - Redis (Single, Sentinel, Cluster)
- [github.com/boj/rethinkstore](https://github.com/boj/rethinkstore) - RethinkDB
- [github.com/boj/riakstore](https://github.com/boj/riakstore) - Riak
- [github.com/michaeljs1990/sqlitestore](https://github.com/michaeljs1990/sqlitestore) - SQLite
- [github.com/wader/gormstore](https://github.com/wader/gormstore) - GORM (MySQL, PostgreSQL, SQLite)
- [github.com/gernest/qlstore](https://github.com/gernest/qlstore) - ql
- [github.com/quasoft/memstore](https://github.com/quasoft/memstore) - In-memory implementation for use in unit tests
- [github.com/lafriks/xormstore](https://github.com/lafriks/xormstore) - XORM (MySQL, PostgreSQL, SQLite, Microsoft SQL Server, TiDB)
- [github.com/GoogleCloudPlatform/firestore-gorilla-sessions](https://github.com/GoogleCloudPlatform/firestore-gorilla-sessions) - Cloud Firestore
- [github.com/stephenafamo/crdbstore](https://github.com/stephenafamo/crdbstore) - CockroachDB
- [github.com/ryicoh/tikvstore](github.com/ryicoh/tikvstore) - TiKV

## License

BSD licensed. See the LICENSE file for details.
