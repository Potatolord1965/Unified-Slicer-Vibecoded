"""Printer link: shows Unified Slicer's printers in Home Assistant.

The window this plugin opens installs a small service on an always-on Linux machine, over SSH, and
hands it printers and accounts. The service does the work from then on, so the slicer doesn't have
to be running. See docs/HLSD/home-assistant-link.md.
"""

import base64
import json
import os
import re
import subprocess
import threading
import webbrowser
from pathlib import Path

import orca

__version__ = "1.0.0"

HERE = Path(__file__).parent
DEFAULTS = {
    "server": "jarvis@192.168.1.236",
    "home_assistant": "192.168.1.233",
    "key": str(Path.home() / ".ssh" / "homeserver"),
}
# A fixed commit, so an installed plugin keeps getting the voice commands it was made with.
BLUEPRINT = (
    "https://my.home-assistant.io/redirect/blueprint_import/?blueprint_url=https%3A%2F%2Fgithub.com%2FPotatolord1965"
    "%2FUnified-Slicer-Vibecoded%2Fblob%2Fbf472c932682617ee590007207db6f582319d68a"
    "%2Fplugins%2Fprinter-link%2Fdeploy%2Fprinters-blueprint.yaml"
)
KINDS = {"ELEGOO_CC2", "ELEGOO_SDCP", "MOONRAKER", "OCTOPRINT", "PRUSALINK"}
PNG = b"\x89PNG\r\n\x1a\n"

# Programs run on the server by `python3 -`. Everything arrives on standard input, so no secret is on
# a command line, and the command stays the same, so the slicer asks for permission once.
REMOTE_INSTALL_FILES = """
import base64, io, os, shutil, tarfile
os.chdir(os.path.expanduser("~"))
shutil.rmtree("unified-printer-link", ignore_errors=True)
with tarfile.open(fileobj=io.BytesIO(base64.b64decode(DATA))) as t:
    t.extractall(".", filter="data")
print("ok")
"""
REMOTE_DROP = """
import base64, os, sys, time
spool = "/var/spool/unified-printer-link"
if not os.path.isdir(spool):
    sys.exit("The link isn't installed on the server yet.")
result = os.path.join(spool, "result.txt")
if os.path.exists(result):
    os.remove(result)
part = os.path.join(spool, NAME + ".part")
with open(part, "wb") as f:
    f.write(base64.b64decode(DATA))
os.chmod(part, 0o660)
os.rename(part, os.path.join(spool, NAME))  # in one step, so the service never reads half a file
for _ in range(60):
    time.sleep(1)
    if os.path.exists(result):
        time.sleep(0.5)
        print(open(result, encoding="utf-8").read())
        break
else:
    sys.exit("The link didn't answer. Is it running?")
"""
REMOTE_STATUS = """
import os, subprocess
run = subprocess.run(["systemctl", "is-active", "unified-printer-link"], capture_output=True, text=True)
print("missing" if not os.path.isdir("/var/spool/unified-printer-link") else run.stdout.strip())
"""


def clean_settings(raw):
    """The settings of the page, checked, because they end up in a command."""
    s = {k: str(raw.get(k) or DEFAULTS[k]).strip() for k in DEFAULTS}
    if not re.fullmatch(r"[A-Za-z0-9_][\w.-]*@[A-Za-z0-9][\w.-]*", s["server"]):
        raise ValueError("The server has to look like name@192.168.1.10.")
    if not re.fullmatch(r"\d{1,3}(\.\d{1,3}){3}", s["home_assistant"]):
        raise ValueError("Home Assistant's address has to look like 192.168.1.10.")
    return s


def ssh(settings, *options):
    return ["ssh", "-i", settings["key"], *options, settings["server"]]


def background_command(settings):
    return ssh(settings, "-o", "BatchMode=yes", "-o", "ConnectTimeout=10") + ["python3 -"]


def console_command(settings):
    """Shows the server's password prompt and, at the end, what to enter in Home Assistant."""
    user = settings["server"].split("@")[0]
    return ssh(settings, "-t") + [
        f"sudo bash unified-printer-link/install.sh {settings['home_assistant']} {user}; code=$?; "
        "read -rp 'Press Enter to close this window. ' _; exit $code"
    ]


def remote_program(source, **values):
    return ("".join(f"{k} = {v!r}\n" for k, v in values.items()) + source).encode()


