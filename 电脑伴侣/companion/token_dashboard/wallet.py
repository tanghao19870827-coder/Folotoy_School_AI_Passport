"""Computer-side Key wallet querying and BLE snapshot encoding.

The Passport never performs HTTPS or JSON parsing for this feature. This module
keeps credentials on the computer and sends only a bounded display snapshot.
"""
from __future__ import annotations

import json
import os
import struct
import threading
import time
import zlib
from pathlib import Path
from typing import Any
from urllib.error import HTTPError, URLError
from urllib.parse import urlparse
from urllib.request import Request, urlopen

WALLET_RX = 'f2d00005-7a43-4d65-a749-b0249cbb1001'
PACKET_SIZE = 156
MODEL_COUNT = 4
MODEL_NAME = 20
PROVIDER_NAME = 20
STATUS_WAITING = 0
STATUS_READY = 1
STATUS_ERROR = 2
STATUS_NO_KEY = 3


def config_path() -> Path:
    if os.name == 'nt':
        root = Path(os.environ.get('APPDATA', Path.home()))
    else:
        root = Path(os.environ.get('XDG_CONFIG_HOME', Path.home() / '.config'))
    return root / 'cityu-macau-passport' / 'key-wallet.json'


def _clean_url(value: str) -> str:
    value = (value or '').strip().rstrip('/')
    if not value.startswith(('https://', 'http://')):
        raise ValueError('接口地址必须以 http:// 或 https:// 开头')
    parsed = urlparse(value)
    if not parsed.netloc or parsed.username or parsed.password or parsed.query or parsed.fragment:
        raise ValueError('接口地址格式无效')
    return value


def load_config(path: Path | None = None) -> dict[str, Any]:
    path = path or config_path()
    try:
        data = json.loads(path.read_text(encoding='utf-8'))
    except (FileNotFoundError, json.JSONDecodeError, OSError):
        data = {}
    if not isinstance(data, dict):
        data = {}
    return {
        'base_url': str(data.get('base_url') or 'https://api.deepseek.com'),
        'api_key': str(data.get('api_key') or ''),
        'multiplier': float(data.get('multiplier', 0.06) or 0.06),
    }


def save_config(config: dict[str, Any], path: Path | None = None) -> None:
    path = path or config_path()
    path.parent.mkdir(parents=True, exist_ok=True)
    payload = {
        'base_url': _clean_url(str(config.get('base_url') or '')),
        'api_key': str(config.get('api_key') or '').strip(),
        'multiplier': float(config.get('multiplier', 0.06)),
    }
    if not 0 < payload['multiplier'] <= 100:
        raise ValueError('倍率必须大于 0 且不超过 100')
    if payload['api_key'] and len(payload['api_key']) > 256:
        raise ValueError('API Key 过长')
    tmp = path.with_suffix('.tmp')
    tmp.write_text(json.dumps(payload, ensure_ascii=False, indent=2), encoding='utf-8')
    os.replace(tmp, path)


def _number(value: Any) -> float | None:
    try:
        if isinstance(value, bool) or value is None:
            return None
        result = float(value)
    except (TypeError, ValueError):
        return None
    return result if result >= 0 else None


def _minor(value: Any) -> int | None:
    amount = _number(value)
    return None if amount is None else int(round(amount * 100))


def _find_object(root: Any, key: str) -> Any:
    if isinstance(root, dict):
        if key in root:
            return root[key]
        for value in root.values():
            found = _find_object(value, key)
            if found is not None:
                return found
    elif isinstance(root, list):
        for value in root:
            found = _find_object(value, key)
            if found is not None:
                return found
    return None


def parse_balance(payload: Any) -> dict[str, Any]:
    infos = _find_object(payload, 'balance_infos')
    if isinstance(infos, list):
        for item in infos:
            if not isinstance(item, dict):
                continue
            total = _minor(item.get('total_balance'))
            if total is None:
                continue
            return {
                'balance_minor': total,
                'currency': str(item.get('currency') or 'USD')[:3].upper(),
                'granted_minor': _minor(item.get('granted_balance')) or 0,
                'topped_up_minor': _minor(item.get('topped_up_balance')) or 0,
            }

    candidates = ('balance', 'remaining', 'available_balance', 'total_balance')
    for key in candidates:
        value = _find_object(payload, key)
        minor = _minor(value)
        if minor is not None:
            return {'balance_minor': minor, 'currency': 'USD',
                    'granted_minor': 0, 'topped_up_minor': 0}
    raise ValueError('未识别余额字段')


