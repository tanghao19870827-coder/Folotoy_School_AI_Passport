from pathlib import Path
import json
from tempfile import TemporaryDirectory
from urllib.error import HTTPError
from urllib.request import Request, urlopen
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import threading
import urllib.error
import struct
import sys
from unittest.mock import patch
import unittest
import zlib

ROOT = Path(__file__).resolve().parents[1]
MAIN = ROOT / "main"
COMPANION = ROOT.parent / "电脑伴侣" / "companion"
sys.path.insert(0, str(COMPANION))

from token_dashboard.wallet import (  # noqa: E402
    STATUS_READY,
    PACKET_SIZE,
    encode,
    parse_balance,
    parse_models,
    save_config,
    WalletManager,
)


class BadgeWalletContractTests(unittest.TestCase):
    def test_device_wallet_is_ble_receiver_only(self):
        wallet = (MAIN / "badge_wallet.c").read_text(encoding="utf-8")
        cmake = (MAIN / "CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn("badge_wallet_receive", wallet)
        self.assertIn("WAL1", wallet)
        self.assertNotIn("esp_http_client", wallet)
        self.assertNotIn("cJSON", wallet)
        self.assertNotIn("deepseek_trustasia_ca.pem", cmake)

    def test_ble_wallet_characteristic_is_separate_from_token_and_pc(self):
        ble = (MAIN / "token_ble.c").read_text(encoding="utf-8")
        self.assertIn("s_wallet_uuid", ble)
        self.assertIn("BADGE_WALLET_PACKET_SIZE", ble)
        self.assertIn("badge_wallet_receive", ble)
        self.assertIn("arg == (void *)3", ble)

    def test_companion_packet_has_fixed_size_and_crc(self):
        packet = encode({
            "status": STATUS_READY,
            "updated": 1700000000,
            "balance_minor": 12345,
            "converted_minor": 741,
            "total_cost_minor": 0,
            "currency": "USD",
            "provider": "https://api.deepseek.com",
            "models": ["deepseek-chat", "deepseek-reasoner"],
        }, 7)
        self.assertEqual(len(packet), PACKET_SIZE)
        self.assertEqual(packet[:4], b"WAL1")
        self.assertEqual(struct.unpack_from("<I", packet, -4)[0],
                         zlib.crc32(packet[:-4]) & 0xFFFFFFFF)

    def test_companion_parses_official_and_openai_style_payloads(self):
        official = {"balance_infos": [{"currency": "USD", "total_balance": "12.34"}]}
        self.assertEqual(parse_balance(official)["balance_minor"], 1234)
        self.assertEqual(parse_models({"data": [{"id": "deepseek-chat"}]}),
                         ["deepseek-chat"])
        self.assertEqual(parse_balance({"data": {"balance": 2.5}})["balance_minor"], 250)

    def test_companion_queries_balance_and_models_without_blocking_errors(self):
        from token_dashboard.wallet import query

        class Response:
            status = 200

            def __init__(self, payload):
                self.payload = payload

            def __enter__(self):
                return self

            def __exit__(self, *args):
                return False

            def read(self, limit):
                return self.payload[:limit]

        def fake_open(request, timeout):
            if request.full_url.endswith("/user/balance"):
                return Response(b'{"balance_infos":[{"currency":"USD",'
                                b'"total_balance":"18.50"}]}')
            if request.full_url.endswith("/v1/models"):
                return Response(b'{"data":[{"id":"deepseek-chat"},'
                                b'{"id":"deepseek-reasoner"}]}')
            raise AssertionError("unexpected wallet endpoint")

        with patch("token_dashboard.wallet.urlopen", side_effect=fake_open):
            result = query({"base_url": "https://api.deepseek.com",
                            "api_key": "local-test-key", "multiplier": 0.06})
        self.assertEqual(result["status"], STATUS_READY)
        self.assertEqual(result["balance_minor"], 1850)
        self.assertEqual(result["converted_minor"], 111)
        self.assertEqual(result["models"], ["deepseek-chat", "deepseek-reasoner"])
        self.assertNotIn("local-test-key", repr(result))

    def test_companion_reports_invalid_key_and_offloads_wallet_polling(self):
        from token_dashboard.wallet import query

        no_key = query({"base_url": "https://api.deepseek.com", "api_key": ""})
        self.assertEqual(no_key["message"], "请在电脑伴侣中设置 API Key")
        error = HTTPError("https://api.deepseek.com/user/balance", 401,
                          "Unauthorized", {}, None)
        with patch("token_dashboard.wallet.urlopen", side_effect=error):
            result = query({"base_url": "https://api.deepseek.com",
                            "api_key": "local-test-key", "multiplier": 0.06})
        self.assertEqual(result["status"], 2)
        self.assertEqual(result["message"], "API Key 无效或无权限")
        self.assertNotIn("local-test-key", repr(result))
        companion = (COMPANION / "token_dashboard" / "__main__.py").read_text(
            encoding="utf-8")
        self.assertIn("await asyncio.to_thread(wallet.run_once)", companion)

    def test_wallet_public_state_never_exposes_key_or_suffix(self):
        secret = "local-test-key-do-not-expose"
        with TemporaryDirectory() as directory:
            path = Path(directory) / "wallet.json"
            save_config({"base_url": "https://api.deepseek.com",
                         "api_key": secret, "multiplier": 0.06}, path)
            public = WalletManager(path).public()
        serialized = json.dumps(public, ensure_ascii=False)
        self.assertTrue(public["configured"])
        self.assertNotIn("key_hint", public)
        self.assertNotIn(secret, serialized)
        self.assertNotIn(secret[-8:], serialized)

    def test_companion_wallet_is_configured_locally(self):
        html = (COMPANION / "token_dashboard" / "index.html").read_text(encoding="utf-8")
        main = (COMPANION / "token_dashboard" / "__main__.py").read_text(encoding="utf-8")
        ble = (MAIN / "token_ble.c").read_text(encoding="utf-8")
        portal = (MAIN / "badge_portal.html").read_text(encoding="utf-8")
        self.assertIn('id="wallet-key"', html)
        self.assertIn('/api/wallet/config', main)
        self.assertNotIn('sync_device_config', main)
        self.assertNotIn('s_wallet_config_uuid', ble)
        self.assertNotIn('id=wallet_api_key', portal)

    def test_wallet_endpoints_accept_v1_root_and_full_endpoint(self):
        from token_dashboard.wallet import _candidates, _clean_url
        paths = ('/v1/user/balance', '/user/balance')
        for base in ('https://host', 'https://host/v1',
                     'https://host/v1/user/balance'):
            self.assertEqual(_candidates(base, paths),
                             ['https://host/v1/user/balance', 'https://host/user/balance'])
        self.assertEqual(_candidates('https://host/api/v1', paths)[1],
                         'https://host/api/user/balance')
        with self.assertRaises(ValueError):
            _clean_url('https://host/v1?secret=not-for-display')

    def test_wallet_http_to_panel_and_refresh(self):
        from token_dashboard.__main__ import WebState, serve
        class MockApi(BaseHTTPRequestHandler):
            def do_GET(self):
                payload = (b'{"data":[{"id":"deepseek-chat"},{"id":"deepseek-reasoner"}]}'
                           if self.path.endswith('/models') else
                           b'{"balance_infos":[{"currency":"USD","total_balance":"18.50"}]}')
                self.send_response(200)
                self.end_headers()
                self.wfile.write(payload)
            def log_message(self, *args):
                pass
        api = ThreadingHTTPServer(('127.0.0.1', 0), MockApi)
        threading.Thread(target=api.serve_forever, daemon=True).start()
        try:
            with TemporaryDirectory() as directory:
                wallet = WalletManager(Path(directory) / 'wallet.json')
                state = WebState(wallet)
                self.assertEqual(wallet.public()['status'], 3)
                # Reserve a port, then serve with its actual Host validation.
                import socket
                with socket.socket() as sock:
                    sock.bind(('127.0.0.1', 0))
                    port = sock.getsockname()[1]
                panel = serve(state, port)
                try:
                    url = f'http://127.0.0.1:{port}/api/wallet/config'
                    body = json.dumps({'base_url': f'http://127.0.0.1:{api.server_port}/v1',
                                       'api_key': 'local-test-key', 'multiplier': .06}).encode()
                    request = Request(url, data=body, headers={'Content-Type':'application/json'}, method='POST')
                    with urlopen(request) as response:
                        self.assertTrue(json.load(response)['ok'])
                    self.assertEqual(WalletManager(wallet.path).public()['configured'], True)
                    # Blank Key preserves the saved credential across editing and restart.
                    wallet.update_config({'base_url':f'http://127.0.0.1:{api.server_port}/v1',
                                          'api_key':'', 'multiplier': .06})
                    self.assertEqual(WalletManager(wallet.path).config['api_key'], 'local-test-key')
                    wallet.run_once()
                    with urlopen(f'http://127.0.0.1:{port}/api/state') as response:
                        public = json.load(response)['wallet']
                    self.assertEqual((public['status'], public['balance_minor'],
                                      public['converted_minor']), (1, 1850, 111))
                    self.assertEqual(public['models'], ['deepseek-chat', 'deepseek-reasoner'])
                    self.assertNotIn('local-test-key', json.dumps(public))
                    request = Request(f'http://127.0.0.1:{port}/api/wallet/refresh',
                                      data=b'', method='POST')
                    with urlopen(request) as response:
                        self.assertTrue(json.load(response)['ok'])
                    self.assertEqual(wallet.public()['status'], 0)
                    wallet.run_once()
                    self.assertEqual(wallet.public()['balance_minor'], 1850)
                    bad = Request(url, data=body, headers={'Content-Type':'application/json',
                                                          'Origin':'https://example.invalid'}, method='POST')
                    with self.assertRaises(urllib.error.HTTPError) as denied:
                        urlopen(bad)
                    self.assertEqual(denied.exception.code, 403)
                    clear = json.dumps({'base_url':f'http://127.0.0.1:{api.server_port}',
                                        'api_key':'', 'multiplier':.06, 'clear_key':True}).encode()
                    with urlopen(Request(url,data=clear,headers={'Content-Type':'application/json'},method='POST')) as response:
                        self.assertTrue(json.load(response)['ok'])
                    self.assertFalse(WalletManager(wallet.path).public()['configured'])
                finally:
                    panel.shutdown()
                    panel.server_close()
        finally:
            api.shutdown()
            api.server_close()

    def test_companion_launcher_prefers_bundled_dependencies(self):
        launcher = (ROOT.parent / "电脑伴侣" / "启动电脑伴侣.cmd").read_text(
            encoding="utf-8")
        self.assertIn("--no-index --find-links", launcher)
        self.assertIn('--index-url "https://pypi.org/simple"', launcher)
        self.assertIn("--retries 1", launcher)

    def test_device_wallet_page_displays_companion_models_and_provider(self):
        app = (MAIN / "badge_app.c").read_text(encoding="utf-8")
        self.assertIn('wallet.provider[0] ? wallet.provider', app)
        self.assertIn('wallet.models[i]', app)
        self.assertIn('"可用模型"', app)
        self.assertNotIn('"累计消费  --"', app)


if __name__ == "__main__":
    unittest.main()
