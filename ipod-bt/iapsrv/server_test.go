package iapsrv

import (
	"bytes"
	"encoding/hex"
	"strings"
	"testing"
	"time"

	ipod "ipodbt/iap"
	"ipodbt/player"
)

// car is the other end of the cable.
type car struct {
	t       *testing.T
	srv     *Server
	now     time.Time
	sent    [][]byte
	actions []player.Action
}

func (c *car) Do(a player.Action) { c.actions = append(c.actions, a) }

func newCar(t *testing.T) *car {
	c := &car{t: t, now: time.Unix(1000, 0)}
	c.srv = New(Options{Name: "ipod-bt", Serial: "123"}, c, func(frame []byte) error {
		r := ipod.NewPacketReader(frame)
		for {
			pkt, err := r.ReadPacket()
			if err != nil {
				return nil
			}
			c.sent = append(c.sent, append([]byte(nil), pkt...))
		}
	})
	c.srv.now = func() time.Time { return c.now }
	return c
}

func unhex(s string) []byte {
	b, err := hex.DecodeString(strings.ReplaceAll(s, " ", ""))
	if err != nil {
		panic(err)
	}
	return b
}

// send transmits a packet and returns the replies.
func (c *car) send(pkt string) []string {
	w := ipod.NewPacketWriter()
	w.WritePacket(unhex(pkt))
	c.srv.HandleFrame(w.Bytes())
	return c.received()
}

func (c *car) received() (out []string) {
	for _, pkt := range c.sent {
		out = append(out, hex.EncodeToString(pkt))
	}
	c.sent = nil
	return out
}

func (c *car) expect(what string, got []string, want ...string) {
	c.t.Helper()
	for i := range want {
		want[i] = strings.ReplaceAll(want[i], " ", "")
	}
	if strings.Join(got, "\n") != strings.Join(want, "\n") {
		c.t.Errorf("%s:\n got %q\nwant %q", what, got, want)
	}
}

func (c *car) expectActions(what string, want ...player.Action) {
	c.t.Helper()
	if len(c.actions) != len(want) {
		c.t.Errorf("%s: got %v, want %v", what, c.actions, want)
	} else {
		for i := range want {
			if c.actions[i] != want[i] {
				c.t.Errorf("%s: got %v, want %v", what, c.actions, want)
			}
		}
	}
	c.actions = nil
}

func (c *car) song(title string) player.State {
	return player.State{
		Connected: true, Device: "Phone", Status: player.Playing,
		Track:    player.Track{Title: title, Artist: "Artist", Album: "Album", Duration: 200 * time.Second},
		Position: 10 * time.Second, PositionAt: c.now,
	}
}

func str(s string) string { return hex.EncodeToString(append([]byte(s), 0)) }

func TestExtendedTrackInfo(t *testing.T) {
	c := newCar(t)
	c.expect("title without a phone", c.send("04 0020 00000000"), "04 0021"+str("ipod-bt"))
	c.srv.SetState(c.song("Söng"))
	c.expect("title", c.send("04 0020 00000001"), "04 0021"+str("Söng"))
	c.expect("artist", c.send("04 0022 00000001"), "04 0023"+str("Artist"))
	c.expect("album", c.send("04 0024 00000001"), "04 0025"+str("Album"))
	c.now = c.now.Add(2500 * time.Millisecond)
	// 200000 ms long, at 12500 ms, playing
	c.expect("play status", c.send("04 001c"), "04 001d 00030d40 000030d4 01")
	c.expect("index", c.send("04 001e"), "04 001f 00000001")
	c.expect("caps", c.send("04 000c 00 00000001 0000"), "04 000d 00 00000000 00030d40 0000")
	c.expect("genre", c.send("04 000c 05 00000001 0000"), "04 000d 05 00")
}

