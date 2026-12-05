// Command faultlab serves an offline application-network fault drill: the Go
// process owns one virtual network per browser session, and the browser shows
// the sample download page plus a scheduling panel.
package main

import (
	"flag"
	"fmt"
	"net"
	"net/http"
	"os"
)

func main() {
	addr := flag.String("addr", "127.0.0.1:8080", "localhost address to listen on")
	flag.Parse()
	h := newHandler()
	ln, err := net.Listen("tcp", *addr)
	if err != nil {
		fmt.Fprintf(os.Stderr, "faultlab: cannot listen on %s: %v\n", *addr, err)
		fmt.Fprintf(os.Stderr, "The sandbox may block local port binding; run this command outside the sandbox or allow local binding.\n")
		os.Exit(1)
	}
	fmt.Printf("faultlab: serving on http://%s (open this URL, no external network is used)\n", ln.Addr())
	if err := http.Serve(ln, h); err != nil {
		fmt.Fprintln(os.Stderr, "faultlab:", err)
		os.Exit(1)
	}
}
