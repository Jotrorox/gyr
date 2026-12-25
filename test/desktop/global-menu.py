"""Private AppMenu registrar and DBusMenu client for global-menu.gyr."""
import os
import subprocess
import sys
import tempfile
import time

from gi.repository import Gio, GLib

REG = "com.canonical.AppMenu.Registrar"
PATH = "/com/canonical/AppMenu/Registrar"
MENU = "com.canonical.dbusmenu"
DBUS = "org.freedesktop.DBus"
spec = Gio.DBusNodeInfo.new_for_xml(f"""<node>
  <interface name="{REG}">
    <method name="RegisterWindow"><arg type="u"/><arg type="o"/></method>
    <method name="UnregisterWindow"><arg type="u"/></method>
  </interface>
</node>""")
bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
registrations = []
removed = []
updates = []
addresses = os.getenv("GYR_MENU_LOG")


def registrar(connection, sender, path, interface, method, params, invocation):
    if method == "RegisterWindow":
        xid, obj = params.unpack()
        registrations.append((sender, xid, obj))
    else:
        removed.append((sender, params.unpack()[0]))
    invocation.return_value(GLib.Variant("()", ()))


def call(dest, path, interface, method, sig, args):
    return bus.call_sync(dest, path, interface, method, GLib.Variant(sig, args),
                         None, Gio.DBusCallFlags.NONE, 3000, None).unpack()


def claim():
    assert call(DBUS, "/org/freedesktop/DBus", DBUS, "RequestName",
                "(su)", (REG, 4)) == (1,)


def release():
    assert call(DBUS, "/org/freedesktop/DBus", DBUS, "ReleaseName",
                "(s)", (REG,)) == (1,)


def compositor_updates():
    # Wayland exports the address through a surface request. There must be
    # no attempt to register a synthetic XID with the D-Bus registrar.
    with open(addresses, encoding="utf-8") as stream:
        lines = stream.read().split("\n")[:-1]
    while len(registrations) + len(removed) < len(lines):
        surface, service, obj = lines[len(registrations) + len(removed)].split()
        if service == "release":
            assert len(removed) + 1 == len(registrations)
            removed.append((registrations[-1][0], int(surface)))
        else:
            assert len(removed) == len(registrations)
            registrations.append((service, int(surface), obj))


def check(probe, output):
    context = GLib.MainContext.default()

    def log():
        return os.pread(output.fileno(), 16384, 0).decode(errors="replace")

    def wait_for(what, condition):
        until = time.monotonic() + 6
        while time.monotonic() < until:
            while context.pending():
                context.iteration(False)
            if addresses:
                compositor_updates()
            if condition():
                return
            time.sleep(0.01)
        raise AssertionError(f"waiting for {what}, rc={probe.poll()}, "
                             f"registrations={registrations}, log={log()}")

    wait_for("registration and shortcut", lambda: "shortcut 1" in log() and registrations)
    assert len(registrations) == 1
    sender, xid, obj = registrations[0]
    assert xid and obj.startswith("/MenuBar/")

    def request(method, sig, *args, interface=MENU):
        return call(sender, obj, interface, method, sig, args)

    xml, = request("Introspect", "()", interface=DBUS + ".Introspectable")
    assert Gio.DBusNodeInfo.new_for_xml(xml).lookup_interface(MENU)
    props, = request("GetAll", "(s)", MENU, interface=DBUS + ".Properties")
    assert props["Version"] == 3 and props["Status"] == "normal"
    version, = request("Get", "(ss)", MENU, "Version", interface=DBUS + ".Properties")
    assert version == 3
    revision, root = request("GetLayout", "(iias)", 0, -1, [])
    assert revision == 4 and root[0] == 0
    file, view = root[2]
    assert file[1]["label"] == "File" and file[1]["children-display"] == "submenu"
    assert view[1]["label"] == "View"
    first, separator, recent = file[2]
    assert first[1]["shortcut"] == [["Control", "O"]]
    assert separator[1]["type"] == "separator"
    assert recent[1]["label"] == "Open__Recent"
    assert request("GetLayout", "(iias)", 0, 1, ["label"])[1][2] == [
        (file[0], {"label": "File"}, []), (view[0], {"label": "View"}, [])]
    assert request("GetLayout", "(iias)", first[0], 0, ["label"])[1] == (
        first[0], {"label": "Open"}, [])
    assert request("GetProperty", "(is)", first[0], "enabled") == (True,)
    group, = request("GetGroupProperties", "(aias)", [first[0], recent[0]], ["label"])
    assert group == [(first[0], {"label": "Open"}), (recent[0], {"label": "Open__Recent"})]
    assert request("AboutToShow", "(i)", file[0]) == (False,)
    assert request("AboutToShowGroup", "(ai)", [file[0], 999]) == ([], [999])
    bus.signal_subscribe(sender, MENU, "LayoutUpdated", obj, None,
                         Gio.DBusSignalFlags.NONE,
                         lambda c, s, p, i, m, args: updates.append(args.unpack()))
    data = GLib.Variant("i", 0)
    errors, = request("EventGroup", "(a(isvu))",
                      [(first[0], "hovered", data, 0),
                       (separator[0], "clicked", data, 0),
                       (recent[0], "clicked", data, 0),
                       (999, "clicked", data, 0)])
    assert errors == [separator[0], 999]
    wait_for("click and layout update", lambda: "click 1" in log() and updates)
    assert updates == [(revision + 1, 0)]
    revision2, group = request("GetLayout", "(iias)", view[0], 1, ["label"])
    assert revision2 == revision + 1 and group[2][-1][1] == {"label": "New"}
    release()
    wait_for("fallback", lambda: "fallback" in log())
    claim()
    wait_for("second registration", lambda: "native 2" in log() and len(registrations) == 2)
    assert registrations == [(sender, xid, obj)] * 2
    assert request("Event", "(isvu)", view[2][0][0], "clicked", data, 0) == ()
    wait_for("unregistration", lambda: len(removed) == (2 if addresses else 1) and probe.poll() is not None)
    assert removed == [(sender, xid)] * (2 if addresses else 1) and probe.returncode == 0
    assert log().splitlines() == ["native 1", "shortcut 1", "click 1", "fallback",
                                  "native 2", "closed"], log()
    backend = "Wayland appmenu" if addresses else "X11"
    print(backend, "registration, DBusMenu layout, activation, restart and removal OK")


bus.register_object(PATH, spec.interfaces[0], registrar, None, None)
claim()
with tempfile.TemporaryFile() as output:
    process = subprocess.Popen([sys.argv[1]], stdout=output)
    try:
        check(process, output)
    finally:
        if process.poll() is None:
            process.kill()
        process.wait(timeout=3)
