// Package bt drives bluetoothd: it makes the adapter a connectable audio
// sink, takes care of pairing and reconnecting, and mirrors the state of the
// phone's media player.
package bt

import (
	"context"
	"log"
	"os"
	"path/filepath"
	"strings"
	"sync/atomic"
	"time"

	"github.com/godbus/dbus/v5"
	"golang.org/x/sys/unix"

	"ipodbt/player"
)

const (
	busName      = "org.bluez"
	ifaceAdapter = "org.bluez.Adapter1"
	ifaceDevice  = "org.bluez.Device1"
	ifacePlayer  = "org.bluez.MediaPlayer1"
	ifaceControl = "org.bluez.MediaControl1"
	ifaceProps   = "org.freedesktop.DBus.Properties"
	ifaceObjMgr  = "org.freedesktop.DBus.ObjectManager"

	uuidSink   = "0000110b-0000-1000-8000-00805f9b34fb"
	uuidSource = "0000110a-0000-1000-8000-00805f9b34fb"
)

type Options struct {
	Name         string
	Pin          string // empty for Secure Simple Pairing
	Discoverable string // idle, always, never
	AutoConnect  bool
	LastFile     string // remembers the last connected phone
	Debug        bool

	// for tests
	Dial            func() (*dbus.Conn, error)
	SetupController func(index uint16, pin bool) error
}

type props map[string]dbus.Variant
type object map[string]props // interface -> properties

type Manager struct {
	opts    Options
	out     chan player.State
	actions chan player.Action

	conn       *dbus.Conn
	objects    map[dbus.ObjectPath]object
	adapter    dbus.ObjectPath
	ready      bool // adapter set up
	current    dbus.ObjectPath
	posAt      time.Time
	pos        time.Duration
	last       player.State
	remembered dbus.ObjectPath
	setupErr   string

	connecting  bool
	connectDone chan bool // true: the phone is there, but does not want us
	nextConnect time.Time
	attempts    int
	pairing     atomic.Int64                  // time of the last request for the PIN
	active      atomic.Value                  // dbus.ObjectPath of the phone that is connected, or ""
	arrived     map[dbus.ObjectPath]time.Time // when each device has connected
	upSince     time.Time                     // when the last connection was made
}

func New(opts Options) *Manager {
	if opts.Dial == nil {
		opts.Dial = func() (*dbus.Conn, error) { return dbus.ConnectSystemBus() }
	}
	if opts.SetupController == nil {
		opts.SetupController = setupController
	}
	m := &Manager{
		opts:        opts,
		out:         make(chan player.State, 1),
		actions:     make(chan player.Action, 16),
		connectDone: make(chan bool, 1),
	}
	m.active.Store(dbus.ObjectPath(""))
	return m
}

// States delivers the most recent state, intermediate ones may be skipped.
func (m *Manager) States() <-chan player.State { return m.out }

// Do implements player.Controls
func (m *Manager) Do(a player.Action) {
	select {
	case m.actions <- a:
	default:
		log.Printf("bt: too many actions, dropped %v", a)
	}
}

// Run never returns. It survives restarts of bluetoothd and dbus-daemon.
func (m *Manager) Run() {
	var lastErr string
	for {
		start := time.Now()
		err := m.session()
		if msg := err.Error(); msg != lastErr || time.Since(start) > time.Minute {
			log.Printf("bt: %v", err)
			lastErr = msg
		}
		time.Sleep(200 * time.Millisecond)
	}
}

