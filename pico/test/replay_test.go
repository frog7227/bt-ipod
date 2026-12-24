// Copied to ../ipod-bt/iapsrv by compare.sh: plays a script to the Go version.
package iapsrv

import (
	"bufio"
	"encoding/hex"
	"fmt"
	"os"
	"strconv"
	"strings"
	"testing"
	"time"

	"ipodbt/player"
)

type printer struct{ w *bufio.Writer }

func (p printer) Do(a player.Action) { fmt.Fprintf(p.w, "  ! %v\n", a) }

func TestReplay(t *testing.T) {
	in, err := os.Open(os.Getenv("REPLAY"))
	if err != nil {
		t.Skip("no script")
	}
	out, _ := os.Create(os.Getenv("REPLAY") + ".go.out")
	w := bufio.NewWriter(out)
	now := time.Unix(1000, 0)
	s := New(Options{Name: "ipod-bt", Serial: "123"}, printer{w}, func(f []byte) error {
		fmt.Fprintf(w, "  > %x\n", f)
		return nil
	})
	s.now = func() time.Time { return now }
	s.SetModel(Classic)
	sc := bufio.NewScanner(in)
	sc.Buffer(nil, 1<<20)
	num := func(s string) int { n, _ := strconv.Atoi(s); return n }
	for sc.Scan() {
		l := sc.Text()
		fmt.Fprintln(w, l)
		switch l[0] {
		case 'T':
			now = now.Add(time.Duration(num(l[2:])) * time.Millisecond)
			s.Tick()
		case 'R':
			s.Reset()
		case 'F':
			b, _ := hex.DecodeString(l[2:])
			s.HandleFrame(b)
		case 'S':
			f := strings.Split(l, "|")
			s.SetState(player.State{Connected: f[1] == "1", Device: f[2], Status: player.Status(num(f[3])),
				Track: player.Track{Title: f[4], Artist: f[5], Album: f[6], Genre: f[7], Duration: time.Duration(num(f[8])) * time.Millisecond},
				Shuffle: f[9] == "1", Repeat: player.Repeat(num(f[10])), Position: time.Duration(num(f[11])) * time.Millisecond, PositionAt: now})
		}
	}
	w.Flush()
	out.Close()
}
