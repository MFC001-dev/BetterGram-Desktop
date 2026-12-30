"""Private stdin/stdout bridge for BetterGram's Telethon login dialog."""

import asyncio
import base64
from contextlib import suppress
import json
from pathlib import Path
import sqlite3
import struct
import sys


def tell(status, **fields):
    print(json.dumps({"status": status, **fields}), flush=True)


def parse_string_session(value):
    from telethon.sessions import StringSession

    value = value.strip()
    if not value or len(value) > 4096:
        raise ValueError("Invalid StringSession length.")
    return StringSession(value)


def local_session(path: Path):
    with path.open("rb") as file:
        header = file.read(16)
        if header == b"SQLite format 3\x00":
            return str(path)
        # A string session is short. Limit the read before decoding text.
        data = header + file.read(4096 - len(header) + 1)
    if len(data) > 4096:
        raise ValueError("Invalid StringSession length.")
    return parse_string_session(data.decode("utf-8-sig"))


async def pair(request):
    try:
        from telethon import TelegramClient, errors, functions
    except ImportError:
        tell("missing_telethon")
        return

    value = request.get("string_session", "")
    try:
        if value:
            session = parse_string_session(value)
        else:
            path = Path(request["path"])
            if not path.is_file():
                tell("unreadable_file")
                return
            session = local_session(path)
    except OSError:
        tell("unreadable_file")
        return
    except (ValueError, struct.error):
        tell("invalid_format")
        return

    try:
        client = TelegramClient(
            session, request["api_id"], request["api_hash"],
            receive_updates=False, request_retries=0, connection_retries=0,
            flood_sleep_threshold=0,
        )
    except sqlite3.Error:
        tell("sqlite_error")
        return
    client.session.save_entities = False
    stage = "connect"
    try:
        await asyncio.wait_for(client.connect(), 20)
        stage = "account"
        account = await asyncio.wait_for(client.get_me(), 15)
        if not account:
            tell("unauthorized")
            return
        if account.bot:
            tell("bot_session")
            return
        tell("ready", user_id=str(account.id))
        while True:
            line = await asyncio.to_thread(sys.stdin.buffer.readline)
            if not line:
                return
            try:
                token = base64.b64decode(line.strip(), altchars=b"-_", validate=True)
            except ValueError:
                tell("expired")
                continue
            stage = "confirm"
            try:
                await asyncio.wait_for(
                    client(functions.auth.AcceptLoginTokenRequest(token)), 15
                )
            except errors.AuthTokenExpiredError:
                tell("expired")
                continue
            break
    except errors.UnauthorizedError:
        tell("unauthorized")
        return
    except TimeoutError:
        tell("timeout", stage=stage)
        return
    except errors.ApiIdInvalidError:
        tell("api_credentials")
        return
    except errors.RPCError:
        tell("telegram_error", stage=stage)
        return
    except OSError:
        tell("connection_error", stage=stage)
        return
    finally:
        # Cleanup failure must not undo a QR token Telegram already accepted.
        with suppress(OSError, sqlite3.Error):
            await client.disconnect()
    tell("accepted")


if __name__ == "__main__":
    try:
        # Qt writes UTF-8 regardless of the current Windows code page.
        asyncio.run(pair(json.loads(sys.stdin.buffer.readline())))
    except sqlite3.Error:
        tell("sqlite_error")
    except (OSError, ValueError):
        tell("connection_error")