func (m *Manager) session() error {
	conn, err := m.opts.Dial()
	if err != nil {
		return err
	}
	defer conn.Close()

	m.conn = conn
	m.objects = map[dbus.ObjectPath]object{}
	m.arrived = map[dbus.ObjectPath]time.Time{}
	m.adapter, m.ready, m.current = "", false, ""
	m.connecting = false
	m.nextConnect, m.attempts = time.Now(), 0
	defer m.publish()

	signals := make(chan *dbus.Signal, 256)
	conn.Signal(signals)
	if err := conn.AddMatchSignal(dbus.WithMatchSender(busName)); err != nil {
		return err
	}
	if err := conn.AddMatchSignal(dbus.WithMatchInterface("org.freedesktop.DBus"),
		dbus.WithMatchMember("NameOwnerChanged"), dbus.WithMatchArg(0, busName)); err != nil {
		return err
	}

	m.load() // bluetoothd may well not be running yet
	m.update()

	ticker := time.NewTicker(time.Second)
	defer ticker.Stop()
	for {
		select {
		case sig, ok := <-signals:
			if !ok {
				m.objects = nil
				return errDisconnected
			}
			if sig.Name == "org.freedesktop.DBus.NameOwnerChanged" {
				if len(sig.Body) == 3 && sig.Body[2] == "" {
					m.objects = nil
					return errBluezGone
				}
				m.load()
				m.update()
				continue
			}
			m.signal(sig)
		case a := <-m.actions:
			m.act(a)
		case refused := <-m.connectDone:
			m.connecting = false
			if refused {
				m.attempts = hungUp
			}
			m.nextConnect = time.Now().Add(connectPause(m.attempts))
		case <-ticker.C:
			m.tick()
		}
		m.update()
	}
}

// load fetches the objects that already exist.
func (m *Manager) load() {
	ctx, cancel := context.WithTimeout(context.Background(), callTimeout)
	defer cancel()
	var objects map[dbus.ObjectPath]map[string]map[string]dbus.Variant
	err := m.conn.Object(busName, "/").CallWithContext(ctx, ifaceObjMgr+".GetManagedObjects",
		dbus.FlagNoAutoStart).Store(&objects)
	if err != nil {
		return
	}
	for path, ifaces := range objects {
		m.added(path, ifaces)
	}
}

type constError string

func (e constError) Error() string { return string(e) }

const (
	errDisconnected = constError("lost the connection to dbus")
	errBluezGone    = constError("bluetoothd stopped")
)

func (m *Manager) added(path dbus.ObjectPath, ifaces map[string]map[string]dbus.Variant) {
	obj := m.objects[path]
	if obj == nil {
		obj = object{}
		m.objects[path] = obj
	}
	for iface, p := range ifaces {
		obj[iface] = p
	}
}

func (m *Manager) signal(sig *dbus.Signal) {
	switch sig.Name {
	case ifaceObjMgr + ".InterfacesAdded":
		var path dbus.ObjectPath
		var ifaces map[string]map[string]dbus.Variant
		if dbus.Store(sig.Body, &path, &ifaces) == nil {
			m.added(path, ifaces)
		}
	case ifaceObjMgr + ".InterfacesRemoved":
		var path dbus.ObjectPath
		var ifaces []string
		if dbus.Store(sig.Body, &path, &ifaces) != nil {
			return
		}
		for _, iface := range ifaces {
			delete(m.objects[path], iface)
			if iface == ifaceAdapter && path == m.adapter {
				m.adapter, m.ready = "", false
			}
		}
		if len(m.objects[path]) == 0 {
			delete(m.objects, path)
		}
	case ifaceProps + ".PropertiesChanged":
		var iface string
		var changed map[string]dbus.Variant
		var invalidated []string
		if dbus.Store(sig.Body, &iface, &changed, &invalidated) != nil {
			return
		}
		m.changed(sig.Path, iface, changed)
	}
}

func (m *Manager) changed(path dbus.ObjectPath, iface string, changed map[string]dbus.Variant) {
	obj := m.objects[path]
	if obj == nil || obj[iface] == nil {
		return
	}
	for k, v := range changed {
		obj[iface][k] = v
	}
	if m.opts.Debug {
		log.Printf("bt: %s %s %v", path, iface, changed)
	}

	switch iface {
	case ifaceDevice:
		if v, ok := changed["Paired"]; ok && v.Value() == true {
			log.Printf("bt: %s is paired", m.deviceName(path))
			m.pairing.Store(0)
			m.set(path, ifaceDevice, "Trusted", true)
			// The power is going to be cut, not shut down
			time.AfterFunc(2*time.Second, unix.Sync)
		}
		if v, ok := changed["Connected"]; ok {
			if v.Value() == true {
				log.Printf("bt: %s connected", m.deviceName(path))
				m.upSince = time.Now()
			} else {
				log.Printf("bt: %s disconnected", m.deviceName(path))
				// A phone that has forgotten us hangs up at once. Then leave the
				// radio to its next attempt to pair.
				if time.Since(m.upSince) > 10*time.Second {
					m.nextConnect, m.attempts = time.Now().Add(5*time.Second), 0
				} else if m.attempts > 0 {
					m.nextConnect, m.attempts = time.Now().Add(connectPause(hungUp)), hungUp
				}
			}
		}
	case ifacePlayer:
		if path != m.current {
			return
		}
		if v, ok := changed["Position"]; ok {
			m.setPosition(v)
		} else if _, status := changed["Status"]; status {
			m.fetchPosition()
		} else if _, track := changed["Track"]; track {
			m.fetchPosition()
		}
	}
}

