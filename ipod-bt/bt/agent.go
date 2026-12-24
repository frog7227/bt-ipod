package bt

import (
	"log"

	"github.com/godbus/dbus/v5"
)

const agentPath = dbus.ObjectPath("/ipodbt/agent")

var errRejected = dbus.NewError("org.bluez.Error.Rejected", nil)

// agent implements org.bluez.Agent1
type agent struct {
	// allowed tells whether a device may pair now
	allowed func(dev dbus.ObjectPath) bool
	pin     string // empty: Secure Simple Pairing without confirmation
	busy    func() // called when somebody pairs
}

func (a *agent) capability() string {
	if a.pin == "" {
		return "NoInputNoOutput"
	}
	return "KeyboardDisplay"
}

func (a *agent) RequestPinCode(dev dbus.ObjectPath) (string, *dbus.Error) {
	if a.pin == "" {
		return "", errRejected
	}
	if a.occupied(dev) {
		return "", errRejected
	}
	log.Printf("bt: %s is pairing", addr(dev))
	a.busy()
	return a.pin, nil
}

// With a PIN configured nobody may get around it, so everything that belongs
// to Secure Simple Pairing is refused.
func (a *agent) ssp(dev dbus.ObjectPath) *dbus.Error {
	if a.pin != "" {
		log.Printf("bt: refused %s, it tried to pair without the PIN", addr(dev))
		return errRejected
	}
	if a.occupied(dev) {
		return errRejected
	}
	log.Printf("bt: %s is pairing", addr(dev))
	a.busy()
	return nil
}

// occupied refuses everybody else while a phone is connected.
func (a *agent) occupied(dev dbus.ObjectPath) bool {
	if a.allowed(dev) {
		return false
	}
	log.Printf("bt: refused to pair with %s, another phone is connected", addr(dev))
	return true
}

func (a *agent) RequestConfirmation(dev dbus.ObjectPath, passkey uint32) *dbus.Error {
	return a.ssp(dev)
}

func (a *agent) RequestAuthorization(dev dbus.ObjectPath) *dbus.Error { return a.ssp(dev) }

func (a *agent) RequestPasskey(dev dbus.ObjectPath) (uint32, *dbus.Error) { return 0, errRejected }

func (a *agent) DisplayPinCode(dev dbus.ObjectPath, pin string) *dbus.Error { return nil }

func (a *agent) DisplayPasskey(dev dbus.ObjectPath, passkey uint32, entered uint16) *dbus.Error {
	return nil
}

// AuthorizeService is only asked for devices that are paired but not trusted
func (a *agent) AuthorizeService(dev dbus.ObjectPath, uuid string) *dbus.Error { return nil }

func (a *agent) Cancel() *dbus.Error  { return nil }
func (a *agent) Release() *dbus.Error { return nil }
