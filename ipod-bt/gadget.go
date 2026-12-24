package main

import (
	"fmt"
	"log"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"time"

	"ipodbt/config"
	"ipodbt/iapsrv"
)

// identity is the kind of iPod the car sees on the USB port.
type identity struct {
	name   string
	params []string // of the module g_ipod_gadget
	model  iapsrv.Model
}

// identities to try, one after the other, until the car starts to talk.
// Head units have a list of models, and look for the iPod interface in
// different ways.
func identities(cfg config.Config) []identity {
	classic, iphone := iapsrv.Classic, iapsrv.IPhone4
	if cfg.ProductID != 0 {
		model := iphone
		if cfg.ProductID == 0x1261 {
			model = classic
		}
		return []identity{usbIdentity("configured", model, cfg.ProductID, "iPod", true, cfg.SwapConfigs, false)}
	}
	newer := classic // the way of cars from about 2009 to identify themselves
	newer.IDPS = true
	return []identity{
		// in every detail that a car can see like a genuine one
		usbIdentity("classic", classic, 0x1261, "iPod", true, false, false),
		usbIdentity("classic-idps", newer, 0x1261, "iPod", true, false, false),
		usbIdentity("iphone4", iphone, 0x1297, "iPhone", true, false, false),
		usbIdentity("classic-only", newer, 0x1261, "iPod", false, false, true),
		usbIdentity("touch4-swapped", iphone, 0x129e, "iPod", false, true, false),
	}
}

func usbIdentity(name string, model iapsrv.Model, id uint16, product string, high, swap, only bool) identity {
	flag := map[bool]string{true: "1", false: "0"}
	s := "00000000" + serial()
	return identity{name, []string{
		fmt.Sprintf("product_id=%#04x", id),
		"product=" + product,
		"serial=000A2700" + s[len(s)-8:],
		"swap_configs=" + flag[swap],
		"only_ipod=" + flag[only],
		"high_speed=" + flag[high],
	}, model}
}

// preferred moves the identity that worked the last time to the front.
func preferred(ids []identity, name string) []identity {
	for i, id := range ids {
		if id.name == name {
			out := []identity{id}
			out = append(out, ids[:i]...)
			return append(out, ids[i+1:]...)
		}
	}
	return ids
}

// loadGadget needs /dev/iap0 to be closed.
func loadGadget(id identity) {
	if _, err := os.Stat("/sys/module/g_ipod_gadget"); err == nil {
		if out, err := exec.Command("modprobe", "-r", "g_ipod_gadget").CombinedOutput(); err != nil {
			log.Printf("usb: unloading the gadget: %v %s", err, out)
			return
		}
	}
	log.Printf("usb: this is a %q: %s", id.name, strings.Join(id.params, " "))
	args := append([]string{"g_ipod_gadget"}, id.params...)
	if out, err := exec.Command("modprobe", args...).CombinedOutput(); err != nil {
		log.Printf("usb: loading the gadget: %v %s", err, out)
	}
}

// udcAttr reads an attribute of the USB port, e.g. its state.
func udcAttr(name string) string {
	files, _ := filepath.Glob("/sys/class/udc/*/" + name)
	for _, f := range files {
		if b, err := os.ReadFile(f); err == nil {
			return strings.TrimSpace(string(b))
		}
	}
	return "not attached"
}

// patience decides when a car is not interested in what we pretend to be.
type patience struct {
	limit   time.Duration
	since   time.Time // when the car appeared, or was last heard
	greeted bool
	greet   time.Time // when it was first heard
	spoke   bool      // it accepted us, no need to look any further
}

// heard gives a car that talks more time, but not forever.
func (p *patience) heard(now time.Time) {
	if !p.greeted {
		p.greeted, p.greet = true, now
	}
	if now.Sub(p.greet) < time.Minute {
		p.since = now
	}
}

// expired gets the state of the port several times per second.
func (p *patience) expired(state string, now time.Time) bool {
	if state == "not attached" {
		p.greeted = false
	}
	if p.spoke || state == "not attached" {
		p.since = time.Time{}
		return false
	}
	if p.since.IsZero() {
		p.since = now
	}
	return now.Sub(p.since) >= p.limit
}

// patienceFor gives every identity 20 seconds, and more after two rounds, in
// case the car is just slow.
func patienceFor(try, identities int) time.Duration {
	if identities < 2 {
		return 1 << 62
	}
	if try < 2*identities {
		return 20 * time.Second
	}
	return time.Minute
}
