#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Test helper for the xa plugin over xbdm (port 730). Run next to out/ (on the toolchain host).

  xa.py upload [FIRMWARE]   copy out/xa.xex, out/xa_loader.xex and the firmware to Usb0:\\Apps\\xadapter
                            (a file named xone_dongle_<pid>.bin keeps its name, others become 02fe)
  xa.py load                start the loader (it loads xa.xex as a system DLL)
  xa.py boot on|off         load xa.xex at every boot: a pluginN line in Usb0:\\launch.ini
                            (XeUnshackle's launch.xex); the old file is backed up first
  xa.py reload              build the next slot (xa<n>.xex, own base), have the running build
                            release the adapter, load the new one and hand the adapter over:
                            a new build with no reboot and no replug
  xa.py aurora              go back to Aurora
  xa.py watch [SECONDS]     follow the plugin's log, pad, headset and recovery states
  xa.py status              show the adapter, headset, audio and USB queues
  xa.py audio MODE          select auto, stereo or binaural until the next boot
  xa.py reclaim             re-enumerate the adapter held by the xa_m3 probe, so xa gets it
  xa.py pair                turn pairing on
  xa.py unload              tear down and unload the plugin (then reload without a reboot)
  xa.py hold 0|1            debug: hold a USB removal before each step (off at load)
  xa.py step                debug: run the next held removal step
  xa.py led 0|1             test: send LED commands (1) or skip them (0); read at adapter start
  xa.py reg ADDR [VALUE]    debug: read (or write) an adapter register, e.g. reg 0x238
                            (add 0x40000000 for the CFG space, as MT_VEND_TYPE_CFG)

XBOX=host[:port] is the console's address (required).
"""
import os
import struct
import sys
import time

B = "\\"
FOLDER = "Usb0:" + B + "Apps" + B + "xadapter"
HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "out")
STATES = {1: "started", 2: "resolve failed", 3: "kernel code mismatch", 4: "waiting for the adapter",
          5: "adapter added", 6: "firmware upload", 7: "re-enumerating", 8: "radio init",
          9: "running", 10: "adapter removed", 11: "failed", 12: "firmware file missing",
          13: "released to the next build", 14: "recovering the adapter"}
RECOVERY_REASONS = {0: "none", 1: "malformed wireless frames", 2: "USB input failed",
                    3: "USB output failed or stalled", 4: "USB transfer timeout", 5: "requested reset"}
STATUS_MAGIC = 0x58413336
OFF_AUDIO, OFF_DIAGNOSTICS = 228, 264
OFF_AUDIO_BUFFER = 308
OFF_AUDIO_PROFILES, OFF_AUDIO_MODE_COMMAND = 320, 332
AUDIO_PROFILES = {"auto": 0, "stereo": 1, "binaural": 2}
PACKAGED_STATUS = os.path.join(HERE, "..", "..", "dist", "xadapter", "audio-continuity", "status-address.txt")
OFF_RESET_NODE, OFF_RELEASE = 68, 224  # struct xa_status offsets (xa_plugin.c)
BUTTONS = [(1 << 2, "Menu"), (1 << 3, "View"), (1 << 4, "A"), (1 << 5, "B"), (1 << 6, "X"),
           (1 << 7, "Y"), (1 << 8, "Up"), (1 << 9, "Down"), (1 << 10, "Left"), (1 << 11, "Right"),
           (1 << 12, "LB"), (1 << 13, "RB"), (1 << 14, "LS"), (1 << 15, "RS")]


def pe_va(path, tag):
    """virtual address of the first occurrence of tag in a PE file's sections"""
    d = open(path, "rb").read()
    pe = struct.unpack_from("<I", d, 0x3C)[0]
    nsec, opt = struct.unpack_from("<H", d, pe + 6)[0], struct.unpack_from("<H", d, pe + 20)[0]
    base, at = struct.unpack_from("<I", d, pe + 24 + 28)[0], d.find(tag)
    for k in range(nsec):
        _, va, rs, ro = struct.unpack_from("<IIII", d, pe + 24 + opt + 40 * k + 8)
        if ro <= at < ro + rs:
            return base + va + at - ro
    raise SystemExit(f"{tag} not found in {path}")


class Xbdm:
    def __init__(self):
        if not os.environ.get("XBOX"):
            raise SystemExit("set XBOX=host[:port] to the console's address")
        host, _, port = os.environ["XBOX"].partition(":")
        import socket
        self.s = socket.create_connection((host, int(port or 730)), timeout=10)
        self.f = self.s.makefile("rb")
        self.f.readline()

    def cmd(self, c):
        self.s.sendall(c.encode() + b"\r\n")
        st = self.f.readline().decode(errors="replace").strip()
        lines = []
        if st.startswith("202"):
            while True:
                raw = self.f.readline()
                if not raw:
                    raise ConnectionError("XBDM closed a multiline response")
                line = raw.decode(errors="replace").strip()
                if line == ".":
                    break
                lines.append(line)
        return st, lines

    def mem(self, addr, n):
        st, lines = self.cmd(f"getmem addr=0x{addr:08x} length=0x{n:x}")
        h = "".join(lines)
        return None if not h or "?" in h else bytes.fromhex(h)

    def u32s(self, addr, n):
        b = self.mem(addr, 4 * n)
        return struct.unpack(f">{n}I", b) if b is not None and len(b) == 4 * n else None

    def setu32(self, addr, value):
        return self.cmd(f"setmem addr=0x{addr:08x} data={value:08x}")[0]

    def sendfile(self, name, data):
        self.s.sendall(f'sendfile name="{name}" length=0x{len(data):x}\r\n'.encode())
        st = self.f.readline().decode().strip()
        if not st.startswith("204"):
            return st
        self.s.sendall(data)
        return self.f.readline().decode().strip()

    def getfile(self, name):
        self.s.sendall(f'getfile name="{name}"\r\n'.encode())
        st = self.f.readline().decode().strip()
        if not st.startswith("203"):
            raise SystemExit(f"getfile {name}: {st}")
        n = struct.unpack("<I", self.f.read(4))[0]
        return self.f.read(n)

    def modules(self):
        return [l.split()[0].split("=")[1].strip('"').lower() for l in self.cmd("modules")[1]]


LAUNCH_INI = "Usb0:" + B + "launch.ini"
BOOT_PATH = "Usb:" + B + "Apps" + B + "xadapter" + B + "xa.xex"


def boot(on):
    """add (or remove) the plugin as a launch.ini boot plugin, in the first free pluginN slot;
    the original is backed up next to it and in out/ first"""
    old = Xbdm().getfile(LAUNCH_INI)
    lines = old.decode("latin-1").split("\n")
    ours = [i for i, l in enumerate(lines)
            if l.strip().lower().startswith("plugin") and l.split("=", 1)[-1].strip().lower() == BOOT_PATH.lower()]
    if on and ours:
        print(f"already a boot plugin: {lines[ours[0]].strip()}")
        return
    if not on and not ours:
        print("not a boot plugin")
        return
    if on:
        free = [i for i, l in enumerate(lines) if l.strip().lower().startswith("plugin") and "=" in l
                and not l.split("=", 1)[1].strip()]
        if not free:
            raise SystemExit("no free pluginN slot in launch.ini")
        key = lines[free[0]].split("=", 1)[0]
        lines[free[0]] = f"{key}= {BOOT_PATH}" + ("\r" if lines[free[0]].endswith("\r") else "")
    else:
        for i in ours:
            key = lines[i].split("=", 1)[0]
            lines[i] = f"{key}= " + ("\r" if lines[i].endswith("\r") else "")
    stamp = time.strftime("%Y%m%d-%H%M%S")
    open(os.path.join(OUT, f"launch.ini.{stamp}.bak"), "wb").write(old)
    print("backup", Xbdm().sendfile(f"{LAUNCH_INI}.xa-{stamp}.bak", old))
    new = "\n".join(lines).encode("latin-1")
    print("launch.ini", Xbdm().sendfile(LAUNCH_INI, new))
    if Xbdm().getfile(LAUNCH_INI) != new:
        raise SystemExit("launch.ini read back differs!")
    print("\n".join(l for l in lines if l.strip().lower().startswith("plugin")))


def name_file(which, default):
    """out/built_name (written by build.sh) or out/loaded_name (by load/reload)"""
    try:
        return open(os.path.join(OUT, which)).read().strip() or default
    except OSError:
        return default


def built_name():
    return name_file("built_name", "xa")


def loaded_name():
    return name_file("loaded_name", built_name())


def status_addr(name=None, *, read_only=False):
    # magic 0x58413336, big-endian in the image of the build that's loaded
    image = os.path.join(OUT, (name or loaded_name()) + ".exe")
    if read_only and name is None and not os.path.isfile(image):
        try:
            with open(PACKAGED_STATUS, encoding="ascii") as address:
                return int(address.read().strip(), 16)
        except (OSError, ValueError) as exc:
            raise SystemExit(f"No local PE or packaged status address for {image}") from exc
    return pe_va(image, b"XA36")


def wait_for(what, secs, pred):
    for _ in range(int(secs * 4)):
        try:
            v = pred()
            if v:
                return v
        except OSError:
            pass
        time.sleep(0.25)
    raise SystemExit(f"timed out waiting for {what}")


def reload():
    """Replace the running build without a reboot or a replug: build the next slot, have
    the old build release the adapter, load the new one, hand it the adapter."""
    old = loaded_name()
    loaded = Xbdm().modules()
    if old + ".xex" not in loaded:
        old = None
    slot = 1 if not old or old == "xa" else int(old[2:]) + 1
    print(f"building slot {slot} (xa{slot}.xex), replacing {old or 'nothing'}")
    import subprocess
    env = dict(os.environ, XA_SLOT=str(slot))  # build.sh reads OXC (the toolchain) from it
    r = subprocess.run(["bash", "build.sh"], cwd=HERE, env=env, capture_output=True, text=True)
    if r.returncode or built_name() != f"xa{slot}":
        raise SystemExit("build failed:\n" + r.stdout[-2000:] + r.stderr[-2000:])
    new = built_name()

    node = 0
    if old:
        oa = status_addr(old)
        print(f"{old}: releasing the adapter", Xbdm().setu32(oa + OFF_RELEASE, 1))
        w = wait_for(f"{old} to release", 20, lambda: (lambda w: w if w and w[2] == 13 else None)(
            Xbdm().u32s(oa, 4)))
        node = w[3]
        print(f"{old}: released, adapter node {node:08x}")

    for name, path in [(new + ".xex", os.path.join(OUT, new + ".xex")),
                       ("xa_loader.xex", os.path.join(OUT, "xa_loader.xex"))]:
        print(name, Xbdm().sendfile(FOLDER + B + name, open(path, "rb").read()))
    print("load", Xbdm().cmd(f'magicboot title="{FOLDER}{B}xa_loader.xex" directory="{FOLDER}"')[0])
    na = status_addr(new)
    wait_for(f"{new} to start", 30, lambda: (lambda w: w and w[0] == 0x58413336 and w[2] >= 4)(
        Xbdm().u32s(na, 3)))
    open(os.path.join(OUT, "loaded_name"), "w").write(new + "\n")
    print(f"{new}: waiting for the adapter")
    if node:
        print(f"{new}: taking over node {node:08x}", Xbdm().setu32(na + OFF_RESET_NODE, node))
    else:
        print("no previous build held the adapter: plug it in now")


def read_status(x, addr):
    w = x.u32s(addr, 20)
    if not w or w[0] != STATUS_MAGIC:
        return None
    pads = []
    raw = x.mem(addr + 80, 28 * 4)
    if raw is None or len(raw) != 28 * 4:
        return None
    for i in range(4):
        conn, wcid, packets, buttons, guide, _, lt, rt, lx, ly, rx, ry = struct.unpack_from(
            ">IIIHBBHHhhhh", raw, 28 * i)
        pads.append(dict(conn=conn, wcid=wcid, packets=packets, buttons=buttons, guide=guide,
                         lt=lt, rt=rt, lx=lx, ly=ly, rx=rx, ry=ry))
    status = dict(state=w[2], node=w[3], adds=w[4], removes=w[5], matches=w[6], err=signed(w[7]),
                  fw=w[8], rx_cmd=w[9], rx_wlan=w[10], rx_err=w[11], log=w[12],
                  open=[f"{v:08x}" for v in w[13:17]], heartbeat=w[19], pads=pads, version=w[1])
    if w[1] >= 2:
        audio = x.u32s(addr + OFF_AUDIO, 8)
        extra = x.u32s(addr + OFF_DIAGNOSTICS, 11)
        if audio and extra:
            status.update(zip(("registered", "streaming", "callbacks", "audio_queued", "pcm_dropped",
                               "peak_q15", "signal_callbacks", "capture_nonzero_returns"), audio))
            status.update(zip(("headsets", "headsets_ready", "control_pending", "audio_pending",
                               "control_rejected", "audio_dropped", "out_errors", "audio_completed",
                               "recovery_attempts", "recovery_reason", "recovery_result"), extra))
            status["recovery_result"] = signed(status["recovery_result"])
    if w[1] >= 3:
        buffer = x.u32s(addr + OFF_AUDIO_BUFFER, 3)
        if buffer:
            status.update(zip(("pcm_pending", "pcm_trimmed", "pcm_overrun"), buffer))
    if w[1] >= 4:
        profiles = x.u32s(addr + OFF_AUDIO_PROFILES, 3)
        if profiles:
            status.update(zip(("audio_profile", "audio_active_profile", "stereo_headsets"), profiles))
    return status


def signed(value):
    return value - (1 << 32) if value & 0x80000000 else value


def health_lines(status):
    if "headsets" not in status:
        return []
    route = "on" if status["streaming"] else "off"
    capture = "registered" if status["registered"] else "unregistered"
    result = status["recovery_result"]
    if not status["recovery_reason"]:
        recovery = "none"
    else:
        recovery = "waiting for adapter" if result == 0 else "running again" if result == 1 else f"failed ({result})"
    cause = RECOVERY_REASONS.get(status["recovery_reason"], "unknown")
    lines = [f"headsets {status['headsets']} detected, {status['headsets_ready']} ready; capture {capture}; stream {route}",
             f"recovery {recovery}, reason {cause}, attempts {status['recovery_attempts']}"]
    if "audio_profile" in status:
        names = dict(zip(AUDIO_PROFILES.values(), AUDIO_PROFILES.keys()))
        requested = names.get(status["audio_profile"], "unknown")
        active = names.get(status["audio_active_profile"], "unknown") if status["audio_active_profile"] else "idle"
        lines.append(f"audio profile {requested}, active {active}, stereo headsets {status['stereo_headsets']}")
    return lines


def set_audio_profile(x, addresses, mode):
    for addr in addresses:
        header = x.u32s(addr, 2)
        if header and header[0] == STATUS_MAGIC and header[1] >= 4:
            break
    else:
        raise SystemExit("Start the Xbox with the audio profiles build before changing the mode.")
    selected = AUDIO_PROFILES[mode]
    reply = x.setu32(addr + OFF_AUDIO_MODE_COMMAND, selected + 1)
    if not reply.startswith("200"):
        raise SystemExit(f"XBDM rejected the audio profile: {reply}")
    for _ in range(20):
        profile = x.u32s(addr + OFF_AUDIO_PROFILES, 1)
        if profile and profile[0] == selected:
            print(f"Audio profile set to {mode} until the next boot.")
            return
        time.sleep(0.05)
    raise SystemExit("The driver did not acknowledge the audio profile change.")


def diagnostic_addresses():
    addresses = [status_addr(read_only=True)]
    for build in ("audio-profiles", "audio-buffering", "recovery-diagnostics"):
        path = os.path.join(os.path.dirname(os.path.dirname(PACKAGED_STATUS)), build, "status-address.txt")
        try:
            with open(path, encoding="ascii") as address:
                previous = int(address.read().strip(), 16)
        except (OSError, ValueError):
            continue
        if previous not in addresses:
            addresses.append(previous)
    return addresses


def pad_line(i, p):
    names = [n for bit, n in BUTTONS if p["buttons"] & bit] + (["Guide"] if p["guide"] else [])
    return (f"pad {i}: {' '.join(names) or '-':<24} LT {p['lt']:4} RT {p['rt']:4} "
            f"L {p['lx']:6},{p['ly']:6} R {p['rx']:6},{p['ry']:6}  ({p['packets']} reports)")


def print_status(s):
    print(f"state {s['state']} ({STATES.get(s['state'], '?')}), node {s['node']:08x}, adds {s['adds']}, "
          f"removes {s['removes']}, match calls {s['matches']}, last error {s['err']}, "
          f"firmware {s['fw']} B, rx cmd/wlan/err {s['rx_cmd']}/{s['rx_wlan']}/{s['rx_err']}, "
          f"open {s['open']}, heartbeat {s['heartbeat']}")
    for line in health_lines(s):
        print(line)
    if "headsets" in s:
        print(f"capture callbacks {s['callbacks']}, with signal {s['signal_callbacks']}, "
              f"peak {s['peak_q15']}/32767, nonzero capture returns {s['capture_nonzero_returns']}")
        print(f"audio packets queued {s['audio_queued']}, USB completed {s['audio_completed']}, "
              f"USB queue dropped {s['audio_dropped']}, PCM frames dropped {s['pcm_dropped']}")
        print(f"USB output pending control/audio {s['control_pending']}/{s['audio_pending']}, "
              f"control queue rejected {s['control_rejected']}, transfer errors {s['out_errors']}")
    if "pcm_pending" in s:
        print(f"PCM buffer {s['pcm_pending']} frames, trimmed {s['pcm_trimmed']}, capture overrun {s['pcm_overrun']}")
    for i, p in enumerate(s["pads"]):
        if p["conn"]:
            print(pad_line(i, p))


def read_log(x, ring, since):
    hdr = x.u32s(ring, 3)
    if not hdr or hdr[0] != 0x584C4F47:
        return since, ""
    size, written = hdr[1], hdr[2]
    since = max(since, written - size)
    text = b""
    while since < written:
        start = since % size
        n = min(written - since, size - start, 0x1000)
        chunk = x.mem(ring + 12 + start, n)
        if chunk is None:
            break
        text += chunk
        since += n
    return since, text.decode(errors="replace")


def main():
    step = sys.argv[1] if len(sys.argv) > 1 else "status"
    if step == "upload":
        fw = sys.argv[2] if len(sys.argv) > 2 else "/lib/firmware/xone_dongle_02fe.bin"
        name = built_name() + ".xex"
        # keep the adapter's name (xone_dongle_02e6.bin is the original adapter's firmware)
        fw_name = os.path.basename(fw)
        if not (fw_name.startswith("xone_dongle_") and fw_name.endswith(".bin")):
            fw_name = "xone_dongle_02fe.bin"
        files = [(name, os.path.join(OUT, name)), ("xa_loader.xex", os.path.join(OUT, "xa_loader.xex")),
                 (fw_name, fw)]
        for name, path in files:
            data = open(path, "rb").read()
            print(name, len(data), Xbdm().sendfile(FOLDER + B + name, data))
    elif step == "load":
        name = built_name()
        if name + ".xex" in Xbdm().modules():
            raise SystemExit(f"{name}.xex is already loaded (use xa.py reload for a new build)")
        print(Xbdm().cmd(f'magicboot title="{FOLDER}{B}xa_loader.xex" directory="{FOLDER}"')[0])
        open(os.path.join(OUT, "loaded_name"), "w").write(name + "\n")
    elif step == "reload":
        reload()
    elif step == "boot":
        if sys.argv[2:3] not in (["on"], ["off"]):
            raise SystemExit("usage: xa.py boot on|off")
        boot(sys.argv[2] == "on")
    elif step == "aurora":
        a = "Usb0:" + B + "Apps" + B + "Aurora"
        print(Xbdm().cmd(f'magicboot title="{a}{B}Aurora.xex" directory="{a}"')[0])
    elif step == "reclaim":
        m3 = pe_va(os.path.join(OUT, "xa_m3.exe"), b"XAM3")
        w = Xbdm().u32s(m3, 3)
        if not w or w[0] != 0x58414D33 or not w[2]:
            raise SystemExit(f"xa_m3 probe status not found at {m3:08x}: {w}")
        print(f"xa_m3 probe holds node {w[2]:08x}; asking xa to re-enumerate it")
        print(Xbdm().setu32(status_addr() + 68, w[2]))
    elif step == "pair":
        print(Xbdm().setu32(status_addr() + 72, 1))
    elif step == "unload":
        print(Xbdm().setu32(status_addr() + 220, 1))  # tear down and self-unload (no reboot)
    elif step == "hold":
        print(Xbdm().setu32(status_addr() + 192, int(sys.argv[2])))
    elif step == "step":
        print(Xbdm().setu32(status_addr() + 196, 1))
    elif step == "reg":
        base = status_addr()
        addr = int(sys.argv[2], 0)
        x = Xbdm()
        x.setu32(base + 208, addr)
        if len(sys.argv) > 3:
            x.setu32(base + 212, int(sys.argv[3], 0))
        x.setu32(base + 204, 2 if len(sys.argv) > 3 else 1)
        for _ in range(100):  # the thread services it between its other calls
            time.sleep(0.1)
            w = Xbdm().u32s(base + 204, 4)
            if w and w[0] == 0:
                st = w[3] - (1 << 32) if w[3] & 0x80000000 else w[3]
                print(f"{addr:08x} = {w[2]:08x} (status {st})" if len(sys.argv) <= 3
                      else f"{addr:08x} <- {int(sys.argv[3], 0):08x} (status {st})")
                break
        else:
            print("no answer from the driver thread")
    elif step == "led":
        print(Xbdm().setu32(status_addr() + 200, 0 if int(sys.argv[2]) else 1))
    elif step == "audio":
        if len(sys.argv) != 3 or sys.argv[2] not in AUDIO_PROFILES:
            raise SystemExit("usage: xa.py audio auto|stereo|binaural")
        set_audio_profile(Xbdm(), diagnostic_addresses(), sys.argv[2])
    elif step in ("watch", "status"):
        addresses = diagnostic_addresses()
        secs = float(sys.argv[2]) if len(sys.argv) > 2 else (0 if step == "status" else 120)
        since, last_pads, last_health, until = 0, None, None, time.time() + secs
        while True:
            try:
                x = Xbdm()
                s = next((data for addr in addresses if (data := read_status(x, addr)) is not None), None)
                if s is None:
                    print("xa status block not found. Check that the plugin is loaded.")
                else:
                    since, text = read_log(x, s["log"], since)
                    if text:
                        print(text, end="", flush=True)
                    pads = [pad_line(i, p) for i, p in enumerate(s["pads"]) if p["conn"]]
                    if step == "status":
                        print_status(s)
                    else:
                        health = health_lines(s)
                        if health and health != last_health:
                            print("\n".join(health), flush=True)
                        last_health = health
                        if pads != last_pads:
                            print("\n".join(pads) or "(no pads)", flush=True)
                            last_pads = pads
            except OSError as e:
                print(f"xbdm: {e}", flush=True)
            if time.time() >= until:
                break
            time.sleep(0.3)
    else:
        raise SystemExit(__doc__)


if __name__ == "__main__":
    main()
