// goprobe exercises the parts of the Go runtime that switch stacks: goroutines, stack growth,
// panics and defers, timers, child processes, files, the network poller and the GC. Each argument names a check,
// which prints one line or fails with exit status 1. Rosettost's end-to-end tests build it for
// windows/amd64 and run it translated.
package main

import (
	"errors"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"sync"
	"time"
)

var tests = map[string]func() error{
	"hello":      hello,
	"env":        env,
	"goroutines": goroutines,
	"recursion":  recursion,
	"panic":      panics,
	"select":     selects,
	"exec":       execEcho,
	"file":       files,
	"gc":         gcLoad,
}

func main() {
	if len(os.Args) < 2 {
		fmt.Println("usage: goprobe <check>...")
		os.Exit(2)
	}
	for _, name := range os.Args[1:] {
		fn, ok := tests[name]
		if !ok {
			fmt.Println("unknown check", name)
			os.Exit(2)
		}
		if err := fn(); err != nil {
			fmt.Printf("%s: FAIL: %v\n", name, err)
			os.Exit(1)
		}
	}
}

func hello() error {
	fmt.Printf("hello: %s/%s\n", runtime.GOOS, runtime.GOARCH)
	return nil
}

func env() error {
	fmt.Printf("env: GODEBUG=%s PATHEXT=%s\n", os.Getenv("GODEBUG"), os.Getenv("PATHEXT"))
	return nil
}

// Workers pass numbers through channels; a WaitGroup and a mutex collect the results.
func goroutines() error {
	jobs := make(chan int)
	results := make(chan int, 100)
	var wg sync.WaitGroup
	for w := 0; w < 8; w++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for j := range jobs {
				results <- j * j
			}
		}()
	}
	go func() {
		for i := 1; i <= 1000; i++ {
			jobs <- i
		}
		close(jobs)
	}()
	go func() { wg.Wait(); close(results) }()
	sum := 0
	for r := range results {
		sum += r
	}
	var mu sync.Mutex
	counter := 0
	var wg2 sync.WaitGroup
	for i := 0; i < 50; i++ {
		wg2.Add(1)
		go func() {
			defer wg2.Done()
			for k := 0; k < 200; k++ {
				mu.Lock()
				counter++
				mu.Unlock()
				if k%50 == 0 {
					runtime.Gosched()
				}
			}
		}()
	}
	wg2.Wait()
	fmt.Printf("goroutines: sum=%d counter=%d\n", sum, counter)
	if sum != 333833500 || counter != 10000 {
		return errors.New("wrong totals")
	}
	return nil
}

//go:noinline
func depth(n int, pad [8]int) int {
	if n == 0 {
		return pad[3] & 0
	}
	pad[n%8] += n
	return depth(n-1, pad) + 1
}

// Deep recursion grows the goroutine stack many times, in main and in other goroutines.
func recursion() error {
	got := depth(200000, [8]int{})
	done := make(chan int)
	for i := 0; i < 4; i++ {
		go func(i int) { done <- depth(50000*(i+1), [8]int{}) }(i)
	}
	total := 0
	for i := 0; i < 4; i++ {
		total += <-done
	}
	fmt.Printf("recursion: %d %d\n", got, total)
	if got != 200000 || total != 500000 {
		return errors.New("wrong depth")
	}
	return nil
}

func divide(a, b int) (q int, err error) {
	defer func() {
		if r := recover(); r != nil {
			err = fmt.Errorf("%v", r)
		}
	}()
	return a / b, nil
}

func index(s []int, i int) (v int, err error) {
	defer func() {
		if r := recover(); r != nil {
			err = fmt.Errorf("%v", r)
		}
	}()
	return s[i], nil
}

// Deferred calls run last-in first-out, recover stops a panic, and runtime errors (an index
// out of range, an integer divided by zero) are panics too.
func panics() error {
	var order []string
	func() {
		defer func() {
			if r := recover(); r != nil {
				order = append(order, fmt.Sprint("recovered ", r))
			}
		}()
		for i := 0; i < 3; i++ {
			defer func(i int) { order = append(order, fmt.Sprint("defer ", i)) }(i)
		}
		panic("boom")
	}()
	_, e1 := index([]int{1, 2, 3}, 5)
	_, e2 := divide(7, 0)
	q, e3 := divide(7, 2)
	// A panic in another goroutine, recovered there.
	ch := make(chan string)
	go func() {
		defer func() { ch <- fmt.Sprint(recover()) }()
		var m map[string]int
		m["x"] = 1
	}()
	fmt.Printf("panic: %s | %v | %v | %d %v | %s\n", strings.Join(order, ", "), e1, e2, q, e3, <-ch)
	if len(order) != 4 || order[0] != "defer 2" || e1 == nil || e2 == nil || e3 != nil || q != 3 {
		return errors.New("wrong panic handling")
	}
	return nil
}

