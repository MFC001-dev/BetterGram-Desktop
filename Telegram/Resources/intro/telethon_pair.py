"""Private stdin/stdout bridge for BetterGram's Telethon login dialog."""

import asyncio
import base64
import json
from pathlib import Path
import sqlite3
import struct
import sys


def tell(status, **fields):
    print(json.dumps({"status": status, **fields}), flush=True)


def local_session(path: Path):
    from telethon.sessions import StringSession

    with path.open("rb") as file:
        header = file.read(16)
        if header == b"SQLite format 3\x00":
            return str(path)
        # A string session is short. Limit the read before decoding text.
        data = header + file.read(4096 - len(header) + 1)
    if len(data) > 4096:
        raise ValueError("Неподдерживаемый формат сессии.")
    value = data.decode("utf-8-sig").strip()
    if not value:
        raise ValueError("Файл сессии пуст.")
    return StringSession(value)


async def pair(request):
    try:
        from telethon import TelegramClient, errors, functions
    except ImportError:
        tell("missing_telethon")
        return

    path = Path(request["path"])
    if path.suffix != ".session" or not path.is_file():
        tell("invalid_session")
        return

    try:
        session = local_session(path)
    except (ValueError, struct.error):
        tell("invalid_session")
        return

    client = TelegramClient(
        session, request["api_id"], request["api_hash"],
        receive_updates=False, request_retries=0, connection_retries=0,
        flood_sleep_threshold=0,
    )
    client.session.save_entities = False
    try:
        await asyncio.wait_for(client.connect(), 20)
        account = await asyncio.wait_for(client.get_me(), 15)
        if not account or account.bot:
            tell("invalid_session")
            return
        tell("ready", user_id=str(account.id))
        while True:
            line = await asyncio.to_thread(sys.stdin.readline)
            if not line:
                return
            token = base64.b64decode(line.strip(), altchars=b"-_", validate=True)
            try:
                await asyncio.wait_for(
                    client(functions.auth.AcceptLoginTokenRequest(token)), 15
                )
            except errors.AuthTokenExpiredError:
                tell("expired")
                continue
            break
    except errors.RPCError:
        tell("telegram_error")
        return
    finally:
        await client.disconnect()
    tell("accepted")


if __name__ == "__main__":
    try:
        asyncio.run(pair(json.loads(sys.stdin.readline())))
    except (TimeoutError, OSError, ValueError, sqlite3.Error):
        tell("connection_error")
