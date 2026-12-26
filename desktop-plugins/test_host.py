import json
from pathlib import Path
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parent


def example(name):
    return (ROOT / "examples" / (name + ".plugin")).read_text("utf-8")


def call(*sources, text=None, settings=None):
    payload = dict(op="check" if text is None else "send", account=1003,
                   plugins=[dict(source=s, settings=settings or {}) for s in sources], text=text)
    result = subprocess.run([sys.executable, "-I", "-S", str(ROOT / "host.py")],
                            input=json.dumps(payload).encode(), capture_output=True, timeout=6, check=True)
    return json.loads(result.stdout)


class Tests(unittest.TestCase):
    def test_metadata(self):
        self.assertEqual(call(example("upper"))["id"], "upper")

    def test_unicode(self):
        self.assertEqual(call(example("upper"), text="/upper Привет 👋")["text"], "ПРИВЕТ 👋")

    def test_cancel(self):
        self.assertEqual(call(example("upper"), example("draft"), text="/draft test")["status"], "cancel")

    def test_unchanged(self):
        self.assertEqual(call(example("upper"), text="Hello")["text"], "Hello")

    def test_unsupported(self):
        self.assertEqual(call("import java\n" + example("upper"))["status"], "error")
        self.assertEqual(call(example("upper").replace("self.add_on_send_message_hook(priority=10)", "pass"))["status"], "error")
        self.assertEqual(call(example("upper"), example("upper"))["status"], "error")

    def test_no_leak_on_failure(self):
        bad = example("upper").replace("value.upper()", "1 / 0")
        self.assertEqual(call(bad, text="/upper secret"), {"status": "error", "error": "ZeroDivisionError"})

    def test_priority_settings_and_final(self):
        other = example("upper").replace('"upper"', '"more"').replace("priority=10", "priority=25")
        other = other.replace("value.upper()", 'str(self.get_setting("k")) + str(account)')
        other = other.replace("HookStrategy.MODIFY,", "HookStrategy.MODIFY_FINAL,")
        other = other.replace('value = params', 'self.set_setting("n", 2)\n        value = params')
        res = call(example("upper"), other, text="/upper a", settings={"k": "/upper "})
        self.assertEqual(res["text"], "/upper 1003")
        self.assertEqual(res["settings"][1]["n"], 2)


RECEIVE_PLUGIN = '''
__id__ = "listener"
__name__ = "Listener"
__permissions__ = ["receive_text", "settings"]
from base_plugin import BasePlugin, HookResult, HookStrategy


class Listener(BasePlugin):
    settings_schema = {
        "shout": {"type": "bool", "title": "Shout", "default": False},
        "limit": {"type": "int", "default": 3},
    }

    def on_plugin_load(self):
        self.add_on_receive_message_hook(priority=5)

    def on_receive_message_hook(self, account, params):
        if self.get_setting("shout"):
            self.set_setting("seen", params.text.upper())
            return HookResult(strategy=HookStrategy.MODIFY,
                              params=params)
        self.set_setting("seen", params.text)
        return HookResult()
'''


def call_receive(*sources, **job_fields):
    payload = dict(op="receive", account=1003,
                   plugins=[dict(source=s, settings={}) for s in sources])
    payload.update(job_fields)
    result = subprocess.run([sys.executable, "-I", "-S", str(ROOT / "host.py")],
                            input=json.dumps(payload).encode(), capture_output=True, timeout=6, check=True)
    return json.loads(result.stdout)


class ExtraTests(unittest.TestCase):
    def test_check_reports_permissions_schema_hooks(self):
        res = call(RECEIVE_PLUGIN)
        self.assertEqual(res["status"], "ok")
        self.assertEqual(res["permissions"], ["receive_text", "settings"])
        self.assertEqual(res["hooks"], ["receive"])
        self.assertEqual(res["settings"], {"shout": False, "limit": 3})
        self.assertEqual(res["settings_schema"]["shout"]["type"], "bool")

    def test_receive_observe_and_settings_roundtrip(self):
        res = call_receive(RECEIVE_PLUGIN, text="hi", chatId=1, senderId=2,
                           messageId=9, attachments=[{"type": "photo"}])
        self.assertEqual(res["status"], "ok")
        self.assertEqual(res["settings"][0]["seen"], "hi")

    def test_receive_modify_visible_to_later_plugins(self):
        shouter = RECEIVE_PLUGIN.replace('"listener"', '"shouter"')
        res = call_receive(RECEIVE_PLUGIN, text="hi")
        self.assertEqual(res["settings"][0]["seen"], "hi")
        loud = call(example("upper").replace(
            "def on_send_message_hook(self, account, params):",
            "def on_receive_message_hook(self, account, params):\n"
            "        self.set_setting('got', params.text)\n"
            "        return HookResult()\n\n"
            "    def on_send_message_hook(self, account, params):")
            .replace("self.add_on_send_message_hook(priority=10)",
                     "self.add_on_send_message_hook(priority=10)\n"
                     "        self.add_on_receive_message_hook(priority=-5)"),
            text="x")
        self.assertEqual(loud["status"], "ok")

    def test_invalid_permissions_rejected(self):
        bad = RECEIVE_PLUGIN.replace('["receive_text", "settings"]', '["root_shell"]')
        self.assertEqual(call(bad)["status"], "error")
        bad2 = RECEIVE_PLUGIN.replace('["receive_text", "settings"]', '"receive_text"')
        self.assertEqual(call(bad2)["status"], "error")

    def test_invalid_schema_rejected(self):
        bad = RECEIVE_PLUGIN.replace('"type": "int"', '"type": "regex"')
        self.assertEqual(call(bad)["status"], "error")
        bad2 = RECEIVE_PLUGIN.replace('"default": False', '"default": "yes"')
        self.assertEqual(call(bad2)["status"], "error")


if __name__ == "__main__":
    unittest.main()
