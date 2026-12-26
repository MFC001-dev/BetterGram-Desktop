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

exteraGram compatibility: most .plugin files are written for the Android
exteraGram/AyuGram client and import Java/Android modules. Those imports
are satisfied by inert stubs (see _StubFinder) so that the plugin loads
and its pure-Python message-hook logic still runs; calls into Android UI
or Java method hooks registered through stub APIs simply do nothing on
the desktop. A plugin whose only hooks are Java/Xposed hooks loads as
"unsupported" and has no effect here.

Beyond on_send_message_hook, the other exteraGram message entry points
are dispatched with synthetic desktop objects: pre_request_hook (can
modify/cancel the outgoing "messages.SendMessage" text),
post_request_hook (informational), on_update_hook("updateNewMessage")
and on_updates_hook (observe incoming messages; the delivered text
cannot change, same as receive hooks). self.client()/get_client() calls
are recorded and returned as "actions" in the result; the desktop side
currently ignores them, so they do not take effect yet. java.util
collections (ArrayList/HashMap) and java.lang wrappers are functional.
"""
from __future__ import annotations

import ast
import contextlib
from dataclasses import dataclass
from enum import Enum, auto
import importlib.abc
import importlib.machinery
import inspect
import io
import json
import re
import sys
from types import ModuleType, SimpleNamespace


class _InertInstance:
    """Inert stand-in for Java/Android objects: every use is a no-op."""

    def __getattr__(self, name):
        if name.startswith("__"):
            raise AttributeError(name)

        def _call(*args, **kwargs):
            return _InertInstance()

        return _call

    def __call__(self, *args, **kwargs):
        return _InertInstance()

    def __iter__(self):
        return iter(())

    def __len__(self):
        return 0

    def __bool__(self):
        return False

    def __contains__(self, item):
        return False

    def __getitem__(self, key):
        return _InertInstance()

    def __int__(self):
        return 0

    def __float__(self):
        return 0.0

    def __str__(self):
        return ""

    __repr__ = __str__


class _InertMeta(type):
    def __getattr__(cls, name):
        if name.startswith("__"):
            raise AttributeError(name)
        return _inert_class(name)

    def __call__(cls, *args, **kwargs):
        return _InertInstance()


_inert_cache = {}


def _inert_class(name="Inert"):
    safe = "".join(c if c.isalnum() or c == "_" else "_" for c in str(name)) or "Inert"
    if safe not in _inert_cache:
        _inert_cache[safe] = _InertMeta(safe, (), {})
    return _inert_cache[safe]


class _StubModule(ModuleType):
    """Module that fabricates an inert class for any missing attribute."""

    def __getattr__(self, name):
        if name.startswith("__"):
            raise AttributeError(name)
        value = _inert_class(name)
        setattr(self, name, value)
        return value


# Import roots provided by the Android exteraGram/AyuGram runtime. Any
# submodule of these roots is fabricated as an inert stub module so that
# plugin top-level imports succeed on the desktop.
_STUB_ROOTS = (
    "java", "android", "androidx", "com", "org.telegram", "de.robv",
    "ui", "client_utils", "hook_utils", "file_utils", "extera_utils",
    "intents", "plugin_settings", "log_utils",
)


def _is_stub_root(fullname):
    return any(
        fullname == root or fullname.startswith(root + ".")
        or root.startswith(fullname + ".")
        for root in _STUB_ROOTS)


class _StubLoader(importlib.abc.Loader):
    def create_module(self, spec):
        return _StubModule(spec.name)

    def exec_module(self, module):
        module.__path__ = []


class _StubFinder(importlib.abc.MetaPathFinder):
    def find_spec(self, fullname, path=None, target=None):
        if not _is_stub_root(fullname):
            return None
        return importlib.machinery.ModuleSpec(fullname, _StubLoader(), is_package=True)


sys.meta_path.insert(0, _StubFinder())


def _stub_module(name):
    mod = _StubModule(name)
    mod.__path__ = []
    sys.modules[name] = mod
    return mod


def _num_convert(func):
    def convert(value=0, *args, **kwargs):
        try:
            return func(value)
        except Exception:
            return func(0)

    return convert


# Chaquopy bridge surface: from java import jclass, jarray, cast, ...
_java = _stub_module("java")
_java.jclass = lambda name=None, *a, **k: _inert_class(str(name or "JavaClass"))
_java.jarray = lambda *a, **k: _InertInstance()
_java.cast = lambda cls, obj=None, *a, **k: obj
_java.dynamic_proxy = lambda *a, **k: _InertInstance()
_java.jint = _num_convert(int)
_java.jlong = _num_convert(int)
_java.jbyte = _num_convert(int)
_java.jshort = _num_convert(int)
_java.jfloat = _num_convert(float)
_java.jdouble = _num_convert(float)
_java.jboolean = lambda value=True, *a, **k: bool(value)
_java.jchar = lambda value="\0", *a, **k: str(value)[:1]

_android_utils = _stub_module("android_utils")
_android_utils.log = lambda *args, **kwargs: None
_android_utils.run_on_ui_thread = lambda *args, **kwargs: _InertInstance()
_android_utils.copy_to_clipboard = lambda *args, **kwargs: None

# Recorded client() actions for the current job (the desktop side does
# not execute them yet; they are returned under the "actions" key).
_actions = []


def _jsonable(value, depth=0):
    if value is None or isinstance(value, (str, int, float, bool)):
        return value
    if depth > 4:
        return "..."
    if isinstance(value, (list, tuple, set)):
        return [_jsonable(item, depth + 1) for item in value]
    if isinstance(value, dict):
        return {str(key)[:80]: _jsonable(item, depth + 1)
                for key, item in list(value.items())[:50]}
    return str(value)[:200]


class _ArrayList(list):
    """Functional java.util.ArrayList stand-in."""

    def add(self, item):
        self.append(item)

    def addAll(self, items):
        self.extend(items)

    def get(self, index):
        return self[index]

    def size(self):
        return len(self)

    def isEmpty(self):
        return len(self) == 0

    def contains(self, item):
        return item in self

    def toArray(self, *args):
        return list(self)

    def iterator(self):
        return iter(self)


class _HashMap(dict):
    """Functional java.util.HashMap stand-in."""

    def put(self, key, value):
        previous = self.get(key)
        self[key] = value
        return previous

    def get(self, key, default=None):
        return super().get(key, default)

    def containsKey(self, key):
        return key in self

    def keySet(self):
        return list(self.keys())

    def values_list(self):
        return list(self.values())


class _JavaBoolean:
    def __init__(self, value=True, *args, **kwargs):
        self._value = bool(value)

    @staticmethod
    def valueOf(value=True, *args, **kwargs):
        return _JavaBoolean(value)

    def booleanValue(self):
        return self._value

    def toString(self):
        return "true" if self._value else "false"

    def __bool__(self):
        return self._value

    def __eq__(self, other):
        if isinstance(other, _JavaBoolean):
            return self._value == other._value
        return self._value == other

    def __hash__(self):
        return hash(self._value)

    def __repr__(self):
        return self.toString()


class _JavaInteger(int):
    @staticmethod
    def valueOf(value=0, *args, **kwargs):
        try:
            return _JavaInteger(int(value))
        except Exception:
            return _JavaInteger(0)

    def intValue(self):
        return int(self)

    def longValue(self):
        return int(self)

    def toString(self):
        return str(int(self))


class _JavaFloat(float):
    @staticmethod
    def valueOf(value=0, *args, **kwargs):
        try:
            return _JavaFloat(float(value))
        except Exception:
            return _JavaFloat(0.0)

    def floatValue(self):
        return float(self)

    def doubleValue(self):
        return float(self)

    def toString(self):
        return str(float(self))


class _JavaString(str):
    @staticmethod
    def valueOf(value="", *args, **kwargs):
        return _JavaString(str(value))

    def length(self):
        return len(self)

    def isEmpty(self):
        return len(self) == 0

    def toString(self):
        return str(self)


_java_util = _stub_module("java.util")
_java_util.ArrayList = _ArrayList
_java_util.HashMap = _HashMap
_java_util.HashSet = set
_java_util.LinkedHashMap = _HashMap
_java_util.LinkedList = _ArrayList
_java.util = _java_util

_java_lang = _stub_module("java.lang")
_java_lang.Boolean = _JavaBoolean
_java_lang.Integer = _JavaInteger
_java_lang.Long = _JavaInteger
_java_lang.Float = _JavaFloat
_java_lang.Double = _JavaFloat
_java_lang.String = _JavaString
_java_lang.Character = _JavaString
_java.lang = _java_lang

_client_utils = _stub_module("client_utils")
_client_utils.get_client = lambda account=None, *a, **k: _DesktopClient(_actions, account)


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


class PluginError(Exception):
    def __init__(self, message="", plugin_id=None):
        super().__init__(message)
        self.plugin_id = plugin_id


class IntentHookType(Enum):
    BEFORE = 0
    AFTER = 1


class AppEvent(Enum):
    START = auto()
    STOP = auto()
    PAUSE = auto()
    RESUME = auto()


class MenuItemType(Enum):
    MESSAGE_CONTEXT_MENU = auto()
    DRAWER_MENU = auto()
    MAIN_MENU = auto()
    CHAT_ACTION_MENU = auto()
    PROFILE_ACTION_MENU = auto()


@dataclass
class MenuItemData:
    menu_type: object = None
    text: str = ""
    on_click: object = None
    item_id: object = None
    icon: object = None
    subtext: object = None
    condition: object = None
    priority: int = 0
    on_long_click: object = None


@dataclass
class HookFilterData:
    filter_type: str = ""
    arg_index: object = None
    or_filters: object = None
    mvel_expression: object = None
    instance_of: object = None
    object: object = None

    def to_java_filter(self):
        return _InertInstance()


class HookFilter(Enum):
    RESULT_IS_NULL = auto()
    RESULT_IS_TRUE = auto()
    RESULT_IS_FALSE = auto()
    RESULT_NOT_NULL = auto()

    @property
    def filter_data(self):
        return HookFilterData(filter_type=self.name)


class XposedHook:
    def __init__(self, *args, **kwargs):
        pass

    def before(self, param=None):
        pass

    def after(self, param=None):
        pass


class MethodHook(XposedHook):
    pass


class MethodReplacement(XposedHook):
    def replace(self, param=None):
        pass


class PartialChain:
    pass


_DEFAULT_LOGGER = _InertInstance()


class _PeerRef:
    """Synthetic TLRPC peer reference (PeerUser/PeerChat/PeerChannel)."""

    def __init__(self, user_id=None, chat_id=None, channel_id=None):
        self.user_id = user_id
        self.chat_id = chat_id
        self.channel_id = channel_id

    @property
    def peer_id(self):
        for value in (self.user_id, self.chat_id, self.channel_id):
            if value is not None:
                return value
        return None

    def __int__(self):
        return int(self.peer_id or 0)

    def __eq__(self, other):
        if isinstance(other, _PeerRef):
            return (self.user_id, self.chat_id, self.channel_id) == \
                (other.user_id, other.chat_id, other.channel_id)
        return self.peer_id == other

    def __hash__(self):
        return hash((self.user_id, self.chat_id, self.channel_id))

    def __repr__(self):
        return "_PeerRef(user_id=%r, chat_id=%r, channel_id=%r)" % (
            self.user_id, self.chat_id, self.channel_id)


def _peer_ref(chat_id):
    if chat_id is None:
        return _PeerRef()
    try:
        numeric = int(chat_id)
    except Exception:
        return _PeerRef()
    if numeric < 0:
        return _PeerRef(chat_id=-numeric)
    return _PeerRef(user_id=numeric)


class _SyntheticMessage:
    """Synthetic TLRPC message; .message/.text alias the message text."""

    def __init__(self, text="", msg_id=0, sender_id=None, chat_id=None):
        self._text = text
        self.id = msg_id
        self.from_id = _PeerRef(user_id=sender_id) if sender_id is not None else None
        self.peer_id = _peer_ref(chat_id)
        self.date = 0
        self.entities = []
        self.media = None
        self.fwd_from = None
        self.via_bot_id = None
        self.reply_to_msg_id = 0
        self.grouped_id = None
        self.post = False
        self.silent = False
        self.pinned = False
        self.views = None
        self.edit_date = None
        self.restrictions = []
        self.ttl_period = 0

    @property
    def message(self):
        return self._text

    @message.setter
    def message(self, value):
        self._text = value

    @property
    def text(self):
        return self._text

    @text.setter
    def text(self, value):
        self._text = value

    @property
    def msg_id(self):
        return self.id

    @msg_id.setter
    def msg_id(self, value):
        self.id = value

    def __repr__(self):
        return "_SyntheticMessage(id=%r)" % (self.id,)


class _UpdateNewMessage:
    """Synthetic TL updateNewMessage wrapper."""

    def __init__(self, message):
        self.message = message
        self.pts = 0
        self.pts_count = 0


class _SendMessageRequest:
    """Synthetic messages.SendMessage request; .message/.text alias."""

    def __init__(self, text="", chat_id=None):
        self._text = text
        self.peer = _peer_ref(chat_id)
        self.random_id = 0
        self.reply_to_msg_id = 0
        self.entities = []
        self.schedule_date = 0
        self.no_webpage = False
        self.silent = False
        self.clear_draft = False
        self.send_as = None

    @property
    def message(self):
        return self._text

    @message.setter
    def message(self, value):
        self._text = value

    @property
    def text(self):
        return self._text

    @text.setter
    def text(self, value):
        self._text = value


class _SendResponse:
    """Synthetic successful response for a send operation."""

    def __init__(self, text="", chat_id=None):
        message = _SyntheticMessage(text, 0, None, chat_id)
        self.updates = [_UpdateNewMessage(message)]
        self.users = []
        self.chats = []


class _ClientCall:
    """Callable placeholder for unknown client methods; inert like _InertInstance but records the call."""

    def __init__(self, actions, account, name):
        self._actions = actions
        self._account = account
        self._name = name

    def __call__(self, *args, **kwargs):
        self._actions.append(dict(
            method=self._name,
            args=[_jsonable(arg) for arg in args],
            kwargs={str(key)[:80]: _jsonable(value) for key, value in kwargs.items()}))
        return _InertInstance()

    def __getattr__(self, name):
        if name.startswith("__"):
            raise AttributeError(name)
        return _ClientCall(self._actions, self._account, self._name + "." + name)

    def __int__(self):
        return 0

    def __float__(self):
        return 0.0

    def __str__(self):
        return ""

    __repr__ = __str__

    def __bool__(self):
        return False

    def __len__(self):
        return 0

    def __iter__(self):
        return iter(())


class _DesktopClient:
    """Stand-in for exteraGram AccountClient. Send calls are recorded
    into the job actions (returned to the desktop side, which currently
    ignores them); everything else is inert."""

    def __init__(self, actions, account=None):
        self._actions = actions
        self._account = account
        self.account = account

    def _record_send(self, method, chat_id, text, args, kwargs):
        self._actions.append(dict(
            method=method,
            chat_id=_jsonable(chat_id),
            text=_jsonable(text),
            args=[_jsonable(arg) for arg in args],
            kwargs={str(key)[:80]: _jsonable(value) for key, value in kwargs.items()}))
        return _SyntheticMessage(text if isinstance(text, str) else "", 0,
                                 self._account, chat_id)

    def send_message(self, chat_id=None, text=None, *args, **kwargs):
        if text is None:
            text = kwargs.get("message", "")
        return self._record_send("send_message", chat_id, text, args, kwargs)

    def send_text(self, chat_id=None, text=None, *args, **kwargs):
        if text is None:
            text = kwargs.get("message", "")
        return self._record_send("send_text", chat_id, text, args, kwargs)

    def __getattr__(self, name):
        if name.startswith("__"):
            raise AttributeError(name)
        return _ClientCall(self._actions, self._account, name)


def _overrides(plugin, name):
    """True when the plugin class (not BasePlugin) defines `name`."""
    for cls in type(plugin).__mro__:
        if cls is BasePlugin:
            return False
        if name in cls.__dict__:
            return True
    return False


class BasePlugin:
    _registrations = 0

    def _register(self):
        self._registrations = getattr(type(self), "_registrations", 0) \
            if "_registrations" not in self.__dict__ else self.__dict__["_registrations"]
        self._registrations += 1

    def on_plugin_load(self):
        pass

    def on_plugin_unload(self):
        for cleanup in self.__dict__.get("_cleanups", []) or []:
            try:
                cleanup()
            except Exception:
                pass
        self._cleanups = []

    def on_send_message_hook(self, account, params):
        return HookResult()

    def add_on_send_message_hook(self, priority=0):
        self._register()
        self._priority = int(priority)

    def on_receive_message_hook(self, account, params):
        return HookResult()

    def add_on_receive_message_hook(self, priority=0):
        self._register()
        self._receive_priority = int(priority)

    # --- exteraGram API surface with no desktop equivalent: registrations
    # are accepted and recorded, the behavior itself is a no-op. ---
    def register_cleanup(self, cleanup):
        self._register()
        cleanups = self.__dict__.setdefault("_cleanups", [])
        cleanups.append(cleanup)

    def create_settings(self):
        return []

    def on_app_event(self, event_type):
        pass

    def pre_request_hook(self, request_name, account, request):
        return HookResult()

    def post_request_hook(self, request_name, account, response, error):
        return HookResult()

    def on_update_hook(self, update_name, account, update):
        return HookResult()

    def on_updates_hook(self, container_name, account, updates):
        return HookResult()

    def add_hook(self, name=None, match_substring=False, priority=0):
        self._register()
        self.__dict__.setdefault("_hook_names", []).append(str(name)[:80])

    def remove_hook(self, name=None):
        pass

    def add_file_hook(self, file_info=None):
        self._register()

    def remove_file_hook(self, *args, **kwargs):
        pass

    def add_intent_hook(self, info=None, type=None):
        self._register()

    def remove_intent_hook(self, handler_id=None):
        pass

    def hook_method(self, *args, **kwargs):
        self._register()
        return _InertInstance()

    def hook_all_methods(self, *args, **kwargs):
        self._register()
        return _InertInstance()

    def hook_all_constructors(self, *args, **kwargs):
        self._register()
        return _InertInstance()

    def unhook_method(self, unhook=None):
        pass

    def hook_call_site(self, *args, **kwargs):
        self._register()
        return _InertInstance()

    def hook_field_read(self, *args, **kwargs):
        self._register()
        return _InertInstance()

    def hook_field_write(self, *args, **kwargs):
        self._register()
        return _InertInstance()

    def hook_string_constant(self, *args, **kwargs):
        self._register()
        return _InertInstance()

    def hook_return_value(self, *args, **kwargs):
        self._register()
        return _InertInstance()

    def unhook_partial(self, handle=None):
        pass

    def add_menu_item(self, menu_item_data=None):
        self._register()
        return "desktop_menu_item"

    def remove_menu_item(self, item_id=None):
        return True

    def client(self, account=None):
        if account is None:
            account = self.__dict__.get("_account")
        return _DesktopClient(_actions, account)

    @property
    def logger(self):
        return self.__dict__.get("_logger", _DEFAULT_LOGGER)

    @logger.setter
    def logger(self, value):
        self.__dict__["_logger"] = value

    def __getattr__(self, name):
        # exteraGram plugins call many runtime-specific helpers during
        # load. Return an inert registrar instead of crashing the load;
        # message-hook logic that only uses documented params/settings
        # still runs. Dunder lookups stay honest AttributeErrors.
        if name.startswith("__"):
            raise AttributeError(name)

        def _inert_method(*args, **kwargs):
            self._register()
            return _InertInstance()

        return _inert_method

    def get_setting(self, key, default=None):
        return (self.__dict__.get("_settings") or {}).get(key, default)

    def set_setting(self, key, value, reload_settings=False):
        self.__dict__.setdefault("_settings", {})[key] = value

    def export_settings(self):
        return dict(self.__dict__.get("_settings") or {})

    def import_settings(self, settings, reload_settings=True):
        if isinstance(settings, dict):
            self._settings.update(settings)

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


def _register_base_plugin():
    mod = _stub_module("base_plugin")
    for name, value in {
        "BasePlugin": BasePlugin,
        "HookResult": HookResult,
        "HookStrategy": HookStrategy,
        "PluginError": PluginError,
        "IntentHookType": IntentHookType,
        "AppEvent": AppEvent,
        "MenuItemType": MenuItemType,
        "MenuItemData": MenuItemData,
        "HookFilter": HookFilter,
        "HookFilterData": HookFilterData,
        "XposedHook": XposedHook,
        "MethodHook": MethodHook,
        "MethodReplacement": MethodReplacement,
        "PartialChain": PartialChain,
    }.items():
        setattr(mod, name, value)
    return mod


_register_base_plugin()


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
    if not isinstance(pid, str) or not re.fullmatch(r"[a-zA-Z0-9_.-]{1,80}", pid):
        raise ValueError("Invalid __id__")
    if meta.get("__requirements__"):
        raise ValueError("External packages are unsupported")
    permissions = meta.get("__permissions__", [])
    if not isinstance(permissions, list) or not all(
            isinstance(item, str) and item in ALLOWED_PERMISSIONS
            for item in permissions):
        raise ValueError("Invalid __permissions__")
    mod_name = "local_" + re.sub(r"[^0-9A-Za-z_]", "_", pid)
    mod = module(mod_name, __file__=pid + ".plugin")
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
    plugin._registrations = 0
    plugin._cleanups = []
    plugin.permissions = list(permissions)
    # getattr_static: BasePlugin.__getattr__ fabricates inert methods for
    # unknown attributes, so a plain getattr default would never trigger.
    schema, defaults = validate_settings_schema(
        inspect.getattr_static(plugin, "settings_schema", None))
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
    plugin._has_pre_request = _overrides(plugin, "pre_request_hook")
    plugin._has_post_request = _overrides(plugin, "post_request_hook")
    plugin._has_update = _overrides(plugin, "on_update_hook")
    plugin._has_updates = _overrides(plugin, "on_updates_hook")
    if not (plugin._has_send or plugin._has_receive or plugin._has_pre_request
            or plugin._has_update or plugin._has_updates
            or plugin._registrations > 0):
        raise ValueError("Missing message hook")
    return plugin


def handle(job):
    loaded = []
    _actions.clear()
    try:
        for spec in job["plugins"]:
            plugin = load(spec)
            plugin._account = job.get("account")
            if any(other.id == plugin.id for other in loaded):
                raise ValueError("Duplicate plugin ID")
            loaded.append(plugin)
        if not loaded:
            raise ValueError("No plugins")
        if job["op"] == "check":
            hooks = [name for name, present in (
                ("send", plugin._has_send),
                ("receive", plugin._has_receive),
                ("pre_request", plugin._has_pre_request),
                ("update", plugin._has_update),
                ("updates", plugin._has_updates),
                ("post_request", plugin._has_post_request)) if present]
            if not hooks:
                # Registered only Java/Android-side hooks: loads, but has
                # no effect on the desktop.
                hooks = ["unsupported"]
            return dict(
                status="ok", id=plugin.id, name=plugin.name,
                version=plugin.version, permissions=plugin.permissions,
                settings_schema=plugin.settings_schema,
                settings=plugin._settings,
                hooks=hooks, actions=list(_actions))
        if job["op"] == "receive":
            params = SimpleNamespace(
                message=job.get("text", ""),
                text=job.get("text", ""),
                chatId=job.get("chatId"),
                chat_id=job.get("chatId"),
                peerId=job.get("chatId"),
                peer_id=job.get("chatId"),
                senderId=job.get("senderId"),
                messageId=job.get("messageId"),
                account=job["account"],
                attachments=job.get("attachments", []),
            )
            if any(item._has_update or item._has_updates for item in loaded):
                message_obj = _SyntheticMessage(
                    params.text, job.get("messageId"),
                    job.get("senderId"), job.get("chatId"))
                update_obj = _UpdateNewMessage(message_obj)
                update_plugins = [item for item in loaded
                                  if item._has_update or item._has_updates]
                for plugin in sorted(
                        update_plugins,
                        key=lambda item: -(item._receive_priority or 0)):
                    if plugin._has_update:
                        plugin.on_update_hook(
                            "updateNewMessage", job["account"], update_obj)
                    if plugin._has_updates:
                        plugin.on_updates_hook(
                            "updates", job["account"], [update_obj])
                params.text = params.message = message_obj.message
            receivers = [item for item in loaded if item._has_receive]
            for plugin in sorted(receivers, key=lambda item: -item._receive_priority):
                result = plugin.on_receive_message_hook(job["account"], params)
                if result is None or result.strategy == HookStrategy.DEFAULT:
                    continue
                if result.strategy == HookStrategy.CANCEL:
                    break
                if result.strategy not in (HookStrategy.MODIFY, HookStrategy.MODIFY_FINAL):
                    raise ValueError("Unsupported strategy")
                effective = result.params if result.params is not None else params
                text = effective.text
                if not isinstance(text, str) or len(text) > 65536:
                    raise ValueError("Invalid incoming text")
                params.text = text
                params.message = text
                if result.strategy == HookStrategy.MODIFY_FINAL:
                    break
            return dict(status="ok", settings=[p._settings for p in loaded],
                        actions=list(_actions))
        if job["op"] != "send":
            raise ValueError("Unknown operation")
        text = job["text"]
        status = "ok"
        senders = [item for item in loaded if item._has_send]
        for plugin in sorted(senders, key=lambda item: -item._priority):
            params = SimpleNamespace(
                message=text,
                text=text,
                account=job.get("account"),
                chatId=job.get("chatId"),
                chat_id=job.get("chatId"),
                peerId=job.get("chatId"),
                peer_id=job.get("chatId"),
                senderId=job.get("senderId"),
                messageId=job.get("messageId"),
                attachments=job.get("attachments", []),
            )
            result = plugin.on_send_message_hook(job["account"], params)
            if result is None or result.strategy == HookStrategy.DEFAULT:
                continue
            if result.strategy == HookStrategy.CANCEL:
                status = "cancel"
                break
            if result.strategy not in (HookStrategy.MODIFY, HookStrategy.MODIFY_FINAL):
                raise ValueError("Unsupported strategy")
            effective = result.params if result.params is not None else params
            text = effective.message
            if not isinstance(text, str) or not text.strip() or len(text) > 65536:
                raise ValueError("Invalid outgoing text")
            if result.strategy == HookStrategy.MODIFY_FINAL:
                break
        if status == "ok":
            pre_plugins = [item for item in loaded if item._has_pre_request]
            for plugin in sorted(pre_plugins, key=lambda item: -(item._priority or 0)):
                request = _SendMessageRequest(text, job.get("chatId"))
                result = plugin.pre_request_hook(
                    "messages.SendMessage", job["account"], request)
                if result is not None and result.strategy == HookStrategy.CANCEL:
                    status = "cancel"
                    break
                effective = result.request if (
                    result is not None and result.request is not None) else request
                new_text = effective.message
                if not isinstance(new_text, str) or not new_text.strip() \
                        or len(new_text) > 65536:
                    raise ValueError("Invalid outgoing text")
                text = new_text
                if result is not None and result.strategy == HookStrategy.MODIFY_FINAL:
                    break
        if status == "ok":
            for plugin in loaded:
                if plugin._has_post_request:
                    plugin.post_request_hook(
                        "messages.SendMessage", job["account"],
                        _SendResponse(text, job.get("chatId")), None)
        return dict(status=status, text=text, settings=[p._settings for p in loaded],
                    actions=list(_actions))
    finally:
        for plugin in reversed(loaded):
            try:
                plugin.on_plugin_unload()
            except Exception:
                pass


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