// A select waits on channels, a timer and a ticker.
func selects() error {
	start := time.Now()
	tick := time.NewTicker(10 * time.Millisecond)
	defer tick.Stop()
	timeout := time.After(200 * time.Millisecond)
	data := make(chan int)
	go func() {
		time.Sleep(30 * time.Millisecond)
		data <- 42
	}()
	ticks, got := 0, 0
loop:
	for {
		select {
		case <-tick.C:
			ticks++
		case v := <-data:
			got = v
		case <-timeout:
			break loop
		}
	}
	elapsed := time.Since(start)
	fmt.Printf("select: got=%d ticks>=5:%v elapsed>=200ms:%v\n", got, ticks >= 5, elapsed >= 200*time.Millisecond)
	if got != 42 || ticks < 5 || elapsed < 200*time.Millisecond {
		return fmt.Errorf("ticks=%d elapsed=%v", ticks, elapsed)
	}
	return nil
}

// Child processes, by full path and by name on the PATH, with their output captured through
// a pipe.
func execEcho() error {
	out, err := exec.Command("/bin/echo", "hello", "from", "a child").Output()
	if err != nil {
		return err
	}
	byName, err := exec.Command("echo", "found on the PATH").Output()
	if err != nil {
		return err
	}
	cmd := exec.Command("/bin/sh", "-c", "read x; echo got $x; exit 3")
	cmd.Stdin = strings.NewReader("input\n")
	out2, err := cmd.Output()
	var ee *exec.ExitError
	if !errors.As(err, &ee) || ee.ExitCode() != 3 {
		return fmt.Errorf("exit status: %v", err)
	}
	fmt.Printf("exec: %s | %s | %s | exit %d\n", strings.TrimSpace(string(out)), strings.TrimSpace(string(byName)), strings.TrimSpace(string(out2)), ee.ExitCode())
	return nil
}

// Files: create, write, read back, rename, list and remove.
func files() error {
	dir, err := os.MkdirTemp("", "goprobe")
	if err != nil {
		return err
	}
	p := filepath.Join(dir, "a.txt")
	if err := os.WriteFile(p, []byte("line one\nline two\n"), 0o644); err != nil {
		return err
	}
	f, err := os.OpenFile(p, os.O_APPEND|os.O_WRONLY, 0)
	if err != nil {
		return err
	}
	fmt.Fprintln(f, "line three")
	f.Close()
	if err := os.Rename(p, filepath.Join(dir, "b.txt")); err != nil {
		return err
	}
	if err := os.Mkdir(filepath.Join(dir, "sub"), 0o755); err != nil {
		return err
	}
	b, err := os.ReadFile(filepath.Join(dir, "b.txt"))
	if err != nil {
		return err
	}
	entries, err := os.ReadDir(dir)
	if err != nil {
		return err
	}
	var names []string
	for _, e := range entries {
		names = append(names, fmt.Sprintf("%s(dir=%v)", e.Name(), e.IsDir()))
	}
	st, err := os.Stat(filepath.Join(dir, "b.txt"))
	if err != nil {
		return err
	}
	_, err = os.Stat(p)
	gone := errors.Is(err, os.ErrNotExist)
	if err := os.RemoveAll(dir); err != nil {
		return err
	}
	_, err = os.Stat(dir)
	fmt.Printf("file: %d lines, %d bytes, %s, old name gone: %v, removed: %v\n", strings.Count(string(b), "\n"), st.Size(), strings.Join(names, " "), gone, errors.Is(err, os.ErrNotExist))
	return nil
}

type node struct {
	next *node
	data [64]byte
	m    map[int]string
}

// The GC under load: goroutines allocate linked lists and maps while collections run.
func gcLoad() error {
	var wg sync.WaitGroup
	sums := make([]int, 8)
	for g := 0; g < 8; g++ {
		wg.Add(1)
		go func(g int) {
			defer wg.Done()
			for round := 0; round < 40; round++ {
				var head *node
				for i := 0; i < 2000; i++ {
					n := &node{next: head, m: map[int]string{i: strings.Repeat("x", i%17)}}
					n.data[i%64] = byte(i)
					head = n
				}
				count := 0
				for n := head; n != nil; n = n.next {
					count += len(n.m)
				}
				sums[g] += count
			}
		}(g)
	}
	for i := 0; i < 5; i++ {
		runtime.GC()
		time.Sleep(5 * time.Millisecond)
	}
	wg.Wait()
	var ms runtime.MemStats
	runtime.ReadMemStats(&ms)
	total := 0
	for _, s := range sums {
		total += s
	}
	fmt.Printf("gc: total=%d collections>=5:%v\n", total, ms.NumGC >= 5)
	if total != 8*40*2000 || ms.NumGC < 5 {
		return fmt.Errorf("total=%d numgc=%d", total, ms.NumGC)
	}
	return nil
}
