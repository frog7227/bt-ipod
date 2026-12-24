#!/usr/bin/env python3
"""Acts as a phone, with a real Bluetooth adapter of a Linux PC.

  sudo real-phone.py <name or address of the device to pair with> <PIN> [seconds]

Pairs, connects, publishes tracks and prints what the other side asks for.
Music is up to somebody else: bluealsad --profile=a2dp-source and
aplay -D bluealsa:DEV=<address>
"""
import os, sys, time
import dbus, dbus.service, dbus.mainloop.glib
from gi.repository import GLib

NAME, PIN = sys.argv[1], sys.argv[2]
RUN = int(sys.argv[3]) if len(sys.argv) > 3 else 60
PROPS = "org.freedesktop.DBus.Properties"
MPRIS = "org.mpris.MediaPlayer2.Player"
T0 = time.time()
TRACKS = [("Test Track %d" % i, "Artist %d" % i, "Album %d" % i, 180 + i) for i in range(1, 6)]
TRACKS[1] = ("Zweites Lied: Größe", "Künstler", "Album 2", 182)


def say(*args):
    print("%6.2f" % (time.time() - T0), *args, flush=True)


dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.SystemBus()
loop = GLib.MainLoop()


class Agent(dbus.service.Object):
    IFACE = "org.bluez.Agent1"

    @dbus.service.method(IFACE, in_signature="o", out_signature="s")
    def RequestPinCode(self, device):
        say("asked for the PIN, answering", PIN)
        return PIN

    @dbus.service.method(IFACE, in_signature="ou")
    def RequestConfirmation(self, device, passkey):
        say("asked to confirm", passkey)

    @dbus.service.method(IFACE, in_signature="o")
    def RequestAuthorization(self, device):
        say("asked to authorize pairing without a PIN")

    @dbus.service.method(IFACE, in_signature="os")
    def AuthorizeService(self, device, uuid):
        say("service", uuid)

    @dbus.service.method(IFACE)
    def Cancel(self):
        say("pairing cancelled")

    @dbus.service.method(IFACE)
    def Release(self):
        pass


class Player(dbus.service.Object):
    def __init__(self, path):
        super().__init__(bus, path)
        self.i, self.playing, self.base, self.since = 0, True, 0.0, time.time()
        self.loop, self.shuffle = os.environ.get("LOOP", "None"), False

    def position(self):
        return self.base + (time.time() - self.since if self.playing else 0)

    def props(self):
        title, artist, album, length = TRACKS[self.i]
        return dbus.Dictionary({
            "PlaybackStatus": "Playing" if self.playing else "Paused",
            "LoopStatus": self.loop, "Shuffle": dbus.Boolean(self.shuffle),
            "Position": dbus.Int64(self.position() * 1e6),
            "CanGoNext": True, "CanGoPrevious": True, "CanPlay": True,
            "CanPause": True, "CanControl": True, "Identity": "Test phone",
            "Metadata": dbus.Dictionary({
                "xesam:title": title, "xesam:album": album,
                "xesam:artist": dbus.Array([artist], signature="s"),
                "xesam:trackNumber": dbus.Int32(self.i + 1),
                "mpris:trackid": dbus.ObjectPath("/track/%d" % self.i),
                "mpris:length": dbus.Int64(length * 1000000)}, signature="sv"),
        }, signature="sv")

    def changed(self, why):
        say(why, "->", TRACKS[self.i][0], "playing" if self.playing else "paused",
            "%.1f s" % self.position())
        self.PropertiesChanged(MPRIS, self.props(), [])

    def track(self, step):
        self.i = (self.i + step) % len(TRACKS)
        self.base, self.since = 0.0, time.time()

    def play(self, on):
        self.base, self.since, self.playing = self.position(), time.time(), on

    @dbus.service.signal(PROPS, signature="sa{sv}as")
    def PropertiesChanged(self, iface, changed, invalidated):
        pass

    @dbus.service.method(PROPS, in_signature="ss", out_signature="v")
    def Get(self, iface, name):
        return self.props()[name]

    @dbus.service.method(PROPS, in_signature="s", out_signature="a{sv}")
    def GetAll(self, iface):
        return self.props()

    @dbus.service.method(PROPS, in_signature="ssv")
    def Set(self, iface, name, value):
        if name == "LoopStatus": self.loop = str(value)
        if name == "Shuffle": self.shuffle = bool(value)
        say("SET", name, value)
        self.PropertiesChanged(MPRIS, self.props(), [])

    @dbus.service.method(MPRIS)
    def Next(self):
        self.track(1); self.changed("NEXT")

    @dbus.service.method(MPRIS)
    def Previous(self):
        self.track(-1); self.changed("PREVIOUS")

    @dbus.service.method(MPRIS)
    def Play(self):
        self.play(True); self.changed("PLAY")

    @dbus.service.method(MPRIS)
    def Pause(self):
        self.play(False); self.changed("PAUSE")

    @dbus.service.method(MPRIS)
    def PlayPause(self):
        self.play(not self.playing); self.changed("PLAYPAUSE")

    @dbus.service.method(MPRIS)
    def Stop(self):
        self.play(False); self.changed("STOP")