func (m *Manager) setPosition(v dbus.Variant) {
	if ms, ok := v.Value().(uint32); ok && ms != 0xffffffff {
		m.pos, m.posAt = time.Duration(ms)*time.Millisecond, time.Now()
	}
}

func (m *Manager) fetchPosition() {
	v, err := m.get(m.current, ifacePlayer, "Position")
	if err == nil {
		m.setPosition(v)
	}
}

const callTimeout = 3 * time.Second

func (m *Manager) get(path dbus.ObjectPath, iface, prop string) (v dbus.Variant, err error) {
	ctx, cancel := context.WithTimeout(context.Background(), callTimeout)
	defer cancel()
	err = m.conn.Object(busName, path).CallWithContext(ctx, ifaceProps+".Get", 0, iface, prop).Store(&v)
	return v, err
}

func (m *Manager) set(path dbus.ObjectPath, iface, prop string, value interface{}) error {
	ctx, cancel := context.WithTimeout(context.Background(), callTimeout)
	defer cancel()
	err := m.conn.Object(busName, path).CallWithContext(ctx, ifaceProps+".Set", 0,
		iface, prop, dbus.MakeVariant(value)).Err
	if err != nil {
		log.Printf("bt: setting %s of %s: %v", prop, path, err)
	}
	return err
}

func (p props) str(key string) string {
	s, _ := p[key].Value().(string)
	return s
}

func (p props) bool(key string) bool {
	b, _ := p[key].Value().(bool)
	return b
}

func (p props) strings(key string) []string {
	s, _ := p[key].Value().([]string)
	return s
}

func (m *Manager) deviceName(path dbus.ObjectPath) string {
	if name := m.objects[path][ifaceDevice].str("Alias"); name != "" {
		return name
	}
	return addr(path)
}

// addr extracts the address from /org/bluez/hci0/dev_11_22_33_44_55_66
func addr(path dbus.ObjectPath) string {
	_, dev, _ := strings.Cut(string(path), "/dev_")
	dev, _, _ = strings.Cut(dev, "/")
	return strings.ReplaceAll(dev, "_", ":")
}

// update brings everything in line with the known objects.
func (m *Manager) update() {
	changed := m.updateActive()
	if m.adapter == "" {
		for path, obj := range m.objects {
			if obj[ifaceAdapter] != nil {
				m.adapter = path
			}
		}
	}
	// At once: the kernel lets new phones in without asking the agent
	if changed && m.ready {
		m.updateVisibility()
	}
	m.selectPlayer()
	m.publish()
}

func (m *Manager) tick() {
	if m.adapter == "" {
		return
	}
	if !m.ready {
		if err := m.setupAdapter(); err != nil {
			if err.Error() != m.setupErr {
				m.setupErr = err.Error()
				log.Printf("bt: setting up the adapter: %v", err)
			}
			return
		}
		m.ready = true
	}
	m.updateVisibility()
	m.autoConnect()

	// extrapolation drifts, and seeking on the phone is not always reported
	if m.current != "" && m.last.Status == player.Playing && time.Since(m.posAt) > 5*time.Second {
		m.fetchPosition()
	}
}