func TestDisplayRemoteStrings(t *testing.T) {
	// upstream sent these empty
	c := newCar(t)
	c.srv.SetState(c.song("Song"))
	c.expect("title", c.send("03 12 05 00000001 0000"), "03 13 05"+str("Song"))
	c.expect("artist", c.send("03 12 02 00000001 0000"), "03 13 02"+str("Artist"))
	c.expect("album", c.send("03 12 03 00000001 0000"), "03 13 03"+str("Album"))
	c.expect("status", c.send("03 0f"), "03 10 01 00000001 00030d40 00002710")
}

func TestTransactionIDs(t *testing.T) {
	c := newCar(t)
	c.expect("StartIDPS", c.send("00 38 0001"), "00 02 0001 00 38")
	c.srv.SetState(c.song("Song"))
	c.expect("title", c.send("04 0020 0007 00000001"), "04 0021 0007"+str("Song"))
	c.expect("enable notifications", c.send("04 0026 0008 0000000f"), "04 0001 0008 00 0026")
	c.srv.SetState(c.song("Other"))
	c.expect("track change", c.received(), "04 0027 0001 01 00000001")
}

func TestExtendedNotifications(t *testing.T) {
	c := newCar(t)
	st := c.song("One")
	c.srv.SetState(st)
	c.expect("nothing unless asked for", c.received())
	c.expect("enable", c.send("04 0026 01"), "04 0001 00 0026")

	c.now = c.now.Add(time.Second)
	c.srv.Tick()
	c.expect("position", c.received(), "04 0027 04 00002af8")
	c.srv.Tick()
	c.expect("not more often than twice per second", c.received())

	st = c.song("Two")
	c.srv.SetState(st)
	c.expect("track", c.received(), "04 0027 01 00000001")

	c.expect("enable extended", c.send("04 0026 00000002"), "04 0001 00 0026")
	st.Status, st.Position = player.Paused, 11*time.Second
	c.srv.SetState(st)
	c.expect("paused", c.received(), "04 0027 06 0b")
	st.Status = player.Playing
	c.srv.SetState(st)
	c.expect("playing", c.received(), "04 0027 06 0a")

	c.srv.Reset()
	c.srv.SetState(c.song("Three"))
	c.expect("a new car starts from scratch", c.received())
}

func TestDisplayNotifications(t *testing.T) {
	c := newCar(t)
	st := c.song("One")
	c.srv.SetState(st)
	c.expect("enable", c.send("03 08 0000000a"), "03 00 00 08")
	st.Track.Title = "Two"
	st.Status = player.Paused
	c.srv.SetState(st)
	c.expect("track and status", c.received(), "03 09 01 00000001", "03 09 03 02")
	got := c.send("03 0a")
	if len(got) != 1 || got[0][:4] != "030b" || unhex(got[0])[5]&0x0a != 0x0a {
		t.Errorf("event status: %q", got)
	}
	c.expect("event status is cleared", c.send("03 0a"), "03 0b 00000000")
}

func TestIndexStays(t *testing.T) {
	c := newCar(t)
	c.srv.SetState(c.song("One"))
	c.send("04 0026 00000104")
	for _, title := range []string{"Two", "Three"} {
		c.send("04 0029 04")
		c.srv.SetState(c.song(title))
		c.expect("told about "+title, c.received(), "04 0027 01 00000001",
			"04 0027 0a"+hex.EncodeToString(trackUID(c.srv.state.Track)))
	}
	st := c.song("Three")
	st.Track.Duration += time.Millisecond // phones correct it a little
	c.srv.SetState(st)
	c.expect("same song", c.received())
}

