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

A `CookieStore` normally writes one signed cookie, and browsers traditionally
cap a single cookie at about 4096 bytes. Sharding is an **explicit, opt-in**
mode that keeps the same `Get`/`Save` API but splits an oversized encoded
session across several smaller cookies. No server-side storage is added.

```go
store := sessions.NewCookieStore(authKey)

// 0 means sessions.DefaultShardCookieBudget (3072). The value is the maximum
// on-the-wire size, in bytes, of any single emitted cookie.
if err := store.EnableSharding(0); err != nil {
    log.Fatal(err)
}
```

When enabled, `Save` still produces one fully signed securecookie value. If
that value fits the budget it is written as the ordinary single cookie. If it
does not, it is cut into fragments stored in cookies named
`session-name#0`, `session-name#1`, ... Every fragment is wrapped in its own
authenticated envelope carrying:

- a random **generation** id shared by all fragments of that save,
- the fragment **index** and the **total** number of fragments,
- one chunk of the encoded session.

On read, the store only accepts a group whose fragments share one generation
and one total, whose indices are exactly `0..total-1`, and whose names match
their envelope indices. A missing fragment, a duplicate, fragments mixed from
two saves, a bad signature or an index/name mismatch rejects the **whole**
group — a valid prefix is never accepted on its own. The fragments are then
reassembled and the original whole-value HMAC is verified a second time, so a
group stitched from individually valid fragments of different saves still
fails.

### Read order, key rotation and compatibility

1. If any fragment cookie is present, the sharded path is taken. A broken
   group is an error even when a valid legacy single cookie is also sent: the
   store never silently downgrades, which would let an attacker force a stale
   session.
2. If no fragment is present, the legacy single cookie is decoded exactly as
   before. Old, non-sharded cookies therefore keep working after sharding is
   enabled, and small sessions never change wire format.
3. Both the fragment envelopes and the reassembled value are validated with
   `DecodeMulti`, so key rotation works unchanged: codecs are tried in order
   and old keys still validate existing fragments.

Deleting a session (`Options.MaxAge = -1`) expires the legacy cookie and
**every** fragment. When a session shrinks back to one cookie, or an older
generation used more fragments, the surplus fragment cookies are expired.
All fragments and all expiration cookies reuse the same `Path`, `Domain`,
`SameSite`, `Secure` and `HttpOnly` options.

### Capacity calculation

The budget counts the complete on-the-wire pair of each cookie:

```
cookie size = len(name) + 1 + len(value)   // the "name=value" bytes
```

Two encoding layers apply, both inherited from `securecookie` (gob, then
base64url at 4/3, then an HMAC):

- the whole session becomes one encoded value of roughly **1.8–1.95×** its
  gob payload for typical string data;
- each fragment envelope adds a fixed **~208 bytes** of value overhead and
  grows at about **1.8 bytes on the wire per payload byte**.

The store binary-searches the largest chunk that fits each envelope and runs
a verification re-encoding pass, so the exact fragment count is computed
rather than guessed. Measured with a hash-key-only store and a string payload
(one gob value, different data shapes produce different gob sizes):

| gob payload | budget 3072: cookies / largest cookie | budget 4096: cookies / largest cookie |
|-------------|----------------------------------------|----------------------------------------|
| 500 B       | 1 / 1048 B                             | 1 / 1048 B                             |
| 1000 B      | 1 / 1940 B                             | 1 / 1940 B                             |
| 1500 B      | 1 / 2824 B                             | 1 / 2824 B                             |
| 2000 B      | 3 / 3066 B                             | 1 / 3716 B                             |
| 3000 B      | 4 / 3066 B                             | 3 / 4090 B                             |
| 4000 B      | 5 / 3066 B                             | 4 / 4090 B                             |
| 6000 B      | 7 / 3066 B                             | 5 / 4090 B                             |
| 8000 B      | 10 / 3066 B                            | 7 / 4090 B                             |

Bounds and practical limits:

- the budget must be between 256 and 4096 bytes (`DefaultShardCookieBudget`
  is 3072); a single securecookie value cannot exceed 4096 bytes,
- at most 100 fragments are emitted for one save,
- browsers also cap the **total** `Cookie` header and the number of cookies
  per domain (often ~50–180), so sharding raises the ceiling substantially
  but is not unlimited.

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
