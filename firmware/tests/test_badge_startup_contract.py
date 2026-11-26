from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[1]
APP = (ROOT / "main" / "badge_app.c").read_text(
    encoding="utf-8"
)
PORTAL = (ROOT / "main" / "badge_portal.c").read_text(
    encoding="utf-8"
)


class BadgeStartupContractTests(unittest.TestCase):
    def test_first_frame_is_flushed_before_network_and_bluetooth_start(self):
        app_main = APP.split("void app_main(void)", 1)[1]
        screen = app_main.index("if (!show_startup_screen()) return;")
        portal = app_main.index("badge_portal_start(on_portal_changed)")
        bluetooth = app_main.index("start_ble_service(false)")
        self.assertLess(screen, portal)
        self.assertLess(bluetooth, portal)
        self.assertIn("lv_refr_now(NULL)", APP)
        self.assertIn('log_startup_health("screen-ready")', APP)
        self.assertIn('log_startup_health("portal-ready")', app_main)
        self.assertIn('log_startup_health("bluetooth-ready")', APP)
        self.assertLess(app_main.index("build_page();"),
                        app_main.index('log_startup_health("first-page-built")'))
        for stage in ("nvs-ready", "storage-ready", "wifi-ready", "http-ready"):
            self.assertIn(f'log_portal_health("{stage}")', PORTAL)

    def test_first_boot_prioritizes_portal_over_optional_services(self):
        self.assertIn("s_setup_completed && s_wifi_ssid[0] && s_wifi_enabled", PORTAL)
        self.assertIn("connect_sta ? WIFI_MODE_APSTA : WIFI_MODE_AP", PORTAL)
        self.assertIn("esp_wifi_set_mode(WIFI_MODE_APSTA)", PORTAL)
        self.assertIn("if (previously_configured && s_ble_enabled) (void)start_ble_service(false);", APP)
        self.assertIn("if (configured && s_ble_enabled) (void)start_ble_service(true);", APP)
        self.assertIn("if (configured) start_weather_worker();", APP)
        self.assertIn("if (s_nav.mode == BADGE_NAV_SETUP && badge_portal_setup_complete())", APP)
        self.assertIn("schedule_ble_start();", APP)
        defaults = (ROOT / "sdkconfig.defaults").read_text(encoding="utf-8")
        self.assertIn("CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM=6", defaults)
        self.assertIn("CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM=8", defaults)
        self.assertIn("CONFIG_ESP_WIFI_DYNAMIC_TX_BUFFER_NUM=8", defaults)
        self.assertIn("# CONFIG_ESP_WIFI_IRAM_OPT is not set", defaults)
        self.assertIn("# CONFIG_ESP_WIFI_RX_IRAM_OPT is not set", defaults)

    def test_dashboard_confirmation_retries_a_deferred_ble_start(self):
        handler = APP.split("static void input_task(void *arg)", 1)[1].split(
            "static void on_portal_changed(", 1)[0]
        self.assertIn("s_ble_started || (!s_ble_start_pending && start_ble_service(true))", handler)
        self.assertIn("token_ble_pair_window()", handler)
        self.assertIn('"内存不足时请重启 · 短按重试"', APP)
        self.assertIn("badge_ble_confirm_action(s_ble_enabled, s_ble_started)", handler)
        self.assertIn("action == BADGE_BLE_RETRY", handler)
        self.assertIn("token_ble_ready()", APP)

    def test_early_bluetooth_only_after_persisted_setup(self):
        startup = APP.split("void app_main(void)", 1)[1]
        self.assertLess(startup.index("settings_load()"), startup.index("badge_portal_setup_persisted()"))
        self.assertLess(startup.index("start_ble_service(false)"), startup.index("badge_portal_start(on_portal_changed)"))
        self.assertLess(startup.index("badge_portal_start(on_portal_changed)"), startup.index("start_ble_service(true)"))
        for marker in ('"profile_ok"', '"setup_ok"', '"setup_done"', '"ssid"', '"place"'):
            self.assertIn(marker, PORTAL.split("bool badge_portal_setup_persisted(void)", 1)[1].split("esp_err_t badge_portal_start", 1)[0])

    def test_host_task_allocation_failure_is_checked(self):
        ble = (ROOT / "main" / "token_ble.c").read_text(encoding="utf-8")
        self.assertIn('xTaskCreatePinnedToCore(host_task, "nimble_host"', ble)
        self.assertIn("return ESP_ERR_NO_MEM;", ble)
        self.assertNotIn("nimble_port_freertos_init(host_task)", ble)

    def test_ble_advertises_a_primary_name_and_defers_pairing_to_smp(self):
        ble = (ROOT / "main" / "token_ble.c").read_text(encoding="utf-8")
        self.assertIn("fields.name = (const uint8_t *)s_name", ble)
        self.assertIn("scan.uuids128 = (ble_uuid128_t *)&s_service", ble)
        self.assertIn("if (display_action && !token_ble_pairing()) token_ble_pair_window();", ble)
        pairing = (ROOT / "main" / "token_pairing.c").read_text(encoding="utf-8")
        self.assertIn("100000u + random % 900000u", pairing)


if __name__ == "__main__":
    unittest.main()