def parse_models(payload: Any) -> list[str]:
    data = payload.get('data') if isinstance(payload, dict) else None
    if data is None and isinstance(payload, list):
        data = payload
    if not isinstance(data, list):
        return []
    models: list[str] = []
    for item in data:
        value = item.get('id') if isinstance(item, dict) else item
        if isinstance(value, str) and value.strip() and value.strip() not in models:
            models.append(value.strip())
    return models


def parse_total_cost(payload: Any) -> int:
    for key in ('total_cost', 'totalCost', 'cost', 'spent', 'expense'):
        value = _find_object(payload, key)
        minor = _minor(value)
        if minor is not None:
            return minor
    return 0


def _request_json(url: str, api_key: str, timeout: float = 12) -> Any:
    request = Request(url, headers={
        'Authorization': f'Bearer {api_key}',
        'x-api-key': api_key,
        'Accept': 'application/json',
        'Accept-Encoding': 'identity',
        'User-Agent': 'CityU-Macau-Passport-Companion/0.2.19',
    })
    with urlopen(request, timeout=timeout) as response:
        if not 200 <= response.status < 300:
            raise RuntimeError(f'HTTP {response.status}')
        return json.loads(response.read(256 * 1024).decode('utf-8-sig'))


def _candidates(base_url: str, paths: tuple[str, ...]) -> list[str]:
    """Build endpoint URLs for both API roots and OpenAI-style /v1 roots."""
    base = _clean_url(base_url)
    parsed = urlparse(base)
    path = parsed.path.rstrip('/')
    root = base
    for suffix in ('/v1/user/balance', '/user/balance', '/v1/models', '/models', '/v1/usage', '/usage'):
        if path.lower().endswith(suffix):
            base = base[:-len(suffix)].rstrip('/')
            path = urlparse(base).path.rstrip('/')
            break
    root = base
    if path.lower().endswith('/v1'):
        root = base[:-3].rstrip('/')
    urls: list[str] = []
    for endpoint in paths:
        candidate = root + endpoint
        if candidate not in urls:
            urls.append(candidate)
    return urls


def query(config: dict[str, Any]) -> dict[str, Any]:
    key = str(config.get('api_key') or '').strip()
    if not key:
        return {'status': STATUS_NO_KEY, 'message': '请在电脑伴侣中设置 API Key', 'models': []}
    base = _clean_url(str(config.get('base_url') or ''))
    parsed = urlparse(base)
    if 'deepseek.com' in parsed.netloc:
        balance_paths = ('/user/balance', '/v1/user/balance')
    else:
        balance_paths = ('/v1/user/balance', '/user/balance', '/v1/usage', '/usage')
    last_error = '服务未返回可识别的余额'
    balance = None
    for url in _candidates(base, balance_paths):
        try:
            balance = parse_balance(_request_json(url, key))
            break
        except HTTPError as exc:
            last_error = f'HTTP {exc.code}'
            if exc.code in (401, 403):
                return {
                    'status': STATUS_ERROR,
                    'message': 'API Key 无效或无权限',
                    'models': [],
                }
        except (URLError, TimeoutError, OSError):
            last_error = '网络连接失败，请检查电脑网络和 Base URL'
        except (ValueError, RuntimeError):
            last_error = '服务未返回可识别的余额'
    if balance is None:
        return {'status': STATUS_ERROR, 'message': f'余额查询失败（{last_error}）', 'models': []}

    models: list[str] = []
    for url in _candidates(base, ('/v1/models', '/models')):
        try:
            models = parse_models(_request_json(url, key))
            if models:
                break
        except (HTTPError, URLError, TimeoutError, OSError, ValueError, RuntimeError,
                json.JSONDecodeError):
            continue
    multiplier = float(config.get('multiplier', 0.06) or 0.06)
    balance['converted_minor'] = int(round(balance['balance_minor'] * multiplier))
    balance['total_cost_minor'] = 0
    balance['models'] = models
    balance['provider'] = (parsed.hostname or parsed.netloc)[:PROVIDER_NAME]
    balance['updated'] = int(time.time())
    balance['status'] = STATUS_READY
    balance['message'] = '余额已更新'
    return balance


def _fixed(value: str, size: int) -> bytes:
    return value.encode('utf-8', errors='ignore')[:size].ljust(size, b'\0')


