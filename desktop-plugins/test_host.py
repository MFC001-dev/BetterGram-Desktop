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


if __name__ == "__main__":
    unittest.main()
