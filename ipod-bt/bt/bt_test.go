package bt

import (
	"bufio"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/godbus/dbus/v5"

	"ipodbt/player"
)

const (
	hci   = dbus.ObjectPath("/org/bluez/hci0")
	phone = hci + "/dev_11_22_33_44_55_66"
	plr   = phone + "/player0"
)

// bluez is a minimal bluetoothd
type bluez struct {
	t    *testing.T
	conn *dbus.Conn

	mu      sync.Mutex
	objects map[dbus.ObjectPath]map[string]map[string]dbus.Variant
	calls   chan string
	agent   dbus.Sender
}

func v(x interface{}) dbus.Variant { return dbus.MakeVariant(x) }

type objProps struct {
	b    *bluez
	path dbus.ObjectPath
}

func (p objProps) Get(iface, name string) (dbus.Variant, *dbus.Error) {
	p.b.mu.Lock()
	defer p.b.mu.Unlock()
	return p.b.objects[p.path][iface][name], nil
}

func (p objProps) Set(iface, name string, value dbus.Variant) *dbus.Error {
	p.b.change(p.path, iface, map[string]dbus.Variant{name: value})
	p.b.calls <- "Set " + name + " " + value.String()
	return nil
}

func (b *bluez) GetManagedObjects() (map[dbus.ObjectPath]map[string]map[string]dbus.Variant, *dbus.Error) {
	b.mu.Lock()
	defer b.mu.Unlock()
	return b.objects, nil
}

func (b *bluez) RegisterAgent(sender dbus.Sender, path dbus.ObjectPath, capability string) *dbus.Error {
	b.agent = sender
	return nil
}
func (b *bluez) RequestDefaultAgent(path dbus.ObjectPath) *dbus.Error { return nil }

type methods struct {
	b    *bluez
	path dbus.ObjectPath
}

func (m methods) Play() *dbus.Error     { m.b.calls <- "Play"; return nil }
func (m methods) Pause() *dbus.Error    { m.b.calls <- "Pause"; return nil }
func (m methods) Next() *dbus.Error     { m.b.calls <- "Next"; return nil }
func (m methods) Previous() *dbus.Error { m.b.calls <- "Previous"; return nil }
func (m methods) Connect() *dbus.Error  { m.b.calls <- "Connect " + string(m.path); return nil }

func (b *bluez) change(path dbus.ObjectPath, iface string, p map[string]dbus.Variant) {
	b.mu.Lock()
	for k, val := range p {
		b.objects[path][iface][k] = val
	}
	b.mu.Unlock()
	b.conn.Emit(path, ifaceProps+".PropertiesChanged", iface, p, []string{})
}

func (b *bluez) add(path dbus.ObjectPath, ifaces map[string]map[string]dbus.Variant) {
	b.mu.Lock()
	b.objects[path] = ifaces
	b.mu.Unlock()
	b.conn.Export(objProps{b, path}, path, ifaceProps)
	for iface := range ifaces {
		b.conn.Export(methods{b, path}, path, iface)
	}
	b.conn.Emit("/", ifaceObjMgr+".InterfacesAdded", path, ifaces)
}

func (b *bluez) remove(path dbus.ObjectPath) {
	b.mu.Lock()
	var ifaces []string
	for iface := range b.objects[path] {
		ifaces = append(ifaces, iface)
	}
	delete(b.objects, path)
	b.mu.Unlock()
	b.conn.Emit("/", ifaceObjMgr+".InterfacesRemoved", path, ifaces)
}

func (b *bluez) expect(want string) {
	b.t.Helper()
	deadline := time.After(5 * time.Second)
	for {
		select {
		case got := <-b.calls:
			if got == want {
				return
			}
		case <-deadline:
			b.t.Fatalf("no %q", want)
		}
	}
}

func startBus(t *testing.T) string {
	cmd := exec.Command("dbus-daemon", "--session", "--nofork", "--print-address")
	out, err := cmd.StdoutPipe()
	if err != nil {
		t.Fatal(err)
	}
	if err := cmd.Start(); err != nil {
		t.Skip(err)
	}
	t.Cleanup(func() { cmd.Process.Kill(); cmd.Wait() })
	line, err := bufio.NewReader(out).ReadString('\n')
	if err != nil {
		t.Fatal(err)
	}
	return strings.TrimSpace(line)
}