func (m *Manager) setupAdapter() error {
	unblockRfkill()

	var index uint16
	for _, c := range strings.TrimPrefix(filepath.Base(string(m.adapter)), "hci") {
		index = index*10 + uint16(c-'0')
	}

	// bluetoothd may have switched it on already. Then the controller has
	// data for phones that search (EIR) with the name of the computer in it,
	// and the kernel does not touch that any more once SSP is off. Switching
	// the controller off clears it.
	if m.objects[m.adapter][ifaceAdapter].bool("Powered") {
		if err := m.set(m.adapter, ifaceAdapter, "Powered", false); err != nil {
			return err
		}
	}
	if err := m.opts.SetupController(index, m.opts.Pin != ""); err != nil {
		return err
	}

	a := &agent{pin: m.opts.Pin, allowed: m.mayPair, busy: func() { m.pairing.Store(time.Now().UnixNano()) }}
	if err := m.conn.Export(a, agentPath, "org.bluez.Agent1"); err != nil {
		return err
	}
	mgr := m.conn.Object(busName, "/org/bluez")
	err := mgr.Call("org.bluez.AgentManager1.RegisterAgent", 0, agentPath, a.capability()).Err
	if e, ok := err.(dbus.Error); err != nil && !(ok && e.Name == "org.bluez.Error.AlreadyExists") {
		return err
	}
	if err := mgr.Call("org.bluez.AgentManager1.RequestDefaultAgent", 0, agentPath).Err; err != nil {
		return err
	}

	for _, p := range []struct {
		name  string
		value interface{}
	}{
		{"Alias", m.opts.Name},
		{"Powered", true},
		{"PairableTimeout", uint32(0)},
		{"DiscoverableTimeout", uint32(0)},
		{"Pairable", true},
	} {
		if err := m.set(m.adapter, ifaceAdapter, p.name, p.value); err != nil {
			return err
		}
	}
	log.Printf("bt: %q is up, address %s", m.opts.Name, m.objects[m.adapter][ifaceAdapter].str("Address"))
	return nil
}

func (m *Manager) hasSink() bool {
	for _, uuid := range m.objects[m.adapter][ifaceAdapter].strings("UUIDs") {
		if uuid == uuidSink {
			return true
		}
	}
	return false
}

func (m *Manager) connected() bool {
	for _, obj := range m.objects {
		if obj[ifaceDevice].bool("Connected") {
			return true
		}
	}
	return false
}

// mayPair is called from other goroutines. Known phones do not need to pair to
// connect, so this is only about new ones.
func (m *Manager) mayPair(dev dbus.ObjectPath) bool {
	active := m.active.Load().(dbus.ObjectPath)
	return active == "" || active == dev
}

// updateActive notes which phone is connected. One that is still pairing does
// not count, otherwise it would lock itself out. That can also be one that is
// known, but has forgotten us. So wait until it is there for audio, or stays.
func (m *Manager) updateActive() (changed bool) {
	active := m.active.Load().(dbus.ObjectPath)
	is := func(path dbus.ObjectPath) bool {
		dev := m.objects[path][ifaceDevice]
		if !dev.bool("Connected") {
			delete(m.arrived, path)
			return false
		}
		if m.arrived[path].IsZero() {
			m.arrived[path] = time.Now()
		}
		return dev.bool("Paired") &&
			(m.objects[path][ifaceControl].bool("Connected") || time.Since(m.arrived[path]) > 4*time.Second)
	}
	if active != "" && is(active) {
		return false
	}
	before := active
	active = ""
	for path := range m.objects {
		if is(path) {
			active = path
		}
	}
	m.active.Store(active)
	return active != before
}

func (m *Manager) updateVisibility() {
	var want bool
	switch m.opts.Discoverable {
	case "always":
		want = true
	case "idle":
		want = !m.connected()
	}
	// The kernel refuses to pair while this is off, before anybody is asked
	pairable := m.active.Load().(dbus.ObjectPath) == ""
	if have := m.objects[m.adapter][ifaceAdapter].bool("Pairable"); have != pairable {
		if m.set(m.adapter, ifaceAdapter, "Pairable", pairable) == nil {
			m.objects[m.adapter][ifaceAdapter]["Pairable"] = dbus.MakeVariant(pairable)
			log.Printf("bt: open for new phones: %v", pairable)
		}
	}

	// Phones remember what a device can do when they pair, so stay
	// invisible until the audio sink is registered.
	want = want && m.hasSink()
	if have := m.objects[m.adapter][ifaceAdapter].bool("Discoverable"); have != want {
		if m.set(m.adapter, ifaceAdapter, "Discoverable", want) == nil {
			m.objects[m.adapter][ifaceAdapter]["Discoverable"] = dbus.MakeVariant(want)
			log.Printf("bt: discoverable: %v", want)
		}
	}
}

