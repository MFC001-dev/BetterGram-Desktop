"""One trusted plugin operation in a fresh Python process. Not a sandbox.

Operations:
  check    load plugins, report metadata/permissions/settings schema;
  send     outgoing-text hooks (can MODIFY/CANCEL the outgoing text);
  receive  incoming-message hooks (async, observe-only: the message is
           already delivered, MODIFY/CANCEL only affect the params seen
           by later plugins in this run, never the displayed message).

Plugins may declare __permissions__ (subset of ALLOWED_PERMISSIONS) and a
settings_schema class attribute {"key": {"type": "bool|int|float|str",
"title": "...", "default": ...}} for UI settings. Nothing here isolates
plugin code from the user's own permissions.
"""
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

    def on_receive_message_hook(self, account, params):
        return HookResult()

    def add_on_receive_message_hook(self, priority=0):
        self._receive_priority = int(priority)

    def get_setting(self, key, default=None):
        return self._settings.get(key, default)

    def set_setting(self, key, value, reload_settings=False):
        self._settings[key] = value

    def log(self, *args, **kwargs):
        pass  # Do not persist messages, even for debugging.


ALLOWED_PERMISSIONS = frozenset(
    {"network", "filesystem", "send_text", "receive_text", "settings"})


def validate_settings_schema(schema):
    """Return (clean_schema, defaults) or raise ValueError."""
    if schema is None:
        return {}, {}
    if not isinstance(schema, dict):
        raise ValueError("Invalid settings_schema")
    clean = {}
    defaults = {}
    for key, spec in schema.items():
        if not isinstance(key, str) or not isinstance(spec, dict):
            raise ValueError("Invalid settings_schema")
        kind = spec.get("type")
        if kind not in ("bool", "int", "float", "str"):
            raise ValueError("Invalid settings_schema")
        default = spec.get("default")
        ok = (kind == "bool" and isinstance(default, bool)) or (
            kind == "int" and isinstance(default, int)
            and not isinstance(default, bool)) or (
            kind == "float" and isinstance(default, (int, float))
            and not isinstance(default, bool)) or (
            kind == "str" and isinstance(default, str))
        if not ok:
            raise ValueError("Invalid settings_schema default")
        if kind == "float":
            default = float(default)
        title = spec.get("title", "")
        clean[key] = dict(
            type=kind, default=default,
            title=str(title)[:100] if isinstance(title, str) else "")
        defaults[key] = default
    return clean, defaults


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
            if name in {"__id__", "__name__", "__version__", "__requirements__",
                        "__permissions__"}:
                meta[name] = ast.literal_eval(node.value)
    pid = meta.get("__id__")
    if not isinstance(pid, str) or not re.fullmatch(r"[a-zA-Z0-9_-]{1,80}", pid):
        raise ValueError("Invalid __id__")
    if meta.get("__requirements__"):
        raise ValueError("External packages are unsupported")
    permissions = meta.get("__permissions__", [])
    if not isinstance(permissions, list) or not all(
            isinstance(item, str) and item in ALLOWED_PERMISSIONS
            for item in permissions):
        raise ValueError("Invalid __permissions__")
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
    plugin._receive_priority = None
    plugin.permissions = list(permissions)
    schema, defaults = validate_settings_schema(
        getattr(plugin, "settings_schema", None))
    plugin.settings_schema = schema
    provided = spec.get("settings", {})
    if not isinstance(provided, dict):
        provided = {}
    if schema:
        merged = dict(defaults)
        merged.update({k: v for k, v in provided.items() if k in schema})
    else:
        merged = dict(provided)
    plugin._settings = merged
    plugin.on_plugin_load()
    plugin._has_send = (
        plugin._priority is not None
        and type(plugin).on_send_message_hook is not BasePlugin.on_send_message_hook)
    plugin._has_receive = (
        plugin._receive_priority is not None
        and type(plugin).on_receive_message_hook is not BasePlugin.on_receive_message_hook)
    if not (plugin._has_send or plugin._has_receive):
        raise ValueError("Missing message hook")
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
            return dict(
                status="ok", id=plugin.id, name=plugin.name,
                version=plugin.version, permissions=plugin.permissions,
                settings_schema=plugin.settings_schema,
                settings=plugin._settings,
                hooks=[name for name, present in (
                    ("send", plugin._has_send),
                    ("receive", plugin._has_receive)) if present])
        if job["op"] == "receive":
            params = SimpleNamespace(
                message=job.get("text", ""),
                text=job.get("text", ""),
                chatId=job.get("chatId"),
                senderId=job.get("senderId"),
                messageId=job.get("messageId"),
                account=job["account"],
                attachments=job.get("attachments", []),
            )
            receivers = [item for item in loaded if item._has_receive]
            for plugin in sorted(receivers, key=lambda item: -item._receive_priority):
                result = plugin.on_receive_message_hook(job["account"], params)
                if result is None or result.strategy == HookStrategy.DEFAULT:
                    continue
                if result.strategy == HookStrategy.CANCEL:
                    break
                if result.strategy not in (HookStrategy.MODIFY, HookStrategy.MODIFY_FINAL):
                    raise ValueError("Unsupported strategy")
                text = result.params.text
                if not isinstance(text, str) or len(text) > 65536:
                    raise ValueError("Invalid incoming text")
                params.text = text
                params.message = text
                if result.strategy == HookStrategy.MODIFY_FINAL:
                    break
            return dict(status="ok", settings=[p._settings for p in loaded])
        if job["op"] != "send":
            raise ValueError("Unknown operation")
        text = job["text"]
        status = "ok"
        senders = [item for item in loaded if item._has_send]
        for plugin in sorted(senders, key=lambda item: -item._priority):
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
