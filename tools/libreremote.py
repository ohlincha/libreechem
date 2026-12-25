#!/usr/bin/env python3
"""Drive a running LibreEchem (or another Libre* program) window over its remote-control socket.

The program must run with --remote (or Settings > Remote control ticked). The window shows
"CLAUDE IS DRIVING" while it is driven; Take over there ends remote control.

  libreremote.py [--program LibreEchem] '{"cmd":"status"}'
  libreremote.py status | list
  libreremote.py click Connect             {"cmd":"click","text":"Connect"}
  libreremote.py texts                     every label of the window: numbers, findings, checks
  libreremote.py '{"cmd":"click","text":"Add step","item":"GITT pulses"}'   a button with a menu
  libreremote.py set "Scan rate" 50        {"cmd":"set","label":"Scan rate","value":"50"}
  libreremote.py menu File Open            {"cmd":"menu","path":["File","Open"]}
  libreremote.py open a.DTA b.DTA          {"cmd":"open","files":[absolute paths]}
  libreremote.py connect Gamry 1010E      pick that instrument and press Connect (or: connect Simulator, connect Files only)
  libreremote.py zoom [N [reset | x0 x1 y0 y1]]  plots, or zoom/reset plot N (axis units as drawn)
  libreremote.py shot out.png              {"cmd":"screenshot","path":"<absolute out.png>"}
  libreremote.py -                         requests from stdin, one JSON object per line
A control is named by "name" (objectName), "text" (button or tab text) or "label" (the label in front of a
field), plus "index" when several match. Clicks and menu items run after the answer; read status or list after.
"""
import json, os, re, socket, sys, tempfile


def socket_name(program):
    env = os.environ.get(program.upper() + "_REMOTE")
    if env:
        return env
    user = os.environ.get("USER") or os.environ.get("USERNAME") or "user"
    return program.lower() + "-" + re.sub(r"[^A-Za-z0-9_-]", "_", user)


class Conn:
    def __init__(self, program):
        name = socket_name(program)
        try:
            if os.name == "nt":
                self.f = open("\\\\.\\pipe\\" + name, "r+b", buffering=0)
            else:
                path = name if name.startswith("/") else os.path.join(tempfile.gettempdir(), name)
                s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                s.connect(path)
                self.f = s.makefile("rwb", buffering=0)
        except OSError:
            sys.exit(f"{program} is not listening for remote control: start it with --remote "
                     "or tick Settings > Remote control")

    def ask(self, req):
        self.f.write((json.dumps(req) + "\n").encode())
        line = self.f.readline()
        if not line:
            sys.exit("no answer (remote control was switched off in the window?)")
        return json.loads(line)


def request(args):
    cmd, rest = args[0], args[1:]
    if cmd.startswith("{"):
        return json.loads(cmd)
    if cmd in ("status", "list", "texts"):
        return {"cmd": cmd}
    if cmd == "click":
        return {"cmd": "click", "text": " ".join(rest)}
    if cmd == "set" and len(rest) == 2:
        return {"cmd": "set", "label": rest[0], "value": rest[1]}
    if cmd == "menu":
        return {"cmd": "menu", "path": rest}
    if cmd == "open":
        return {"cmd": "open", "files": [os.path.abspath(f) for f in rest]}
    if cmd == "connect":
        return {"cmd": "connect", "instrument": " ".join(rest)}
    if cmd == "zoom":
        if not rest:
            return {"cmd": "zoom"}
        if len(rest) == 2 and rest[1] == "reset":
            return {"cmd": "zoom", "plot": int(rest[0]), "reset": True}
        if len(rest) == 5:
            v = [float(x) for x in rest[1:]]
            return {"cmd": "zoom", "plot": int(rest[0]), "x": v[0:2], "y": v[2:4]}
    if cmd == "shot" and rest:
        return {"cmd": "screenshot", "path": os.path.abspath(rest[0])}
    sys.exit(__doc__)


def main():
    args = sys.argv[1:]
    program = "LibreEchem"
    if args[:1] == ["--program"]:
        program, args = args[1], args[2:]
    if not args:
        sys.exit(__doc__)
    reqs = [json.loads(l) for l in sys.stdin if l.strip()] if args == ["-"] else [request(args)]
    c = Conn(program)
    bad = 0
    for r in reqs:
        a = c.ask(r)
        print(json.dumps(a, ensure_ascii=False, indent=None if len(reqs) > 1 else 1))
        bad += not a.get("ok")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