// autoConnect goes through the paired phones, the last used one first.
// hungUp is a number of attempts for which connectPause is long
const hungUp = 100

// connectPause is the time between two calls. A call to a phone that is not
// there takes some seconds, in which hardly anybody else gets through: no other
// phone, and no WiFi.
func connectPause(attempts int) time.Duration {
	switch {
	case attempts <= 3: // just started, the phone is probably in the car
		return 4 * time.Second
	case attempts <= 12:
		return 15 * time.Second
	}
	return 40 * time.Second
}

func (m *Manager) autoConnect() {
	if time.Since(time.Unix(0, m.pairing.Load())) < 30*time.Second {
		return // somebody is typing the PIN
	}
	if !m.opts.AutoConnect || m.connecting || !m.hasSink() || time.Now().Before(m.nextConnect) || m.connected() {
		return
	}
	last, _ := os.ReadFile(m.opts.LastFile)
	var paired []dbus.ObjectPath
	for path, obj := range m.objects {
		if !obj[ifaceDevice].bool("Paired") {
			continue
		}
		source := false
		for _, uuid := range obj[ifaceDevice].strings("UUIDs") {
			source = source || uuid == uuidSource
		}
		if !source {
			continue
		}
		if addr(path) == strings.TrimSpace(string(last)) {
			paired = append([]dbus.ObjectPath{path}, paired...)
		} else {
			paired = append(paired, path)
		}
	}
	if len(paired) == 0 {
		return
	}

	target := paired[m.attempts%len(paired)]
	m.attempts++
	m.connecting = true
	obj, done := m.conn.Object(busName, target), m.connectDone
	name := m.deviceName(target)
	go func() {
		ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
		defer cancel()
		err := obj.CallWithContext(ctx, ifaceDevice+".Connect", 0).Err
		if err != nil && m.opts.Debug {
			log.Printf("bt: connecting to %s: %v", name, err)
		}
		select {
		case done <- err != nil && !strings.Contains(err.Error(), "page-timeout"):
		default:
		}
	}()
}

// selectPlayer picks the player to show: the current one unless another one is
// playing while it is not.
func (m *Manager) selectPlayer() {
	usable := func(path dbus.ObjectPath) bool {
		return m.objects[path][ifacePlayer] != nil
	}
	playing := func(path dbus.ObjectPath) bool {
		return m.objects[path][ifacePlayer].str("Status") == "playing"
	}
	best := m.current
	if best != "" && !usable(best) {
		best = ""
	}
	for path := range m.objects {
		if usable(path) && (best == "" || playing(path) && !playing(best)) {
			best = path
		}
	}
	if best != m.current {
		m.current = best
		m.pos, m.posAt = 0, time.Now()
		if best != "" {
			m.fetchPosition()
		}
	}
}

func (m *Manager) publish() {
	if m.opts.LastFile != "" {
		m.remember()
	}
	st := m.snapshot()
	if st == m.last {
		return
	}
	if st.Track != m.last.Track && st.Track != (player.Track{}) {
		log.Printf("bt: track %q by %q from %q, %v", st.Track.Title, st.Track.Artist,
			st.Track.Album, st.Track.Duration.Round(time.Second))
	}
	if st.Status != m.last.Status {
		log.Printf("bt: %v", st.Status)
	}
	m.last = st
	select {
	case <-m.out:
	default:
	}
	m.out <- st
}

// remember stores the address of the phone in use for the next start.
func (m *Manager) remember() {
	for path, obj := range m.objects {
		if !obj[ifaceDevice].bool("Connected") || !obj[ifaceDevice].bool("Paired") {
			continue
		}
		if m.remembered == path {
			return
		}
		m.remembered = path
		if old, _ := os.ReadFile(m.opts.LastFile); string(old) == addr(path) {
			return
		}
		tmp := m.opts.LastFile + ".tmp"
		err := os.MkdirAll(filepath.Dir(tmp), 0o755)
		if err == nil {
			err = os.WriteFile(tmp, []byte(addr(path)), 0o644)
		}
		if err == nil {
			err = os.Rename(tmp, m.opts.LastFile)
		}
		if err != nil {
			log.Printf("bt: %v", err)
		}
		return
	}
}

