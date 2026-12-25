"""One trusted outgoing-text operation in a fresh Python process. Not a sandbox."""
from __future__ import annotations

import ast
import contextlib
from dataclasses import dataclass
from enum import Enum, auto
import io
import json
import re
import sys
from types import ModuleType, SimpleNamespace


class HookStrategy(Enum):
    DEFAULT = auto()
    MODIFY = auto()
    MODIFY_FINAL = auto()
    CANCEL = auto()


@dataclass
class HookResult:
    strategy: HookStrategy = HookStrategy.DEFAULT
    request: object = None
    response: object = None
    update: object = None
    updates: object = None
    error: object = None
    params: object = None


class BasePlugin:
    def on_plugin_load(self):
        pass

    def on_plugin_unload(self):
        pass

    def on_send_message_hook(self, account, params):
        return HookResult()

    def add_on_send_message_hook(self, priority=0):
        self._priority = int(priority)

    def get_setting(self, key, default=None):
        return self._settings.get(key, default)

    def set_setting(self, key, value, reload_settings=False):
        self._settings[key] = value

    def log(self, *args, **kwargs):
        pass  # Do not persist messages, even for debugging.


def module(name, **attrs):
    obj = ModuleType(name)
    vars(obj).update(attrs)
    sys.modules[name] = obj
    return obj


module("base_plugin", BasePlugin=BasePlugin, HookResult=HookResult, HookStrategy=HookStrategy)
module("android_utils", log=lambda *a, **kw: None)


def load(spec):
    source = spec["source"]
    tree = ast.parse(source, filename="local.plugin")
    meta = {}
    for node in tree.body:
        if isinstance(node, ast.Assign) and len(node.targets) == 1:
            name = getattr(node.targets[0], "id", "")
            if name in {"__id__", "__name__", "__version__", "__requirements__"}:
                meta[name] = ast.literal_eval(node.value)
    pid = meta.get("__id__")
    if not isinstance(pid, str) or not re.fullmatch(r"[a-zA-Z0-9_-]{1,80}", pid):
        raise ValueError("Invalid __id__")
    if meta.get("__requirements__"):
        raise ValueError("External packages are unsupported")
    mod = module("local_" + pid, __file__=pid + ".plugin")
    exec(compile(tree, mod.__file__, "exec"), vars(mod))
    classes = [obj for obj in vars(mod).values() if isinstance(obj, type)
               and obj is not BasePlugin and issubclass(obj, BasePlugin)]
    if len(classes) != 1:
        raise ValueError("Expected one BasePlugin class")
    plugin = classes[0]()
    plugin.id = pid
    plugin.name = str(meta.get("__name__", pid))[:100]
    plugin.version = str(meta.get("__version__", ""))[:32]
    plugin._priority = None
    plugin._settings = dict(spec.get("settings", {}))
    plugin.on_plugin_load()
    if plugin._priority is None or type(plugin).on_send_message_hook is BasePlugin.on_send_message_hook:
        raise ValueError("Missing outgoing text hook")
    return plugin


def handle(job):
    loaded = []
    try:
        for spec in job["plugins"]:
            plugin = load(spec)
            if any(other.id == plugin.id for other in loaded):
                raise ValueError("Duplicate plugin ID")
            loaded.append(plugin)
        if not loaded:
            raise ValueError("No plugins")
        if job["op"] == "check":
            return dict(status="ok", id=plugin.id, name=plugin.name, version=plugin.version)
        if job["op"] != "send":
            raise ValueError("Unknown operation")
        text = job["text"]
        status = "ok"
        for plugin in sorted(loaded, key=lambda item: -item._priority):
            params = SimpleNamespace(message=text)
            result = plugin.on_send_message_hook(job["account"], params)
            if result is None or result.strategy == HookStrategy.DEFAULT:
                continue
            if result.strategy == HookStrategy.CANCEL:
                status = "cancel"
                break
            if result.strategy not in (HookStrategy.MODIFY, HookStrategy.MODIFY_FINAL):
                raise ValueError("Unsupported strategy")
            text = result.params.message
            if not isinstance(text, str) or not text.strip() or len(text) > 65536:
                raise ValueError("Invalid outgoing text")
            if result.strategy == HookStrategy.MODIFY_FINAL:
                break
        return dict(status=status, text=text, settings=[p._settings for p in loaded])
    finally:
        for plugin in reversed(loaded):
            plugin.on_plugin_unload()


def main():
    try:
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            response = handle(json.load(sys.stdin.buffer))
            output = json.dumps(response, allow_nan=False).encode("ascii")
            if len(output) > 1024 * 1024:
                raise ValueError("Response too large")
    except BaseException as error:
        # Do not leak exception text, paths or message content into diagnostics.
        code = type(error).__name__
        if isinstance(error, ImportError) and error.name:
            code += " (" + error.name[:80] + ")"
        output = json.dumps(dict(status="error", error=code)).encode("ascii")
    sys.stdout.buffer.write(output)


if __name__ == "__main__":
    main()