func TestPlayControl(t *testing.T) {
	c := newCar(t)
	st := c.song("One")
	c.srv.SetState(st)
	c.expect("ack", c.send("04 0029 01"), "04 0001 00 0029")
	c.expectActions("toggle while playing", player.Pause)
	st.Status = player.Paused
	c.srv.SetState(st)
	c.send("04 0029 01")
	c.expectActions("toggle while paused", player.Play)
	c.send("04 0029 03")
	c.expectActions("next", player.Next)
	c.send("04 0029 0a")
	c.expectActions("play", player.Play)
	c.send("04 0029 0b")
	c.expectActions("pause", player.Pause)
	c.send("04 0029 05")
	c.send("04 0029 07")
	c.expectActions("seek", player.FastForward, player.Play)
	c.expect("nonsense", c.send("04 0029 77"), "04 0001 04 0029")
	c.expectActions("nonsense")
}

func TestSelectTrack(t *testing.T) {
	c := newCar(t)
	c.srv.SetState(c.song("One"))
	c.send("04 0037 00000002")
	c.expectActions("one after", player.Next)
	c.send("04 0037 00000000")
	c.expectActions("one before", player.Previous)
	c.send("03 11 00000002")
	c.expectActions("display remote", player.Next)

	// what head units do when they connect must not skip
	c.send("04 0016")
	c.send("04 0017 01 00000000")
	c.send("04 0028 00000000")
	c.expectActions("play the first playlist while playing")
}

func TestSimpleRemote(t *testing.T) {
	c := newCar(t)
	st := c.song("One")
	c.srv.SetState(st)
	for i := 0; i < 5; i++ { // held
		c.expect("no reply", c.send("02 00 08"))
	}
	c.send("02 00 00")
	c.expectActions("one press", player.Next)
	c.send("02 00 10")
	c.send("02 00 00")
	c.send("02 00 01")
	c.expectActions("previous, play/pause", player.Previous, player.Pause)

	// the release got lost
	c.now = c.now.Add(2 * time.Second)
	c.srv.Tick()
	c.send("02 00 01")
	c.expectActions("pressed again", player.Pause)
	c.send("02 00 00")

	c.send("02 00 00 01")
	c.send("02 00 00 02")
	c.expectActions("discrete play and pause", player.Play, player.Pause)
	c.send("02 00 00 00 10")
	c.send("02 00 00")
	c.expectActions("fast forward", player.FastForward, player.Play)
}

func TestDatabase(t *testing.T) {
	c := newCar(t)
	c.srv.SetState(c.song("One"))
	c.expect("playlists", c.send("04 0018 01"), "04 0019 00000002")
	c.expect("names", c.send("04 001a 01 00000000 ffffffff"),
		"04 001b 00000000"+str("ipod-bt"), "04 001b 00000001"+str("Bluetooth"))
	c.expect("second row", c.send("04 001a 05 00000001 00000001"), "04 001b 00000001"+str("Next song"))
	c.expect("out of range", c.send("04 001a 05 00002000 00000001"), "04 0001 04 001a")
	c.expect("all tracks", c.send("04 001a 05 00000000 000003e8"), "04 001b 00000000"+str("Current song"),
		"04 001b 00000001"+str("Next song"), "04 001b 00000002"+str("Previous song"))
}

func TestAuthenticationStartsAudio(t *testing.T) {
	c := newCar(t)
	c.expect("identify", c.send("00 13 00000c1d 00000004 00000200"), "00 02 00 13", "00 14")
	c.expect("certificate part 1", c.send("00 15 02 00 00 01 aabb"), "00 02 00 15")
	got := c.send("00 15 02 00 01 01 ccdd")
	if len(got) != 3 || got[0] != "0a02" || got[1] != "001600" || got[2][:4] != "0017" {
		t.Errorf("certificate part 2: %q", got)
	}
	c.expect("signature", c.send("00 18 0011223344"), "00 19 00")
	c.expect("sample rates", c.send("0a 03 00007d00 0000ac44 0000bb80"),
		"0a 04 0000ac44 00000000 00000000")
}