func startBluez(t *testing.T, address string) *bluez {
	conn, err := dbus.Connect(address)
	if err != nil {
		t.Fatal(err)
	}
	b := &bluez{t: t, conn: conn, calls: make(chan string, 100),
		objects: map[dbus.ObjectPath]map[string]map[string]dbus.Variant{}}
	conn.Export(b, "/", ifaceObjMgr)
	conn.Export(b, "/org/bluez", "org.bluez.AgentManager1")
	b.add(hci, map[string]map[string]dbus.Variant{ifaceAdapter: {
		"Address": v("AA:BB:CC:DD:EE:FF"), "Powered": v(false), "Discoverable": v(false),
		"UUIDs": v([]string{}),
	}})
	if _, err := conn.RequestName(busName, 0); err != nil {
		t.Fatal(err)
	}
	return b
}

func waitState(t *testing.T, m *Manager, what string, ok func(player.State) bool) player.State {
	t.Helper()
	deadline := time.After(5 * time.Second)
	var st player.State
	for {
		select {
		case st = <-m.States():
			if ok(st) {
				return st
			}
		case <-deadline:
			t.Fatalf("%s: last state %+v", what, st)
		}
	}
}

func track(title string) dbus.Variant {
	return v(map[string]dbus.Variant{"Title": v(title), "Artist": v("Artist"),
		"Album": v("Album"), "Duration": v(uint32(180000))})
}

func TestManager(t *testing.T) {
	address := startBus(t)
	lastFile := filepath.Join(t.TempDir(), "state", "last")
	setup := make(chan bool, 10)
	m := New(Options{
		Name: "ipod-bt", Pin: "0000", Discoverable: "idle", AutoConnect: true, LastFile: lastFile,
		Dial:            func() (*dbus.Conn, error) { return dbus.Connect(address) },
		SetupController: func(index uint16, pin bool) error { setup <- pin; return nil },
	})
	// started before bluetoothd, as on a real boot
	go m.Run()
	time.Sleep(300 * time.Millisecond)
	b := startBluez(t, address)

	b.expect(`Set Alias "ipod-bt"`)
	b.expect("Set Powered true")
	if !<-setup {
		t.Error("PIN mode was not selected")
	}

	// only visible once the audio sink is there
	select {
	case c := <-b.calls:
		for ; c != ""; c = <-b.calls {
			if strings.HasPrefix(c, "Set Discoverable ") {
				t.Fatal("discoverable too early")
			}
			if c == "Set Pairable true" {
				break
			}
		}
	case <-time.After(3 * time.Second):
		t.Fatal("not pairable")
	}
	b.change(hci, ifaceAdapter, map[string]dbus.Variant{"UUIDs": v([]string{uuidSink})})
	b.expect("Set Discoverable true")

	// pairing
	b.add(phone, map[string]map[string]dbus.Variant{
		ifaceDevice: {"Alias": v("Phone"), "Paired": v(false), "Connected": v(true),
			"UUIDs": v([]string{uuidSource})},
		ifaceControl: {"Connected": v(true)},
	})
	agent := b.conn.Object(string(b.agent), agentPath)
	var pin string
	if err := agent.Call("org.bluez.Agent1.RequestPinCode", 0, phone).Store(&pin); err != nil || pin != "0000" {
		t.Errorf("pin %q, %v", pin, err)
	}
	if err := agent.Call("org.bluez.Agent1.RequestConfirmation", 0, phone, uint32(1)).Err; err == nil {
		t.Error("pairing without the PIN was accepted")
	}
	b.change(phone, ifaceDevice, map[string]dbus.Variant{"Paired": v(true)})
	b.expect("Set Trusted true")
	b.expect("Set Discoverable false")

	// buttons without a player
	m.Do(player.Next)
	b.expect("Next")

	// metadata
	b.add(plr, map[string]map[string]dbus.Variant{ifacePlayer: {
		"Status": v("paused"), "Track": track("One"), "Position": v(uint32(5000)),
		"Shuffle": v("off"), "Repeat": v("alltracks"),
	}})
	st := waitState(t, m, "player", func(st player.State) bool { return st.Track.Title == "One" })
	if !st.Connected || st.Device != "Phone" || st.Status != player.Paused || st.Track.Artist != "Artist" ||
		st.Track.Duration != 3*time.Minute || st.Position != 5*time.Second || st.Repeat != player.RepeatAll {
		t.Errorf("%+v", st)
	}
	b.change(plr, ifacePlayer, map[string]dbus.Variant{"Status": v("playing")})
	waitState(t, m, "playing", func(st player.State) bool { return st.Status == player.Playing })
	b.change(plr, ifacePlayer, map[string]dbus.Variant{"Track": track("Two"), "Position": v(uint32(0))})
	waitState(t, m, "track", func(st player.State) bool { return st.Track.Title == "Two" && st.Position == 0 })

	m.Do(player.Pause)
	b.expect("Pause")
	m.Do(player.ShuffleOn)
	b.expect(`Set Shuffle "alltracks"`)
	if got, _ := os.ReadFile(lastFile); string(got) != "11:22:33:44:55:66" {
		t.Errorf("last device %q", got)
	}

	// the phone goes away
	b.remove(plr)
	b.change(phone, ifaceDevice, map[string]dbus.Variant{"Connected": v(false)})
	waitState(t, m, "disconnected", func(st player.State) bool { return !st.Connected && st.Track.Title == "" })
	b.expect("Set Discoverable true")

	// bluetoothd restarts; the phone is paired, so call it
	b.conn.Close()
	b = startBluez(t, address)
	b.add(phone, map[string]map[string]dbus.Variant{ifaceDevice: {
		"Alias": v("Phone"), "Paired": v(true), "Connected": v(false), "UUIDs": v([]string{uuidSource})}})
	b.expect("Set Powered true")
	b.change(hci, ifaceAdapter, map[string]dbus.Variant{"UUIDs": v([]string{uuidSink})})
	b.expect("Connect " + string(phone))
}

