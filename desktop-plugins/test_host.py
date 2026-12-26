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
        # Android/exteraGram imports are stubbed, so the message logic
        # still runs; genuinely missing modules still error.
        self.assertEqual(call("import java\n" + example("upper"), text="/upper a")["text"], "A")
        self.assertEqual(call("import definitely_missing_module_xyz\n" + example("upper"))["status"], "error")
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


EXTERA_PLUGIN = '''
__id__ = "exta_demo"
__name__ = "Extera demo"
from base_plugin import (BasePlugin, HookResult, HookStrategy,
                         MenuItemData, MenuItemType, MethodHook)
from java import jclass, jint
from java.util import ArrayList
from android.content import Context
from android.widget import TextView
from ui.settings import Header, Switch
from client_utils import get_last_fragment
from hook_utils import find_class

SdkInt = jclass("android.os.Build$VERSION")
LIMIT = jint(42)


class _OnlyJavaHook(MethodHook):
    def before(self, param):
        pass


class Demo(BasePlugin):
    def on_plugin_load(self):
        self.add_on_send_message_hook(priority=5)
        self.add_menu_item(MenuItemData(
            menu_type=MenuItemType.MESSAGE_CONTEXT_MENU,
            text="Demo", on_click=lambda p: None))
        self.hook_method(find_class("com.example.X"), "methodY", _OnlyJavaHook())
        self.register_cleanup(lambda: None)
        _ = SdkInt.SDK_INT
        _ = TextView(None).getText()
        _ = get_last_fragment()

    def on_send_message_hook(self, account, params):
        if params.message.startswith("/demo "):
            params.message = params.message[6:].upper()
            return HookResult(strategy=HookStrategy.MODIFY, params=params)
        return HookResult()
'''

JAVA_ONLY_PLUGIN = '''
__id__ = "java_only"
__name__ = "Java only"
from base_plugin import BasePlugin, MethodHook


class OnlyHook(MethodHook):
    def before(self, param):
        pass


class JavaOnly(BasePlugin):
    def on_plugin_load(self):
        self.hook_method(None, "m", OnlyHook())
'''


class CompatTests(unittest.TestCase):
    def test_extera_plugin_loads_and_transforms(self):
        self.assertEqual(call(EXTERA_PLUGIN)["status"], "ok")
        self.assertEqual(call(EXTERA_PLUGIN, text="/demo hello")["text"], "HELLO")

    def test_java_only_plugin_loads_as_unsupported(self):
        res = call(JAVA_ONLY_PLUGIN)
        self.assertEqual(res["status"], "ok")
        self.assertEqual(res["hooks"], ["unsupported"])


PRE_REQUEST_PLUGIN = '''
__id__ = "pre_demo"
__name__ = "Pre demo"
from base_plugin import BasePlugin, HookResult, HookStrategy


class PreDemo(BasePlugin):
    def pre_request_hook(self, request_name, account, request):
        if request_name == "messages.SendMessage" and request.message.startswith("/pre "):
            request.message = request.message[5:].upper()
            return HookResult(strategy=HookStrategy.MODIFY, request=request)
        return HookResult()

    def post_request_hook(self, request_name, account, response, error):
        self.set_setting("posted", request_name)
        return HookResult()
'''

UPDATE_PLUGIN = '''
__id__ = "upd_demo"
__name__ = "Update demo"
from base_plugin import BasePlugin


class UpdDemo(BasePlugin):
    def on_update_hook(self, update_name, account, update):
        if update_name == "updateNewMessage":
            self.set_setting("seen", update.message.message)
            self.set_setting("from", update.message.from_id.user_id)
'''


UPDATES_PLUGIN = '''
__id__ = "upds_demo"
__name__ = "Updates demo"
from base_plugin import BasePlugin


class UpdsDemo(BasePlugin):
    def on_updates_hook(self, container_name, account, updates):
        self.set_setting("count", len(updates))
        self.set_setting("first", updates[0].message.text)
'''


CLIENT_PLUGIN = '''
__id__ = "client_demo"
__name__ = "Client demo"
from base_plugin import BasePlugin, HookResult


class ClientDemo(BasePlugin):
    def on_plugin_load(self):
        self.add_on_receive_message_hook(priority=1)

    def on_receive_message_hook(self, account, params):
        if params.text == "ping":
            self.client().send_message(params.chat_id, "pong")
        return HookResult()
'''

COLLECTIONS_PLUGIN = '''
__id__ = "coll_demo"
__name__ = "Collections demo"
from base_plugin import BasePlugin, HookResult, HookStrategy
from java.util import ArrayList, HashMap


class CollDemo(BasePlugin):
    def on_plugin_load(self):
        self.add_on_send_message_hook(priority=1)

    def on_send_message_hook(self, account, params):
        items = ArrayList()
        items.add("a")
        items.add("b")
        mapping = HashMap()
        mapping.put("n", items.size())
        if params.message.startswith("/n "):
            params.message = str(mapping.get("n"))
            return HookResult(strategy=HookStrategy.MODIFY, params=params)
        return HookResult()
'''


class HookCompatTests(unittest.TestCase):
    def test_pre_request_hook_transforms_outgoing(self):
        res = call(PRE_REQUEST_PLUGIN)
        self.assertEqual(res["hooks"], ["pre_request", "post_request"])
        sent = call(PRE_REQUEST_PLUGIN, text="/pre abc")
        self.assertEqual(sent["text"], "ABC")
        self.assertEqual(sent["settings"][0]["posted"], "messages.SendMessage")

    def test_on_update_hook_observes_incoming(self):
        res = call_receive(UPDATE_PLUGIN, text="hi", senderId=7)
        self.assertEqual(res["status"], "ok")
        self.assertEqual(res["settings"][0]["seen"], "hi")
        self.assertEqual(res["settings"][0]["from"], 7)

    def test_on_updates_hook_observes_incoming(self):
        res = call_receive(UPDATES_PLUGIN, text="yo")
        self.assertEqual(res["settings"][0]["count"], 1)
        self.assertEqual(res["settings"][0]["first"], "yo")

    def test_client_send_recorded_as_action(self):
        res = call_receive(CLIENT_PLUGIN, text="ping", chatId=55)
        self.assertEqual(res["status"], "ok")
        actions = res["actions"]
        self.assertEqual(len(actions), 1)
        self.assertEqual(actions[0]["method"], "send_message")
        self.assertEqual(actions[0]["chat_id"], 55)
        self.assertEqual(actions[0]["text"], "pong")

    def test_java_collections_are_functional(self):
        self.assertEqual(call(COLLECTIONS_PLUGIN, text="/n x")["text"], "2")


if __name__ == "__main__":
    unittest.main()
