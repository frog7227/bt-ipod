package main

import (
	"fmt"
	"os"
	"path/filepath"
	"sort"
	"time"
)

const (
	logLimit = 2 << 20 // bytes per file; the beginning is the interesting part
	logKeep  = 12      // files
)

// logFile writes in the background: an SD card can take a second for a write,
// and the car does not wait that long for its answers.
type logFile struct {
	f    *os.File
	left int
	ch   chan []byte
}

func openLog(path string) (*logFile, error) {
	f, err := os.Create(path)
	if err != nil {
		return nil, err
	}
	l := &logFile{f: f, left: logLimit, ch: make(chan []byte, 4096)}
	go l.run()
	return l, nil
}

// openLogDir starts a new numbered file, there is no clock to name it after.
func openLogDir(dir string) (*logFile, error) {
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return nil, err
	}
	old, _ := filepath.Glob(filepath.Join(dir, "ipod-bt-*.log"))
	sort.Strings(old)
	next := 1
	if len(old) > 0 {
		fmt.Sscanf(filepath.Base(old[len(old)-1]), "ipod-bt-%d.log", &next)
		next++
	}
	for ; len(old) >= logKeep; old = old[1:] {
		os.Remove(old[0])
	}
	return openLog(filepath.Join(dir, fmt.Sprintf("ipod-bt-%05d.log", next)))
}

func (l *logFile) Write(p []byte) (int, error) {
	select {
	case l.ch <- append([]byte(nil), p...):
	default: // rather a gap than a delay
	}
	return len(p), nil
}

func (l *logFile) run() {
	// The power may be cut at any time, so get it onto the card soon
	dirty := false
	tick := time.NewTicker(time.Second)
	for {
		select {
		case p := <-l.ch:
			if l.left <= 0 {
				continue
			}
			if l.left -= len(p); l.left <= 0 {
				p = []byte("log is full\n")
			}
			l.f.Write(p)
			dirty = true
		case <-tick.C:
			if dirty {
				l.f.Sync()
				dirty = false
			}
		}
	}
}