func TestGarbage(t *testing.T) {
	c := newCar(t)
	for _, frame := range [][]byte{
		{}, {0x55}, {0x55, 0xff}, {0x55, 0x00, 0xff, 0xff, 1}, {0x55, 0x01, 0x04, 0xfb},
		{0x55, 0x02, 0x00, 0x64, 0x9a}, bytes.Repeat([]byte{0x55}, 63),
	} {
		c.srv.HandleFrame(frame)
	}
	// every command with every short payload
	for _, lingo := range []byte{0, 1, 2, 3, 4, 5, 0x0a, 0x0c, 0xff} {
		for cmd := 0; cmd < 256; cmd++ {
			for n := 0; n < 14; n++ {
				pkt := []byte{lingo}
				if lingo == 4 {
					pkt = append(pkt, 0)
				}
				pkt = append(append(pkt, byte(cmd)), make([]byte, n)...)
				w := ipod.NewPacketWriter()
				w.WritePacket(pkt)
				c.srv.HandleFrame(w.Bytes())
			}
		}
	}
}

func TestLongTitle(t *testing.T) {
	c := newCar(t)
	c.srv.SetState(c.song(strings.Repeat("ä", 400)))
	for _, req := range []string{"04 0020 00000001", "03 12 05 00000001 0000"} {
		got := c.send(req)
		if len(got) != 1 || !strings.HasSuffix(got[0], "c3a400") || len(got[0])/2 > 256 {
			t.Errorf("%s: %q", req, got)
		}
	}
}

// The replies are those of a genuine iPod classic.
func TestClassic(t *testing.T) {
	c := newCar(t)
	c.srv.SetModel(Classic)
	for _, tt := range []struct{ send, want string }{
		{"00 ee", "00 02 04 ee"},       // iAP2 greeting
		{"00 38 00 01", "00 02 04 38"}, // StartIDPS
		{"00 13 00 00 04 1d 00 00 00 02 00 00 02 00", "00 02 00 13 | 00 14"},
		{"00 09", "00 0a 01 01 02"},
		{"00 0d", "00 0e 00 13 00 00 4d 42 31 34 37 4c 4c 00"},
		{"00 0f 00", "00 10 00 01 07"},
		{"00 0f 02", "00 10 02 01 02"},
		{"00 0f 04", "00 10 04 01 0d"},
		{"00 0f 0a", "00 10 0a 01 03"},
		{"00 0f 06", "00 02 04 0f"},
		{"00 11", "00 02 04 11"},
		{"00 24", "00 25 00 00 00 00 00 00 00 01"},
		{"00 4b 00", "00 02 04 4b"},
		{"00 99", "00 02 04 99"},
	} {
		want := strings.ReplaceAll(strings.ReplaceAll(tt.want, " ", ""), "|", ",")
		if got := strings.Join(c.send(tt.send), ","); got != want {
			t.Errorf("%s: got %s, want %s", tt.send, got, want)
		}
	}
}

func TestEngaged(t *testing.T) {
	c := newCar(t)
	c.srv.SetModel(Classic)
	for _, pkt := range []string{"00 ee", "00 38 00 01", "00 13 00 00 04 1d 00 00 00 02 00 00 02 00", "00 0f 04"} {
		if c.send(pkt); c.srv.Engaged() {
			t.Errorf("engaged after %s", pkt)
		}
	}
	if c.send("00 18 01 02 03"); !c.srv.Engaged() {
		t.Error("not engaged after the authentication")
	}
	c.srv.Reset()
	if c.srv.Engaged() {
		t.Error("still engaged after a reset")
	}
}

