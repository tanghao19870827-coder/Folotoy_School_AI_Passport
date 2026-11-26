"""Run: PYTHONPATH=companion python -m token_dashboard [--no-ble]."""
from __future__ import annotations

import argparse
import asyncio
import hashlib
import json
import secrets
import struct
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from .collector import Collector
from .pc import Monitor, PC_RX, stream_pc
from .protocol import SERVICE, RX, ACK, encode as encode_token, fragments
from .wallet import WalletManager, WALLET_RX


class WebState:
    def __init__(self, wallet: WalletManager):
        self.lock = threading.Lock()
        self.snapshot = None
        self.connection = {'state': 'starting', 'message': '正在读取本地用量', 'last_sync': None}
        self.wallet = wallet

    def status(self, state, message, synced=None):
        with self.lock:
            self.connection = {**self.connection, 'state': state, 'message': message}
            if synced is not None:
                self.connection['last_sync'] = synced

    def data(self):
        with self.lock:
            return {'snapshot': self.snapshot, 'connection': dict(self.connection),
                    'wallet': self.wallet.public()}


async def push_token(client, packet, lock=None):
    sequence = struct.unpack_from('<I', packet, 4)[0]
    payload = min(200, max(20, client.mtu_size - 3))
    for chunk in fragments(packet, payload):
        if lock is None:
            await client.write_gatt_char(RX, chunk, response=True)
        else:
            async with lock:
                await client.write_gatt_char(RX, chunk, response=True)
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        if lock is None:
            receipt = bytes(await client.read_gatt_char(ACK))
        else:
            async with lock:
                receipt = bytes(await client.read_gatt_char(ACK))
        if len(receipt) == 5 and struct.unpack_from('<I', receipt)[0] == sequence:
            if receipt[4] != 0:
                raise RuntimeError('device rejected token snapshot: ' + str(receipt[4]))
            return
        await asyncio.sleep(.1)
    raise TimeoutError('no token receipt')


async def push_wallet(client, packet, lock=None):
    if not client.services.get_characteristic(WALLET_RX):
        return False
    if lock is None:
        await client.write_gatt_char(WALLET_RX, packet, response=True)
    else:
        async with lock:
            await client.write_gatt_char(WALLET_RX, packet, response=True)
    return True


async def bluetooth(state: WebState, device_id=None):
    monitor = Monitor()
    try:
        from bleak import BleakClient, BleakScanner
    except ImportError:
        state.status('error', '蓝牙依赖未安装，请使用启动电脑伴侣.cmd')
        return

    def display_name(device, advertisement=None):
        local_name = getattr(advertisement, 'local_name', None) if advertisement else None
        return (getattr(device, 'name', None) or local_name or '').strip()

    async def discover_devices():
        try:
            advertised = await BleakScanner.discover(timeout=5, return_adv=True)
        except TypeError:
            return [(device, None) for device in await BleakScanner.discover(timeout=5)]
        if isinstance(advertised, dict):
            return list(advertised.values())
        return [(device, None) for device in advertised]

    while True:
        try:
            state.status('searching', '寻找 AI Passport；首次连接请查看工牌上的六位配对码')
            found = await discover_devices()
            found = [(device, advertisement) for device, advertisement in found
                     if display_name(device, advertisement).startswith('CampusBadge-') and
                     (not device_id or getattr(device, 'address', '').casefold() == device_id.casefold())]
            if not found:
                await asyncio.sleep(5)
                continue
            if len(found) != 1:
                state.status('selection', '发现多台设备，使用 --device 指定目标：' +
                             ', '.join(d.address for d, _ in found))
                await asyncio.sleep(10)
                continue
            async with BleakClient(found[0][0], timeout=60) as client:
                state.status('pairing', '等待系统配对，请输入工牌屏幕上的六位码')
                try:
                    await client.pair()
                except (NotImplementedError, AttributeError):
                    pass
                if not client.services.get_characteristic(PC_RX):
                    state.status('selection', '请选择已刷入 Vibe 仪表盘的 CampusBadge')
                    await asyncio.sleep(5)
                    continue
                last_token_signature, last_token_sent = None, 0
                last_wallet_signature, last_wallet_sent = None, 0
                await asyncio.wait_for(client.read_gatt_char(ACK), timeout=65)
                lock = asyncio.Lock()
                performance = asyncio.create_task(stream_pc(client, lock, monitor))
                try:
                    while client.is_connected:
                        if performance.done():
                            performance.result()
                            break
                        data = state.data()['snapshot']
                        if data is not None:
                            stats = {key: value for key, value in data.items() if key != 'updated'}
                            signature = hashlib.sha256(json.dumps(stats, sort_keys=True).encode()).digest()
                            if signature != last_token_signature or time.monotonic() - last_token_sent > 300:
                                state.status('syncing', '正在同步 Token 与电脑性能')
                                await push_token(client, encode_token(data, secrets.randbits(32)), lock)
                                last_token_signature, last_token_sent = signature, time.monotonic()
                        wallet_packet = state.wallet.packet()
                        wallet_signature = hashlib.sha256(wallet_packet).digest()
                        if (wallet_signature != last_wallet_signature or
                                time.monotonic() - last_wallet_sent > 300 or
                                state.wallet.take_dirty()):
                            await push_wallet(client, wallet_packet, lock)
                            last_wallet_signature, last_wallet_sent = wallet_signature, time.monotonic()
                        state.status('connected', '蓝牙已连接 · Vibe 数据自动同步', int(time.time()))
                        await asyncio.sleep(1)
                finally:
                    performance.cancel()
                    await asyncio.gather(performance, return_exceptions=True)
        except asyncio.CancelledError:
            raise
        except Exception as exc:
            state.status('error', '蓝牙连接中断或配对失败（' + type(exc).__name__ + '），5秒后重试')
            await asyncio.sleep(5)


