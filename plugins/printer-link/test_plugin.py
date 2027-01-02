"""Runs the plugin with a stand-in for the slicer and for ssh: python3 -m unittest test_plugin"""
import base64
import json
import os
import stat
import sys
import tempfile
import time
import types
import unittest
from pathlib import Path
from unittest import mock

orca = types.ModuleType("orca")
orca.plugin = lambda cls: cls
orca.base = object
orca.ExecutionResult = types.SimpleNamespace(success=lambda message="": message)
orca.host = types.SimpleNamespace(ui=types.SimpleNamespace())


class Capability:
    config = "{}"

    def get_config(self):
        return self.config

    def save_config(self, text):
        self.config = text
        return True


orca.script = types.SimpleNamespace(ScriptPluginCapabilityBase=Capability)
sys.modules["orca"] = orca
import unified_printer_link as link  # noqa: E402


class Window:
    def __init__(self):
        self.posts = []

    def is_open(self):
        return True

    def post(self, message):
        self.posts.append(message)


@unittest.skipIf(os.name == "nt", "the stand-in for ssh is a shell script")
class PluginTest(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(self.enterContext(tempfile.TemporaryDirectory()))
        (self.tmp / "spool").mkdir()
        # Runs the command it is given here, as sshd would there.
        fake = self.tmp / "ssh"
        fake.write_text('#!/bin/sh\nfor last; do :; done\nexec sh -c "$last"\n')
        fake.chmod(fake.stat().st_mode | stat.S_IEXEC)
        self.enterContext(mock.patch.dict(os.environ, PATH=f"{self.tmp}:{os.environ['PATH']}", HOME=str(self.tmp)))
        drop = link.REMOTE_DROP.replace("/var/spool/unified-printer-link", str(self.tmp / "spool"))
        self.enterContext(mock.patch.object(link, "REMOTE_DROP", drop))
        self.plugin = link.PrinterLink()
        self.plugin.win = Window()

    def ask(self, **message):
        self.plugin.win.posts.clear()
        self.plugin.on_message({"settings": link.DEFAULTS, **message})
        end = time.time() + 15
        while not self.plugin.win.posts and time.time() < end:
            time.sleep(0.05)
        return self.plugin.win.posts[0]

    def answer(self, text):
        """What the service does: reads the dropped file, leaves a result."""
        import threading

        def run():
            end = time.time() + 10
            while time.time() < end:
                for f in (self.tmp / "spool").glob("*.[jp][sn]*"):
                    if f.suffix in (".json", ".png"):
                        self.dropped = (f.name, f.read_bytes())
                        f.unlink()
                        (self.tmp / "spool" / "result.txt").write_text(text)
                        return
                time.sleep(0.05)
        t = threading.Thread(target=run)
        t.start()
        self.addCleanup(t.join)

    def test_adds_a_printer(self):
        self.answer("Added CC2")
        got = self.ask(action="printer", kind="ELEGOO_CC2", host=" 192.168.1.50 ", name="CC2", secret="it's \"1\"")
        self.assertTrue(got["ok"], got)
        self.assertEqual(self.dropped[0], "printer.json")
        self.assertEqual(json.loads(self.dropped[1]),
                         {"kind": "ELEGOO_CC2", "host": "192.168.1.50", "name": "CC2", "secret": "it's \"1\""})

    def test_hands_over_the_picture_and_reports_failure(self):
        self.answer("Failed: no QR code in that picture.")
        png = link.PNG + b"rest"
        got = self.ask(action="accounts", png="data:image/png;base64," + base64.b64encode(png).decode())
        self.assertFalse(got["ok"])
        self.assertEqual(self.dropped, ("signin.png", png))

    def test_refuses_what_would_reach_a_command(self):
        for bad in ("-oProxyCommand=x@h", "a@h; rm", "nobody"):
            got = self.ask(action="status", settings={**link.DEFAULTS, "server": bad})
            self.assertFalse(got["ok"], bad)
        self.assertFalse(self.ask(action="status", settings={**link.DEFAULTS, "home_assistant": "1.2.3.4 $(x)"})["ok"])
        self.assertFalse(self.ask(action="printer", kind="ELEGOO_CC2", host="a b")["ok"])
        self.assertFalse(self.ask(action="accounts", png="data:image/png;base64,AAAA")["ok"])

    def test_asks_for_exactly_the_commands_it_runs(self):
        asked = {}
        orca.request_permissions = lambda **kw: asked.update(kw)
        orca.register_capability = lambda cls: None
        link.PrinterLinkPlugin().register_capabilities()
        run = []
        with mock.patch.object(link.subprocess, "Popen", side_effect=lambda c, **kw: run.append(c) or mock.DEFAULT) as popen:
            popen.return_value.communicate.return_value = (b"", b"")
            popen.return_value.returncode = 0
            for action in ("status", "console"):
                self.ask(action=action)
        self.assertEqual([link.audited(c) for c in run], asked["process"][:2])
        self.assertTrue(asked["threading"])

    def test_keeps_settings(self):
        self.ask(action="status", settings={**link.DEFAULTS, "server": "me@10.0.0.2"})
        self.assertEqual(self.plugin.settings()["server"], "me@10.0.0.2")
        self.plugin.config = '{"server": "bad"}'
        self.assertEqual(self.plugin.settings(), link.DEFAULTS)


if __name__ == "__main__":
    unittest.main()