// The requests of a 2020 Chevrolet Bolt.
func TestPBTrackInfo(t *testing.T) {
	c := newCar(t)
	c.srv.SetModel(Classic)
	c.srv.SetState(player.State{Connected: true, Status: player.Playing, Track: player.Track{
		Title: "Größe", Artist: "A", Album: "B", Genre: "G", Duration: 172023 * time.Millisecond}})
	idx := hex.EncodeToString(be32(currentTrack))
	c.received()
	want := []string{
		"040043" + idx + "00" + "00000000",
		"040043" + idx + "01" + hex.EncodeToString([]byte("Größe\x00")),
		"040043" + idx + "02" + "4100",
		"040043" + idx + "03" + "4200",
		"040043" + idx + "04" + "4700",
		"040043" + idx + "05" + "00",
		"040043" + idx + "06" + "00029ff7",
		"040043" + idx + "08" + "0000",
		"040043" + idx + "0c" + "00000000",
		"040043" + idx + "13" + "0000",
	}
	if got := c.send("04 00 42 " + idx + " 00 00 00 01 7f 11 08 00"); strings.Join(got, "\n") != strings.Join(want, "\n") {
		t.Errorf("got\n%s\nwant\n%s", strings.Join(got, "\n"), strings.Join(want, "\n"))
	}
	// the first of the list, and with the kinds that have to do with chapters
	odd := "04 00 42 00 00 00 00 00 00 00 01 ff 07 00 00"
	first := c.send(odd)
	if len(first) != 11 || first[1] != "0400430000000001"+hex.EncodeToString([]byte("Größe\x00")) || first[10] != "040043000000000a000000" {
		t.Errorf("%d packets: %v", len(first), first)
	}
	// 1.5.0 changed its answers after requests that were 5 s apart
	for i := 0; i < 10; i++ {
		c.now = c.now.Add(5 * time.Second)
		if got := c.send(odd); strings.Join(got, " ") != strings.Join(first, " ") {
			t.Errorf("asked again: %v", got)
		}
	}
	if got := c.send("04 00 42 00 00 00 00 ff ff ff ff 02 00 00 00"); len(got) != playlistLen {
		t.Errorf("all titles: %d packets", len(got))
	}
	for _, bad := range []string{"04 00 42 00 00 03 e8 00 00 00 01 7f 00 00 00", "04 00 42 00 00 00 00 00 00 00 01 00 00 00 00"} {
		if got := c.send(bad); len(got) != 1 || got[0] != "04000104"+"0042" {
			t.Errorf("%s: %v", bad, got)
		}
	}
}

// What a 2020 Bolt sends when a song is picked from the list: pause, count,
// select. The phone has not reported the pause by then.
func TestPickFromList(t *testing.T) {
	c := newCar(t)
	c.srv.SetState(c.song("One"))
	for _, tt := range []struct {
		row  string
		want []player.Action
	}{
		{"00", []player.Action{player.Pause, player.Play}},
		{"01", []player.Action{player.Pause, player.Next, player.Play}},
		{"02", []player.Action{player.Pause, player.Previous, player.Play}},
	} {
		c.send("04 0029 0b")
		c.expect("tracks", c.send("04 0018 05"), "04 0019 00000003")
		c.expect("select", c.send("04 0017 05 000000"+tt.row), "04 0001 00 0017")
		c.expectActions("row "+tt.row, tt.want...)
	}
}

func TestQuickToggles(t *testing.T) {
	c := newCar(t)
	c.srv.SetState(c.song("One"))
	c.send("04 0029 01")
	c.send("04 0029 01")
	c.expectActions("before the phone reacted", player.Pause, player.Play)
	c.now = c.now.Add(2 * time.Second)
	c.send("04 0029 01")
	c.expectActions("later", player.Pause)
	c.now = c.now.Add(2 * time.Second) // the phone did not obey
	c.send("04 0029 01")
	c.expectActions("again", player.Pause)
}

// Jumping to a position is impossible, the car must learn the real one.
func TestSeekIsCorrected(t *testing.T) {
	c := newCar(t)
	c.srv.SetState(c.song("One"))
	c.send("04 0026 00000008")
	c.srv.Tick()
	c.received()
	c.expect("refused", c.send("03 0e 00 0000a410"), "03 00 02 0e")
	c.srv.Tick()
	c.expect("position", c.received(), "04 0027 04 00002710")
}