def encode(snapshot: dict[str, Any], sequence: int) -> bytes:
    status = int(snapshot.get('status', STATUS_WAITING))
    models = [str(x) for x in snapshot.get('models', []) if str(x)][:MODEL_COUNT]
    currency = str(snapshot.get('currency') or '')[:3]
    body = struct.pack(
        '<4sIBBHQqqqI4s20s80s',
        b'WAL1', sequence & 0xFFFFFFFF, status, len(models), 0,
        int(snapshot.get('updated', time.time()) or 0),
        int(snapshot.get('balance_minor', 0) or 0),
        int(snapshot.get('converted_minor', 0) or 0),
        int(snapshot.get('total_cost_minor', 0) or 0),
        0,
        _fixed(currency, 4), _fixed(str(snapshot.get('provider') or ''), PROVIDER_NAME),
        b''.join(_fixed(model, MODEL_NAME) for model in models).ljust(80, b'\0'),
    )
    packet = body + struct.pack('<I', zlib.crc32(body) & 0xFFFFFFFF)
    if len(packet) != PACKET_SIZE:
        raise ValueError(f'invalid wallet packet size: {len(packet)}')
    return packet


class WalletManager:
    def __init__(self, path: Path | None = None):
        self.path = path or config_path()
        self.lock = threading.Lock()
        self.config = load_config(self.path)
        self.snapshot: dict[str, Any] = {
            'status': STATUS_NO_KEY if not self.config['api_key'] else STATUS_WAITING,
            'message': '请在电脑伴侣中设置 API Key' if not self.config['api_key'] else '等待首次查询',
            'models': [], 'updated': 0, 'configured': bool(self.config['api_key']),
        }
        self._dirty = True
        self._refresh = threading.Event()
        self._last_query = 0.0
        self._sequence = 1
        self._query_lock = threading.Lock()

    def public(self) -> dict[str, Any]:
        with self.lock:
            data = dict(self.snapshot)
            data['configured'] = bool(self.config.get('api_key'))
            data['base_url'] = self.config.get('base_url')
            data['multiplier'] = self.config.get('multiplier')
            return data

    def request_refresh(self) -> None:
        """Schedule an immediate query without exposing or editing credentials."""
        with self.lock:
            self._last_query = 0.0
            if self.config.get('api_key'):
                self.snapshot = {
                    **self.snapshot,
                    'status': STATUS_WAITING,
                    'message': '正在刷新 Key 钱包',
                }
                self._dirty = True
        self._refresh.set()

    def packet(self) -> bytes:
        with self.lock:
            return encode(self.snapshot, self._sequence)

    def update_config(self, values: dict[str, Any]) -> None:
        """Save local settings; a blank key keeps the previously saved key."""
        with self.lock:
            api_key = str(values.get('api_key') or '').strip()
            if values.get('clear_key') is True:
                if api_key:
                    raise ValueError('不能同时输入和清除 API Key')
                api_key = ''
            elif not api_key:
                api_key = self.config.get('api_key', '')
            next_config = {
                'base_url': _clean_url(str(values.get('base_url') or '')),
                'api_key': api_key,
                'multiplier': float(values.get('multiplier', 0.06)),
            }
            save_config(next_config, self.path)
            self.config = next_config
            self.snapshot = {
                'status': STATUS_WAITING if api_key else STATUS_NO_KEY,
                'message': '配置已保存，等待查询' if api_key else '请在电脑伴侣中设置 API Key',
                'models': [], 'updated': 0, 'configured': bool(api_key),
            }
            self._dirty = True
            self._last_query = 0.0
            self._sequence = (self._sequence + 1) & 0xFFFFFFFF
            self._refresh.set()

    def take_dirty(self) -> bool:
        with self.lock:
            value, self._dirty = self._dirty, False
            return value

    def run_once(self, force: bool = False) -> None:
        with self._query_lock:
            now = time.monotonic()
            with self.lock:
                config = dict(self.config)
            if not config.get('api_key'):
                return
            if not force and now - self._last_query < 300:
                return
            self._last_query = now
            try:
                result = query(config)
            except Exception as exc:
                result = {'status': STATUS_ERROR,
                          'message': f'查询异常（{type(exc).__name__}）', 'models': []}
            with self.lock:
                if config != self.config:
                    return
                self.snapshot = result
                self._dirty = True
                self._sequence = (self._sequence + 1) & 0xFFFFFFFF

