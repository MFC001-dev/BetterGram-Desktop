"""Confirm a BetterGram QR login using an existing local Telethon session."""

import argparse
import asyncio
import base64
import binascii
from contextlib import suppress
import getpass
import re
import sqlite3
import struct
import sys
import warnings
from pathlib import Path


def parse_login_link(link: str) -> bytes:
    match = re.fullmatch(r"tg://login\?token=([A-Za-z0-9_-]{1,2048}={0,2})", link)
    if not match:
        raise ValueError("Нужна ссылка из меню QR-кода BetterGram.")
    encoded = match[1]
    try:
        token = base64.b64decode(
            encoded + "=" * (-len(encoded) % 4), altchars=b"-_", validate=True
        )
    except binascii.Error:
        raise ValueError("Ссылка входа повреждена.") from None
    canonical = base64.urlsafe_b64encode(token).decode()
    if not token or encoded not in (canonical, canonical.rstrip("=")):
        raise ValueError("Ссылка входа повреждена.")
    return token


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


async def authorize(session: Path, api_id: int, api_hash: str) -> int:
    print("Открываю файл сессии…", flush=True)
    from telethon import TelegramClient, errors, functions

    try:
        storage = local_session(session)
    except (ValueError, struct.error):
        print("Нужна база SQLite Telethon или файл с Telethon StringSession.", file=sys.stderr)
        return 1
    client = TelegramClient(
        storage,
        api_id,
        api_hash,
        receive_updates=False,
        connection_retries=0,
        request_retries=0,
        flood_sleep_threshold=0,
    )
    client.session.save_entities = False
    stage = "подключение к Telegram"
    try:
        print("Подключаюсь к Telegram…", flush=True)
        await asyncio.wait_for(client.connect(), timeout=20)
        stage = "проверка аккаунта"
        print("Проверяю аккаунт…", flush=True)
        account = await asyncio.wait_for(client.get_me(), timeout=15)
        if not account or account.bot:
            print("Нужна авторизованная пользовательская сессия Telethon.", file=sys.stderr)
            return 1
        print(f"Telegram ID: {account.id}")
        if input("Подтвердить вход в открытый на этом ПК BetterGram? [y/N] ").strip().lower() != "y":
            return 1
        while True:
            link = secret("Скопируйте свежую ссылку из QR-кода и вставьте сюда (Enter без ссылки — выход): ")
            if not link:
                return 1
            try:
                token = parse_login_link(link)
            except ValueError as error:
                print(error, file=sys.stderr)
                continue
            try:
                stage = "подтверждение QR-входа"
                print("Подтверждаю вход…", flush=True)
                await asyncio.wait_for(
                    client(functions.auth.AcceptLoginTokenRequest(token)),
                    timeout=15,
                )
            except errors.AuthTokenExpiredError:
                print("Ссылка истекла. Скопируйте новую из BetterGram.", file=sys.stderr)
                continue
            print("Вход подтверждён. Завершите проверку, если BetterGram её запросит.")
            return 0
    except asyncio.TimeoutError:
        print(f"Telegram не ответил вовремя. Этап — {stage}.", file=sys.stderr)
        return 1
    except errors.RPCError as error:
        print(f"Telegram отклонил запрос ({type(error).__name__}).", file=sys.stderr)
        return 1
    finally:
        with suppress(asyncio.TimeoutError):
            await asyncio.wait_for(client.disconnect(), timeout=5)


def secret(prompt: str) -> str:
    with warnings.catch_warnings():
        warnings.simplefilter("error", getpass.GetPassWarning)
        return getpass.getpass(prompt).strip()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("session", type=Path, help="Путь к вашему файлу .session")
    args = parser.parse_args()
    session = args.session.expanduser().resolve()
    if session.suffix != ".session" or not session.is_file():
        parser.error("Укажите существующий файл Telethon с расширением .session.")
    try:
        api_id = input("API ID для Telethon: ").strip()
        api_hash = secret("API Hash для Telethon: ")
        if not re.fullmatch(r"[1-9][0-9]{0,9}", api_id) or not re.fullmatch(
            r"[0-9a-fA-F]{32}", api_hash
        ):
            print("Проверьте API ID и API Hash.", file=sys.stderr)
            return 1
        numeric_id = int(api_id)
        if numeric_id > 2**31 - 1:
            print("Проверьте API ID.", file=sys.stderr)
            return 1
        return asyncio.run(authorize(session, numeric_id, api_hash))
    except ImportError:
        print('Установите Telethon командой: py -m pip install "telethon>=1.40,<2"', file=sys.stderr)
        return 1
    except (OSError, EOFError, sqlite3.Error, getpass.GetPassWarning, KeyboardInterrupt) as error:
        print(f"Подтверждение входа остановлено ({type(error).__name__}).", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