func (m *Manager) snapshot() player.State {
	var st player.State
	for path, obj := range m.objects {
		if obj[ifaceDevice].bool("Connected") {
			st.Connected = true
			if st.Device == "" || strings.HasPrefix(string(m.current), string(path)+"/") {
				st.Device = m.deviceName(path)
			}
		}
	}
	p := m.objects[m.current][ifacePlayer]
	if !st.Connected || p == nil {
		return st
	}

	switch p.str("Status") {
	case "playing", "forward-seek", "reverse-seek":
		st.Status = player.Playing
	case "paused":
		st.Status = player.Paused
	}
	st.Shuffle = p.str("Shuffle") != "" && p.str("Shuffle") != "off"
	switch p.str("Repeat") {
	case "singletrack":
		st.Repeat = player.RepeatOne
	case "alltracks", "group":
		st.Repeat = player.RepeatAll
	}
	if t, ok := p["Track"].Value().(map[string]dbus.Variant); ok {
		track := props(t)
		st.Track = player.Track{
			Title:  track.str("Title"),
			Artist: track.str("Artist"),
			Album:  track.str("Album"),
			Genre:  track.str("Genre"),
		}
		// -1 is what some phones say when they mean unknown
		if ms, ok := track["Duration"].Value().(uint32); ok && ms != 0xffffffff {
			st.Track.Duration = time.Duration(ms) * time.Millisecond
		}
	}
	st.Position, st.PositionAt = m.pos, m.posAt
	return st
}

func (m *Manager) act(a player.Action) {
	path, iface := m.current, ifacePlayer
	if path == "" {
		// no metadata, but the buttons may still work
		for p, obj := range m.objects {
			if obj[ifaceControl] != nil && obj[ifaceDevice].bool("Connected") {
				path, iface = p, ifaceControl
			}
		}
	}
	if path == "" {
		log.Printf("bt: no player to %v", a)
		return
	}

	method, prop, value := "", "", ""
	switch a {
	case player.Play:
		method = "Play"
	case player.Pause:
		method = "Pause"
	case player.Stop:
		method = "Stop"
	case player.Next:
		method = "Next"
	case player.Previous:
		method = "Previous"
	case player.FastForward:
		method = "FastForward"
	case player.Rewind:
		method = "Rewind"
	case player.ShuffleOn:
		prop, value = "Shuffle", "alltracks"
	case player.ShuffleOff:
		prop, value = "Shuffle", "off"
	case player.SetRepeatOff:
		prop, value = "Repeat", "off"
	case player.SetRepeatOne:
		prop, value = "Repeat", "singletrack"
	case player.SetRepeatAll:
		prop, value = "Repeat", "alltracks"
	}
	if prop != "" {
		// not every phone lets itself be told
		if _, ok := m.objects[path][iface][prop]; ok {
			m.set(path, iface, prop, value)
		}
		return
	}
	ctx, cancel := context.WithTimeout(context.Background(), callTimeout)
	defer cancel()
	if err := m.conn.Object(busName, path).CallWithContext(ctx, iface+"."+method, 0).Err; err != nil {
		log.Printf("bt: %v: %v", a, err)
	}
}

// unblockRfkill lifts the soft block Raspberry Pi OS ships with.
func unblockRfkill() {
	dirs, _ := filepath.Glob("/sys/class/rfkill/rfkill*")
	for _, dir := range dirs {
		if typ, _ := os.ReadFile(dir + "/type"); strings.TrimSpace(string(typ)) != "bluetooth" {
			continue
		}
		if soft, _ := os.ReadFile(dir + "/soft"); strings.TrimSpace(string(soft)) == "1" {
			if err := os.WriteFile(dir+"/soft", []byte("0"), 0); err != nil {
				log.Printf("bt: rfkill: %v", err)
			}
			time.Sleep(200 * time.Millisecond)
		}
	}
}
