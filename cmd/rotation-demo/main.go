// Command rotation-demo exercises the session middleware over real Enable
// routes: concurrent reads of an old cookie, an online key rotation, and a
// continued edit. It writes .task-output/rotation.json with counters taken from
// a wrapper around the real SecretboxCodec.
package main

import (
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"sync"

	"github.com/golangcollege/sessions"
)

type countingCodec struct {
	inner sessions.TokenCodec

	mu       sync.Mutex
	counting bool
	opens    int
	seals    int
}

func (c *countingCodec) Open(token string, keys [][32]byte) ([]byte, int, error) {
	c.mu.Lock()
	if c.counting {
		c.opens++
	}
	c.mu.Unlock()
	return c.inner.Open(token, keys)
}

func (c *countingCodec) Seal(plain []byte, key [32]byte) (string, error) {
	c.mu.Lock()
	if c.counting {
		c.seals++
	}
	c.mu.Unlock()
	return c.inner.Seal(plain, key)
}

func (c *countingCodec) setCounting(on bool) {
	c.mu.Lock()
	c.counting = on
	c.mu.Unlock()
}

func (c *countingCodec) counts() (int, int) {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.opens, c.seals
}

func main() {
	oldKey := []byte("u46IpCV9y5Vlur8YvODJEhgOY8m9JVE4")
	newKey := []byte("3j4a0lniSrNb4xMdkYjsgG74mjRCF75u")

	// Build a cookie with the old key, as a browser would already have.
	seed := sessions.New(oldKey)
	seedHandler := seed.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		seed.Put(r, "user", "Ada")
		seed.Put(r, "note", []byte("draft"))
	}))
	seedRR := httptest.NewRecorder()
	seedHandler.ServeHTTP(seedRR, httptest.NewRequest("GET", "/", nil))
	oldCookie := seedRR.Result().Cookies()[0]

	codec := &countingCodec{inner: sessions.SecretboxCodec{}}
	live := sessions.New(newKey, oldKey)
	live.Codec = codec

	entered := make(chan struct{}, 2)
	handlerGate := make(chan struct{})

	routes := http.NewServeMux()
	routes.HandleFunc("/read", func(w http.ResponseWriter, r *http.Request) {
		entered <- struct{}{}
		<-handlerGate
		fmt.Fprint(w, live.GetString(r, "user"))
	})
	routes.HandleFunc("/edit", func(w http.ResponseWriter, r *http.Request) {
		live.Put(r, "user", "Grace")
		live.Put(r, "note", []byte("published"))
		fmt.Fprint(w, "edited")
	})
	app := live.Enable(routes)

	request := func(path string, cookie *http.Cookie) *httptest.ResponseRecorder {
		req := httptest.NewRequest("GET", path, nil)
		req.AddCookie(cookie)
		rr := httptest.NewRecorder()
		app.ServeHTTP(rr, req)
		return rr
	}

	// Two page requests in the same browser, both reading the old cookie. Both
	// are held inside their handlers until the group has formed, so they share
	// one Open and, on reissue, one Seal. Counters cover this group only.
	codec.setCounting(true)
	results := make([]*httptest.ResponseRecorder, 2)
	var wg sync.WaitGroup
	wg.Add(2)
	for i := 0; i < 2; i++ {
		go func(i int) {
			defer wg.Done()
			results[i] = request("/read", oldCookie)
		}(i)
	}
	<-entered
	<-entered
	close(handlerGate)
	wg.Wait()
	codec.setCounting(false)

	readResponses := 0
	for _, rr := range results {
		if rr.Code == http.StatusOK && rr.Body.String() == "Ada" {
			readResponses++
		}
	}

	// Rotate while serving continues, then keep editing under the new key.
	if err := live.RotateKeys(newKey, oldKey); err != nil {
		panic(err)
	}
	editRR := request("/edit", oldCookie)
	if editRR.Code != http.StatusOK {
		panic("edit request failed")
	}

	opens, seals := codec.counts()

	isolatedWrites := false
	if editCookies := editRR.Result().Cookies(); len(editCookies) == 1 {
		st := sessions.New(newKey)
		check := st.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			isolatedWrites = st.GetString(r, "user") == "Grace" && string(st.GetBytes(r, "note")) == "published"
		}))
		req := httptest.NewRequest("GET", "/", nil)
		req.AddCookie(editCookies[0])
		check.ServeHTTP(httptest.NewRecorder(), req)
	}

	report := struct {
		ReadResponses   int  `json:"readResponses"`
		SharedOpenCalls int  `json:"sharedOpenCalls"`
		SharedSealCalls int  `json:"sharedSealCalls"`
		IsolatedWrites  bool `json:"isolatedWrites"`
	}{
		ReadResponses:   readResponses,
		SharedOpenCalls: opens,
		SharedSealCalls: seals,
		IsolatedWrites:  isolatedWrites,
	}

	if err := os.MkdirAll(".task-output", 0755); err != nil {
		panic(err)
	}
	data, err := json.MarshalIndent(report, "", "  ")
	if err != nil {
		panic(err)
	}
	if err := os.WriteFile(filepath.Join(".task-output", "rotation.json"), data, 0644); err != nil {
		panic(err)
	}
}
