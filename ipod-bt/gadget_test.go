package main

import (
	"os"
	"path/filepath"
	"testing"
	"time"

	"ipodbt/config"
)

func TestIdentities(t *testing.T) {
	ids := identities(config.Default())
	if len(ids) < 3 || ids[0].name != "classic" {
		t.Fatalf("%v", ids)
	}
	got := preferred(ids, "iphone4")
	if got[0].name != "iphone4" || got[1].name != "classic" || len(got) != len(ids) {
		t.Errorf("preferred: %v", got)
	}
	if ids[0].name != "classic" || ids[2].name != "iphone4" {
		t.Errorf("the original list was changed: %v", ids)
	}
	if got := preferred(ids, "gone"); got[0].name != "classic" {
		t.Errorf("unknown: %v", got)
	}
	cfg := config.Default()
	cfg.ProductID, cfg.SwapConfigs = 0x1265, true
	ids = identities(cfg)
	if len(ids) != 1 || ids[0].params[0] != "product_id=0x1265" || ids[0].params[3] != "swap_configs=1" {
		t.Errorf("%v", ids)
	}
}

func TestPatience(t *testing.T) {
	t0 := time.Now()
	at := func(s int) time.Time { return t0.Add(time.Duration(s) * time.Second) }
	p := patience{limit: 20 * time.Second}
	if p.expired("not attached", at(0)) || p.expired("not attached", at(100)) {
		t.Error("switched without a car")
	}
	if p.expired("configured", at(101)) || p.expired("suspended", at(120)) {
		t.Error("too early")
	}
	if !p.expired("configured", at(121)) {
		t.Error("never gives up")
	}
	if p.expired("not attached", at(122)) || p.expired("default", at(123)) {
		t.Error("a new car did not get its full time")
	}
	p.spoke = true
	if p.expired("configured", at(500)) {
		t.Error("switched although the car talks to us")
	}
}

func TestParseKmsg(t *testing.T) {
	got, ok := parseKmsg([]byte("6,339,5140900,-;ipod-gadget: host: bus reset\n SUBSYSTEM=x\n"))
	if !ok || got != "[5.140900] ipod-gadget: host: bus reset" {
		t.Errorf("%q", got)
	}
	if got, _ := parseKmsg([]byte("6,1,12,-;x\n")); got != "[0.000012] x" {
		t.Errorf("%q", got)
	}
	if _, ok := parseKmsg([]byte("garbage")); ok {
		t.Error("accepted garbage")
	}
}

func TestLogDir(t *testing.T) {
	dir := t.TempDir()
	for i := 0; i < logKeep+3; i++ {
		l, err := openLogDir(dir)
		if err != nil {
			t.Fatal(err)
		}
		l.Write([]byte("hello\n"))
	}
	files, _ := filepath.Glob(dir + "/*.log")
	if len(files) != logKeep || filepath.Base(files[len(files)-1]) != "ipod-bt-00015.log" {
		t.Errorf("%v", files)
	}
	for i := 0; i < 100; i++ {
		if b, _ := os.ReadFile(files[len(files)-1]); string(b) == "hello\n" {
			return
		}
		time.Sleep(10 * time.Millisecond)
	}
	t.Error("nothing was written")
}

// a car that greets us, but never gets further
func TestPatienceGreeting(t *testing.T) {
	t0 := time.Now()
	at := func(s int) time.Time { return t0.Add(time.Duration(s) * time.Second) }
	p := patience{limit: 20 * time.Second}
	p.expired("configured", at(0))
	p.heard(at(15))
	if p.expired("configured", at(34)) || !p.expired("configured", at(35)) {
		t.Error("should wait 20 s after the last sign of life")
	}
	for s := 15; s < 200; s++ {
		p.heard(at(s))
		if p.expired("configured", at(s)) {
			if s < 90 || s > 100 {
				t.Errorf("gave up after %d s", s)
			}
			return
		}
	}
	t.Error("greets forever")
}