// Without a PIN anybody may pair, but only while nobody is connected.
func TestOpenPairing(t *testing.T) {
	address := startBus(t)
	m := New(Options{Name: "ipod-bt", Discoverable: "idle",
		Dial: func() (*dbus.Conn, error) { return dbus.Connect(address) },
		SetupController: func(index uint16, pin bool) error {
			if pin {
				t.Error("PIN mode was selected")
			}
			return nil
		}})
	b := startBluez(t, address)
	go m.Run()
	b.change(hci, ifaceAdapter, map[string]dbus.Variant{"UUIDs": v([]string{uuidSink})})
	b.expect("Set Discoverable true")
	if a := (&agent{}); a.capability() != "NoInputNoOutput" {
		t.Error(a.capability())
	}

	const other = hci + "/dev_AA_AA_AA_AA_AA_AA"
	pair := func(dev dbus.ObjectPath) error {
		return b.conn.Object(string(b.agent), agentPath).Call("org.bluez.Agent1.RequestAuthorization", 0, dev).Err
	}
	unpaired := func(alias string) map[string]map[string]dbus.Variant {
		return map[string]map[string]dbus.Variant{ifaceDevice: {"Alias": v(alias), "Paired": v(false),
			"Connected": v(true), "UUIDs": v([]string{uuidSource})}, ifaceControl: {"Connected": v(false)}}
	}

	// being connected for the pairing itself must not lock a phone out
	b.add(phone, unpaired("Phone"))
	time.Sleep(200 * time.Millisecond)
	if err := pair(phone); err != nil {
		t.Errorf("nobody is connected, but: %v", err)
	}
	b.change(phone, ifaceDevice, map[string]dbus.Variant{"Paired": v(true)})
	// known, but it may have forgotten us and be here to pair again
	time.Sleep(200 * time.Millisecond)
	if m.active.Load().(dbus.ObjectPath) != "" {
		t.Error("counts as connected before the audio is")
	}
	b.change(phone, ifaceControl, map[string]dbus.Variant{"Connected": v(true)})
	b.expect("Set Pairable false")

	b.add(other, unpaired("Other"))
	time.Sleep(200 * time.Millisecond)
	if pair(other) == nil {
		t.Error("another phone could pair while one is connected")
	}
	if err := pair(phone); err != nil {
		t.Errorf("the connected phone itself was refused: %v", err)
	}
	b.change(other, ifaceDevice, map[string]dbus.Variant{"Connected": v(false)})

	b.change(phone, ifaceDevice, map[string]dbus.Variant{"Connected": v(false)})
	b.expect("Set Pairable true")
	if err := pair(other); err != nil {
		t.Errorf("refused after the phone has left: %v", err)
	}
}
