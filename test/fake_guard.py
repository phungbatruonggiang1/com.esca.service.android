#!/usr/bin/env python3
"""Guard1 whose level follows file argv[1]."""
import sys
import dbus, dbus.mainloop.glib, dbus.service
from gi.repository import GLib
dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.SessionBus(); name = dbus.service.BusName("vn.sparc.esca.Guard1", bus)
class G(dbus.service.Object):
    level = 0
    @dbus.service.method("vn.sparc.esca.Guard1", out_signature="uas")
    def GetLevel(self): return dbus.UInt32(G.level), dbus.Array([], signature="s")
    @dbus.service.signal("vn.sparc.esca.Guard1", signature="uuas")
    def LevelChanged(self, l, p, r): pass
g = G(bus, "/vn/sparc/esca/Guard1")
def poll():
    try: w = int(open(sys.argv[1]).read())
    except (OSError, ValueError): return True
    if w != G.level:
        p, G.level = G.level, w
        g.LevelChanged(dbus.UInt32(w), dbus.UInt32(p), dbus.Array(["t"], signature="s"))
    return True
GLib.timeout_add(100, poll); print("ready", flush=True); GLib.MainLoop().run()
