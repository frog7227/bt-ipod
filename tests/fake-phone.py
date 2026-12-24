#!/usr/bin/env python3
"""A bluetoothd with a connected phone, for testing without either.

Needs python3-dbus and python3-gi. Uses DBUS_SYSTEM_BUS_ADDRESS.
"""
import dbus, dbus.service, dbus.mainloop.glib
from gi.repository import GLib

ADAPTER = "/org/bluez/hci0"
PHONE = ADAPTER + "/dev_11_22_33_44_55_66"
PLAYER = PHONE + "/player0"
PROPS = "org.freedesktop.DBus.Properties"
OBJMGR = "org.freedesktop.DBus.ObjectManager"
MP = "org.bluez.MediaPlayer1"
SONGS = ["First Song", "Zweites Lied: Größe", "Third Song"]


def track(i):
    return dbus.Dictionary({
        "Title": SONGS[i], "Artist": "Artist %d" % i, "Album": "Album %d" % i,
        "Genre": "Genre", "Duration": dbus.UInt32(180000 + i * 1000)}, signature="sv")


class Obj(dbus.service.Object):
    def __init__(self, bus, path, ifaces):
        super().__init__(bus, path)
        self.ifaces = ifaces

    @dbus.service.method(PROPS, in_signature="ss", out_signature="v")
    def Get(self, iface, name):
        return self.ifaces[iface][name]

    @dbus.service.method(PROPS, in_signature="ssv")
    def Set(self, iface, name, value):
        print("SET", name, value, flush=True)
        self.update(iface, {name: value})

    @dbus.service.signal(PROPS, signature="sa{sv}as")
    def PropertiesChanged(self, iface, changed, invalidated):
        pass

    def update(self, iface, changed):
        self.ifaces[iface].update(changed)
        self.PropertiesChanged(iface, changed, [])


class Player(Obj):
    song = 0

    def state(self, status):
        self.update(MP, {"Status": status})

    def skip(self, d):
        self.song = (self.song + d) % len(SONGS)
        self.update(MP, {"Track": track(self.song), "Position": dbus.UInt32(0)})

    @dbus.service.method(MP)
    def Play(self): print("PLAY", flush=True); self.state("playing")
    @dbus.service.method(MP)
    def Pause(self): print("PAUSE", flush=True); self.state("paused")
    @dbus.service.method(MP)
    def Next(self): print("NEXT", flush=True); self.skip(1)
    @dbus.service.method(MP)
    def Previous(self): print("PREVIOUS", flush=True); self.skip(-1)


class Root(dbus.service.Object):
    objs = {}

    @dbus.service.method(OBJMGR, out_signature="a{oa{sa{sv}}}")
    def GetManagedObjects(self):
        return {p: {i: dbus.Dictionary(d, signature="sv") for i, d in o.ifaces.items()}
                for p, o in self.objs.items()}


class Manager(dbus.service.Object):
    @dbus.service.method("org.bluez.AgentManager1", in_signature="os")
    def RegisterAgent(self, path, cap): pass
    @dbus.service.method("org.bluez.AgentManager1", in_signature="o")
    def RequestDefaultAgent(self, path): pass


dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.SystemBus()
root = Root(bus, "/")
mgr = Manager(bus, "/org/bluez")
sink = "0000110b-0000-1000-8000-00805f9b34fb"
root.objs = {
    ADAPTER: Obj(bus, ADAPTER, {"org.bluez.Adapter1": {
        "Address": "AA:BB:CC:DD:EE:FF", "Discoverable": False, "Powered": True,
        "UUIDs": dbus.Array([sink], signature="s")}}),
    PHONE: Obj(bus, PHONE, {"org.bluez.Device1": {
        "Alias": "Fake Phone", "Connected": True, "Paired": True,
        "UUIDs": dbus.Array([], signature="s")}}),
    PLAYER: Player(bus, PLAYER, {MP: {
        "Status": "playing", "Position": dbus.UInt32(5000), "Track": track(0),
        "Shuffle": "off", "Repeat": "off"}}),
}
name = dbus.service.BusName("org.bluez", bus)
GLib.MainLoop().run()
