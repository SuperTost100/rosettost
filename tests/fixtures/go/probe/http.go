package main

import (
	"fmt"
	"io"
	"net"
	"net/http"
	"sort"
	"strings"
	"sync"
)

func init() { tests["http"] = httpLocal }

// An HTTP server and client in one process, through the network poller. The client asks for
// localhost by name, which resolves through the adapter list Go reads its DNS servers from.
func httpLocal() error {
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		return err
	}
	srv := &http.Server{Handler: http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		fmt.Fprintf(w, "you asked for %s", r.URL.Path)
	})}
	go srv.Serve(ln)
	defer srv.Close()
	var wg sync.WaitGroup
	bodies := make([]string, 5)
	errs := make([]error, 5)
	for i := range bodies {
		wg.Add(1)
		go func(i int) {
			defer wg.Done()
			resp, err := http.Get(fmt.Sprintf("http://localhost:%d/page/%d", ln.Addr().(*net.TCPAddr).Port, i))
			if err != nil {
				errs[i] = err
				return
			}
			defer resp.Body.Close()
			b, err := io.ReadAll(resp.Body)
			bodies[i], errs[i] = fmt.Sprintf("%d %s", resp.StatusCode, b), err
		}(i)
	}
	wg.Wait()
	for _, e := range errs {
		if e != nil {
			return e
		}
	}
	sort.Strings(bodies)
	fmt.Printf("http: %s\n", strings.Join(bodies, "; "))
	return nil
}