def objects(iface):
    om = dbus.Interface(bus.get_object("org.bluez", "/"), "org.freedesktop.DBus.ObjectManager")
    return {p: i[iface] for p, i in om.GetManagedObjects().items() if iface in i}


path = next(iter(objects("org.bluez.Adapter1")))
adapter = bus.get_object("org.bluez", path)
dbus.Interface(adapter, PROPS).Set("org.bluez.Adapter1", "Powered", True)
agent = Agent(bus, "/phone/agent")
mgr = dbus.Interface(bus.get_object("org.bluez", "/org/bluez"), "org.bluez.AgentManager1")
mgr.RegisterAgent("/phone/agent", "KeyboardDisplay")
mgr.RequestDefaultAgent("/phone/agent")
player = Player("/phone/player")
dbus.Interface(adapter, "org.bluez.Media1").RegisterPlayer(
    "/phone/player", player.props(), reply_handler=lambda: say("player registered"),
    error_handler=lambda e: say("player:", e))
state = {}


def device_changed(iface, changed, _inv, path=None):
    for k in ("Connected", "Paired", "Bonded", "ServicesResolved"):
        if k in changed:
            say(k, bool(changed[k]))
    if iface == "org.bluez.MediaTransport1" and "State" in changed:
        say("audio transport", changed["State"])


bus.add_signal_receiver(device_changed, "PropertiesChanged", PROPS, "org.bluez", path_keyword="path")


def connect(dev):
    say("connecting")
    dbus.Interface(dev, PROPS).Set("org.bluez.Device1", "Trusted", True)
    dbus.Interface(dev, "org.bluez.Device1").Connect(
        reply_handler=lambda: say("CONNECTED"), error_handler=lambda e: say("connect failed:", e), timeout=40)


def search():
    for p, d in objects("org.bluez.Device1").items():
        if NAME not in (d.get("Alias"), d["Address"]):
            continue
        say("found", d["Address"], "class 0x%x" % d.get("Class", 0), "legacy pairing", bool(d["LegacyPairing"]))
        dbus.Interface(adapter, "org.bluez.Adapter1").StopDiscovery() if state.get("scan") else None
        dev = bus.get_object("org.bluez", p)
        if d["Paired"]:
            connect(dev)
        else:
            dbus.Interface(dev, "org.bluez.Device1").Pair(
                reply_handler=lambda: (say("PAIRED"), connect(dev)),
                error_handler=lambda e: (say("pairing failed:", e), loop.quit()), timeout=40)
        return False
    if not state.get("scan"):
        a = dbus.Interface(adapter, "org.bluez.Adapter1")
        a.SetDiscoveryFilter({"Transport": "bredr"})
        a.StartDiscovery()
        state["scan"] = True
        say("searching")
    return True


if search():
    GLib.timeout_add(500, search)
GLib.timeout_add_seconds(RUN, loop.quit)
loop.run()
say("end")