async def collect(state, database, interval):
    def read_usage():
        collector = Collector(database)
        try:
            collector.scan()
            return collector.snapshot()
        finally:
            collector.db.close()

    while True:
        try:
            data = await asyncio.to_thread(read_usage)
            with state.lock:
                state.snapshot = data
        except Exception as exc:
            state.status('error', '采集异常（' + type(exc).__name__ + '），保留上次结果')
        await asyncio.sleep(interval)


async def wallet_loop(wallet: WalletManager):
    while True:
        await asyncio.to_thread(wallet.run_once)
        await asyncio.sleep(5)


def serve(state: WebState, port):
    html = Path(__file__).with_name('index.html').read_bytes()

    class Handler(BaseHTTPRequestHandler):
        def _host_ok(self):
            return self.headers.get('Host', '') in ('127.0.0.1:' + str(port),
                                                     'localhost:' + str(port))

        def _json(self, body, status=200):
            payload = json.dumps(body, ensure_ascii=False).encode('utf-8')
            self.send_response(status)
            self.send_header('Content-Type', 'application/json; charset=utf-8')
            self.send_header('Cache-Control', 'no-store')
            self.send_header('X-Content-Type-Options', 'nosniff')
            self.send_header('Content-Length', str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)

        def do_GET(self):
            if not self._host_ok():
                self.send_error(403)
                return
            if self.path == '/api/state':
                self._json(state.data())
                return
            if self.path in ('/', '/index.html'):
                self.send_response(200)
                self.send_header('Content-Type', 'text/html; charset=utf-8')
                self.send_header('Cache-Control', 'no-store')
                self.send_header('X-Content-Type-Options', 'nosniff')
                self.send_header('Content-Security-Policy', "default-src 'self'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; connect-src 'self'; frame-ancestors 'none'")
                self.send_header('Content-Length', str(len(html)))
                self.end_headers()
                self.wfile.write(html)
                return
            self.send_error(404)

        def do_POST(self):
            if not self._host_ok():
                self.send_error(403)
                return
            origin = self.headers.get('Origin')
            if origin and origin not in (f'http://127.0.0.1:{port}', f'http://localhost:{port}'):
                self.send_error(403)
                return
            if self.path == '/api/wallet/refresh':
                state.wallet.request_refresh()
                self._json({'ok': True, 'message': '已请求刷新'})
                return
            if self.path == '/api/wallet/config':
                if self.headers.get_content_type() != 'application/json':
                    self._json({'ok': False, 'message': '需要 JSON 数据'}, 415)
                    return
                try:
                    size = int(self.headers.get('Content-Length', '0'))
                    if not 0 < size <= 2048:
                        raise ValueError('配置长度无效')
                    payload = json.loads(self.rfile.read(size).decode('utf-8'))
                    if not isinstance(payload, dict):
                        raise ValueError('配置格式无效')
                    state.wallet.update_config(payload)
                except (ValueError, TypeError, UnicodeError, json.JSONDecodeError) as exc:
                    self._json({'ok': False, 'message': '配置无效，请检查地址、Key 和倍率'}, 400)
                    return
                except OSError:
                    self._json({'ok': False, 'message': '本地配置保存失败'}, 500)
                    return
                self._json({'ok': True, 'message': '配置已保存，正在查询'})
                return
            self.send_error(404)

        def log_message(self, *args):
            pass

    server = ThreadingHTTPServer(('127.0.0.1', port), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    return server


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--port', type=int, default=8964)
    p.add_argument('--interval', type=float, default=5)
    p.add_argument('--device', help='select a BLE address/UUID when more than one Passport is nearby')
    p.add_argument('--no-ble', action='store_true', help='run local collection and preview only')
    p.add_argument('--once', action='store_true', help='scan once and print aggregate metadata')
    p.add_argument('--state', type=Path, default=Path.home() / '.local/share/campus-badge/usage.sqlite3')
    args = p.parse_args()
    if not 1 <= args.interval <= 3600:
        p.error('interval must be between 1 and 3600 seconds')
    if args.once:
        collector = Collector(args.state)
        collector.scan()
        print(json.dumps(collector.snapshot(), ensure_ascii=False))
        collector.db.close()
        return

    wallet = WalletManager()
    state = WebState(wallet)
    try:
        server = serve(state, args.port)
    except OSError:
        print('面板端口已占用，请使用已有面板或指定 --port。', file=sys.stderr)
        return
    print(f'电脑端面板：http://127.0.0.1:{args.port}（Ctrl+C 退出）', flush=True)

    async def run():
        tasks = [
            asyncio.create_task(collect(state, args.state, args.interval)),
            asyncio.create_task(wallet_loop(wallet)),
        ]
        if not args.no_ble:
            tasks.append(asyncio.create_task(bluetooth(state, args.device)))
        else:
            state.status('preview', '本地实时采集 · 蓝牙未启用')
        try:
            await asyncio.gather(*tasks)
        finally:
            for task in tasks:
                task.cancel()
            await asyncio.gather(*tasks, return_exceptions=True)

    try:
        asyncio.run(run())
    except KeyboardInterrupt:
        pass
    finally:
        server.shutdown()
        server.server_close()


if __name__ == '__main__':
    main()
