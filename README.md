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

## Cookie sharding for large sessions

A `CookieStore` keeps the whole session in **one** signed cookie value.
Browsers and proxies enforce a per-cookie size limit (the conservative
rule of thumb is roughly 4096 bytes per cookie), and `securecookie` rejects
encoded values longer than its default 4096-byte cap. Sessions that carry a
large workspace layout can therefore fail to save once the encoded session
grows past that size.

`CookieStore` provides an **explicitly enabled sharding mode** that splits
the *encoded session* into fixed-size fragment cookies. It is off by default:
the historical single-cookie behavior is unchanged, and the call patterns
`store.Get(r, name)`, `session.Save(r, w)` and the `Registry` API do not
change. No server-side storage is introduced.

### Enabling sharding

```go
	store := sessions.NewCookieStore([]byte(os.Getenv("SESSION_KEY")))

	// Split the encoded session into fragment values of at most 4000 bytes.
	// A non-positive budget selects sessions.DefaultShardMaxCookieBytes.
	store.EnableSharding(4000)
```

`EnableSharding(maxCookieBytes)` stores a `*ShardingOptions` on the store and
removes `securecookie`'s 4096-byte encoded-value cap on the store's codecs,
because the complete encoded session must be produced (and later verified)
before it is split. Configure the store before serving requests, just like
`MaxAge`.

Sessions whose encoded form still fits the budget are written as the ordinary
single cookie named after the session; only larger sessions are sharded.

### Fragment format and whole-group validation

For one sharded save, let `E` be the exact `securecookie`-encoded session
string (the value a non-sharded store would put in the single cookie) and `B`
the configured value budget. `E` is split into `N = ceil(len(E) / B)`
chunks, and each chunk is emitted as one cookie named:

```
<session-name>-gs-<generation>-<index>-<total>
```

- `<generation>` is 32 lowercase hex characters (16 random bytes), freshly
  generated for every save and shared by **all** fragments of that save.
- `<index>` is the zero-based shard position; `<total>` is `N`.
- The cookie **value** is one raw chunk of `E` (base64url text, so byte-wise
  slicing and concatenation preserve it exactly).

On read, the store collects every cookie carrying the session's shard marker
and validates the group strictly before touching the session:

- every fragment must parse with the exact grammar;
- all fragments must share the same generation and total;
- indices must be unique, in `[0, total)`, and the group must contain exactly
  `total` fragments covering `0..total-1`;
- the chunks are concatenated back into `E` and only then passed to the normal
  `securecookie.DecodeMulti`, so the single HMAC (and optional encryption)
  over the whole encoded session still authenticates every fragment.

Consequently a missing shard, a duplicate shard, an out-of-range index, an
inconsistent total, a malformed fragment, a tampered chunk, or fragments
mixed from two saves all reject the **whole group** — the store never accepts
the first few assembled pieces. Key rotation keeps working because the
reassembled string is decoded with the store's codecs in configured order.

### Selection order with legacy cookies

Cookies written before sharding was enabled are the canonical
`<session-name>` single cookie and remain fully readable. The selection order
on every request is explicit and fail-closed:

1. **Fragment cookies present** → the request is handled as a sharded
   request. The strict group validation and signature verification above must
   succeed. If they fail, `Get`/`New` returns an error; the valid legacy
   cookie is **not** tried as a fallback, because that would downgrade a
   broken/partial/mixed shard group to older data and bypass the group checks.
2. **No fragment cookies** → the canonical `<session-name>` cookie is decoded
   through the ordinary `DecodeMulti` path (including key rotation).

This also defines the behavior when a browser still holds an old single cookie
and receives the new shard group in the same period (for example during
rollout): a complete, valid shard group takes precedence and supplies the
newer session; an invalid shard group is rejected even if the old single
cookie would otherwise verify. When a sharded save is written, the store also
expires the legacy canonical cookie seen on the request so jars converge.

### Shrinking and deletion

- When a re-saved session shrinks to fit one cookie, the canonical cookie is
  written and `Max-Age=-1` deletion cookies are emitted for every fragment
  name from the previous generation present in the request.
- When it shrinks but still needs shards, a fresh generation group with the
  smaller total is written and **all** fragments of the previous, larger
  generation are expired by their exact cookie names.
- Deleting a session (`session.Options.MaxAge = -1`) expires the canonical
  cookie and every fragment known from the request.
- Every cookie produced by a save — new fragments and deletion cookies alike
  — is built from the same `Session.Options`, so `Path`, `Domain`,
  `SameSite` and `Secure` (plus `HttpOnly`/`Partitioned`) are identical
  across the whole group.

The behavior is covered by `shard_test.go`, which drives the store with
`net/http/cookiejar` together with `httptest.ResponseRecorder` /
`httptest.NewRequest` to simulate large→small, logout, mixed-generation and
legacy-plus-shards requests:

```sh
go test -race -run TestShard -v ./...
```

### Capacity calculation

The budget `B` limits the **value** bytes of each fragment; the cookie name
adds the session name, the `-gs-` marker, the 32-character generation and the
decimal index/total. For session name `S` and `N` fragments:

```
N   = ceil(L / B)                       // L = len(E), the encoded session length
n_i = |S| + len("-gs-") + 32 + 1 + d(i) + 1 + d(N)
    = |S| + 38 + d(i) + d(N)            // d(x) = number of decimal digits of x
```

The per-cookie name+value footprint sent by the browser is
`n_i + 1 + chunk_i` (the `1` is the `=` separator; `chunk_i ≤ B`). A
conservative planning rule for the widely supported ~4096-byte per-cookie
limit is therefore:

```
max_i(n_i) + 1 + B <= 4096
```

For typical session names (`|S| ≤ 32`) and fewer than 1000 shards
(`d(i), d(N) ≤ 3`), `max_i(n_i) ≤ 32 + 38 + 3 + 3 = 76`, so
`B ≤ 4096 - 1 - 76 = 4019`. `EnableSharding(3800)` is a safe default for
most deployments; the exported `ShardingOptions.ShardCount(L)` computes `N`,
and `TestShardCapacityMath` checks the formula against real encoded sizes.

Measured on the package test suite (hash-authenticated, no encryption;
encrypted sessions add a 16-byte AES IV, but `L` is always measured after the
full securecookie encoding):

| session value payload | encoded length `L` | budget `B` | fragments `N = ceil(L/B)` |
|----------------------:|-------------------:|-----------:|--------------------------:|
| 100 B                 | 320 B              | 4000       | 1 (written as the single cookie) |
| 5,000 B               | 9,040 B            | 4000       | 3 |
| 20,000 B              | 35,708 B           | 4000       | 9 |
| 100,000 B             | 177,936 B          | 4000       | 45 |
| 5,000 B               | 9,100 B            | 256        | 36 (largest fragment name 59 B for `S = "workspace-session"`) |

Operational notes:

- Shards count toward the browser's per-domain cookie count cap (RFC 6265
  recommends at least 50 cookies per domain; browsers enforce larger but
  finite limits) and aggregate into the `Cookie` request header, so make sure
  reverse proxies and servers allow the resulting header size.
- Choosing a larger `B` (up to the formula above) minimizes the number of
  cookies; choosing a smaller `B` keeps each cookie far below the limit at
  the cost of more fragments.
- If sessions routinely exceed tens of kilobytes, a server-backed store such
  as `FilesystemStore` or one of the third-party stores listed below is the
  better fit; sharding keeps everything in the cookie and adds no server
  storage.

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