def printer_file(msg):
    if msg.get("kind") not in KINDS:
        raise ValueError("Choose what kind of printer it is.")
    host = str(msg.get("host") or "").strip()
    if not re.fullmatch(r"[A-Za-z0-9.:-]+", host):
        raise ValueError("Enter the printer's IP address.")
    printer = {"kind": msg["kind"], "host": host, "secret": str(msg.get("secret") or "").strip()}
    if str(msg.get("name") or "").strip():
        printer["name"] = msg["name"].strip()
    return json.dumps(printer).encode()


def picture_file(msg):
    data = base64.b64decode(str(msg.get("png") or "").partition(",")[2])
    if not data.startswith(PNG):
        raise ValueError("That isn't a picture of the code.")
    return data


def audited(command):
    """The command as the slicer's permission check sees it."""
    return subprocess.list2cmdline(command) if os.name == "nt" else str(command)


class PrinterLink(orca.script.ScriptPluginCapabilityBase):
    win = None
    busy = False

    def get_name(self):
        return "Printers in Home Assistant"

    def execute(self):
        if self.win is not None and self.win.is_open():
            return orca.ExecutionResult.success("Already open.")
        page = (HERE / "page.html").read_text(encoding="utf-8")
        self.win = orca.host.ui.create_window(
            html=page, title="Printers in Home Assistant", width=720, height=780, on_message=self.on_message)
        return orca.ExecutionResult.success()

    def settings(self):
        try:
            return clean_settings(json.loads(self.get_config()))
        except (ValueError, AttributeError):
            return dict(DEFAULTS)

    def post(self, **message):
        if self.win is not None and self.win.is_open():
            self.win.post(message)

    # Runs on the slicer's UI thread. Programs start here, because only here can the slicer ask for
    # permission on the spot; waiting for them happens on a thread.
    def on_message(self, msg):
        action = msg.get("action") if isinstance(msg, dict) else None
        if action == "ready":
            return self.post(settings=self.settings())
        if self.busy:
            return None
        try:
            if action == "blueprint":
                return None if webbrowser.open(BLUEPRINT) else self.post(action=action, ok=False, text=BLUEPRINT)
            settings = clean_settings(msg.get("settings") or {})
            if action == "install":
                data = base64.b64encode((HERE / "unified-printer-link.tar.gz").read_bytes()).decode()
                program, then = remote_program(REMOTE_INSTALL_FILES, DATA=data), "console"
            elif action in ("printer", "accounts"):
                name, data = ("printer.json", printer_file(msg)) if action == "printer" else ("signin.png", picture_file(msg))
                program, then = remote_program(REMOTE_DROP, NAME=name, DATA=base64.b64encode(data).decode()), None
            elif action == "console":
                return self.start(action, console_command(settings), None, None)
            elif action == "status":
                program, then = remote_program(REMOTE_STATUS), None
            else:
                return None
            self.save_config(json.dumps(settings))
            return self.start(action, background_command(settings), program, then)
        except PermissionError:
            self.post(action=action, ok=False, text="Unified Slicer didn't allow that. Try again and answer Yes.")
        except (ValueError, OSError) as e:
            self.post(action=action, ok=False, text=str(e))
        return None

    def start(self, action, command, program, then):
        if program is None:
            process = subprocess.Popen(command, creationflags=getattr(subprocess, "CREATE_NEW_CONSOLE", 0))
        else:
            process = subprocess.Popen(
                command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        self.busy = True
        threading.Thread(target=self.wait, args=(action, process, program, then), daemon=True).start()

    def wait(self, action, process, program, then):
        try:
            out, err = process.communicate(program, timeout=None if program is None else 120)
            ok = process.returncode == 0
            text = ((out if ok else err or out) or b"").decode("utf-8", "replace").strip()
        except subprocess.TimeoutExpired:
            process.kill()
            ok, text = False, "The server took too long to answer."
        except Exception as e:  # the page must hear about it, whatever it is
            ok, text = False, str(e)
        finally:
            self.busy = False
        if action in ("printer", "accounts") and text.startswith("Failed"):
            ok = False
        # The page asks for the console itself, so that it too starts on the UI thread.
        self.post(action=action, ok=ok, text=text, next=then if ok else None)


@orca.plugin
class PrinterLinkPlugin(orca.base):
    def register_capabilities(self):
        orca.request_permissions(
            process=[audited(background_command(DEFAULTS)), audited(console_command(DEFAULTS)), BLUEPRINT],
            threading=True)
        orca.register_capability(PrinterLink)
