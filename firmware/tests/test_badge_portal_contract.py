from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[1]
PORTAL = (ROOT / "main" / "badge_portal.c").read_text(encoding="utf-8")
HTML = (ROOT / "main" / "badge_portal.html").read_text(encoding="utf-8")
APP = (ROOT / "main" / "badge_app.c").read_text(encoding="utf-8")
HEADER = (ROOT / "main" / "badge_portal.h").read_text(encoding="utf-8")
NAV = (ROOT / "main" / "badge_navigation.c").read_text(encoding="utf-8")


class BadgePortalContractTests(unittest.TestCase):
    def test_profile_fields_use_a_consistent_three_level_type_scale(self):
        for field in ("phone", "email"):
            self.assertIn(f'"{field}"', PORTAL)
            self.assertIn(f"char {field}[", HEADER)
        self.assertIn("add_profile_text(profile.name, 24", APP)
        self.assertIn("add_profile_text(profile.english, 18", APP)
        for field in ("id", "phone", "email"):
            self.assertIn(f"add_profile_text(profile.{field}, 12", APP)
        self.assertIn("add_profile_affiliation(profile.institute, 212)", APP)
        self.assertIn("add_profile_affiliation(profile.degree, 236)", APP)
        affiliation = APP.split("static void add_profile_affiliation(", 1)[1].split(
            "static void build_profile_page(", 1)[0]
        self.assertIn("LV_TEXT_ALIGN_CENTER", affiliation)
        self.assertIn("? 18 : 12", affiliation)
        self.assertIn("LV_LABEL_LONG_MODE_DOTS", affiliation)
        self.assertIn("长按下键进应用 · 长按上键进名片", APP)
        self.assertNotIn("profile.valid_until", APP)
        self.assertNotIn("s_status_page", APP)
        self.assertIn("短按进入  上下切换  长按返回", APP)
        self.assertIn("s_clock_cache[0]", APP)
        self.assertIn("s_batt_cache = -999", APP)
        self.assertIn("battery_task", APP)

    def test_setup_screen_has_qr_while_network_page_stays_text_only(self):
        network = APP.split("static void build_network_page(void)", 1)[1].split(
            "static void build_settings_page(void)", 1)[0]
        self.assertNotIn("badge_hotspot_qr", network)
        self.assertIn("192.168.4.1", network)
        self.assertIn("badge_hotspot_qr", APP)
        self.assertIn("badge_portal_has_qr()", APP)

    def test_boot_is_gated_on_saved_profile_network_and_connection(self):
        self.assertIn("bool badge_portal_setup_complete(void)", PORTAL)
        self.assertIn('nvs_set_u8(nvs, "profile_ok", 1)', PORTAL)
        self.assertIn('nvs_set_u8(nvs, "setup_ok", network_saved ? 1 : 0)', PORTAL)
        self.assertIn("esp_wifi_set_config(WIFI_IF_STA, &sta)", PORTAL)
        self.assertIn("s_profile_saved && s_network_saved && s_station_connected", PORTAL)
        self.assertIn('nvs_get_u8(network_nvs, "setup_done", &saved)', PORTAL)
        self.assertIn('nvs_set_u8(nvs, "setup_done", 1)', PORTAL)
        self.assertIn("badge_portal_setup_was_completed()", APP)

    def test_navigation_home_long_down_opens_menu_and_long_up_opens_card(self):
        self.assertIn("BADGE_NAV_SETUP", NAV)
        self.assertIn("BADGE_NAV_CONFIRM_LONG", NAV)
        self.assertIn("BADGE_NAV_DOWN_LONG", NAV)
        self.assertIn("BADGE_NAV_DOWN_LONG) nav->mode = BADGE_NAV_MENU", NAV)
        self.assertIn("BADGE_NAV_UP_LONG) nav->mode = BADGE_NAV_CARD", NAV)
        self.assertIn("nav->feature = nav->selected_menu", NAV)
        self.assertIn("data-step=0", HTML)
        self.assertIn("id=step-network", HTML)

    def test_wifi_picker_scans_nearby_networks(self):
        self.assertIn('id=ssid aria-label=', HTML)
        self.assertIn("/api/wifi-scan", HTML)
        self.assertIn("esp_wifi_scan_start(&scan, true)", PORTAL)
        self.assertIn("records[i].rssi", PORTAL)

    def test_wallet_configuration_is_moved_to_the_computer_companion(self):
        self.assertIn("data-step=3>主页校徽</button>", HTML)
        self.assertNotIn("data-step=4", HTML)
        self.assertNotIn("step-wallet", HTML)
        self.assertNotIn("deepseek-key", HTML)
        self.assertIn("wallet_companion_only", PORTAL)
        self.assertIn("Vibe 仪表盘", APP)

    def test_app_carousel_only_names_the_selected_feature(self):
        menu = APP.split("static void build_menu_page(void)", 1)[1].split(
            "static void build_network_page(void)", 1)[0]
        self.assertNotIn("MENU_TITLES[(sel + BADGE_FEATURE_COUNT - 1)", menu)
        self.assertNotIn("MENU_TITLES[(sel + 1) % BADGE_FEATURE_COUNT]", menu)

    def test_status_indicators_use_pixel_drawings_instead_of_scaled_pngs(self):
        status = APP.split("static void build_status_bar(void)", 1)[1].split(
            "static void add_profile_affiliation(", 1)[0]
        for icon in ("STATUS_ICON_BLUETOOTH", "STATUS_ICON_WIFI", "STATUS_ICON_BATTERY"):
            self.assertIn(icon, status)
        self.assertIn("lv_draw_rect(layer, &rect, &pixel)", APP)
        self.assertIn("STATUS_ICON_CELL = 2", APP)
        self.assertIn("STATUS_ICON_WIDTH[STATUS_ICON_COUNT] = {11, 11, 11}", APP)
        for image in ("badge_bluetooth", "badge_wifi", "badge_battery"):
            self.assertNotIn(f"&{image}", status)

    def test_image_upload_preserves_transparency_and_allows_background_tuning(self):
        self.assertIn("uint8_t chunk[1024]", PORTAL)
        self.assertIn("config.recv_wait_timeout = 30", PORTAL)
        self.assertIn("p[i+3]/255", HTML)
        self.assertIn("id=bg-tolerance", HTML)
        self.assertIn("pickImage(event,90,120,'/api/avatar',true)", HTML)
        self.assertIn("await uploadImage(url,b)", HTML)
        self.assertIn("send_wait_timeout = 30", PORTAL)

    def test_personal_card_tab_uploads_a_fullscreen_image(self):
        self.assertIn("data-step=2>个人名片</button>", HTML)
        self.assertIn("id=step-qr data-step=2 hidden", HTML)
        self.assertIn("pickImage(event,CARD_WIDTH,CARD_HEIGHT,'/api/qr',false)", HTML)
        self.assertIn("const CARD_WIDTH=240, CARD_HEIGHT=320", HTML)
        self.assertIn("Math.min(width/image.width,height/image.height)", HTML)
        self.assertIn("上传个人名片", HTML)
        self.assertIn("BADGE_QR_WIDTH = 240", HEADER)
        self.assertIn("BADGE_QR_HEIGHT = 320", HEADER)
        self.assertIn(".cf = LV_COLOR_FORMAT_RGB565", PORTAL)
        self.assertIn("fwrite(header", PORTAL)
        self.assertIn("is_qr ? &QR_HEADER : NULL", PORTAL)
        self.assertIn("httpd_resp_send_chunk(req, chunk", PORTAL)
        self.assertNotIn("s_qr[", PORTAL)
        self.assertIn("migrate_legacy_qr()", PORTAL)
        defaults = (ROOT / "sdkconfig.defaults").read_text(encoding="utf-8")
        self.assertIn("# CONFIG_LV_BIN_DECODER_RAM_LOAD is not set", defaults)
        self.assertIn("CONFIG_LV_USE_FS_STDIO=y", defaults)
        self.assertIn('CONFIG_LV_FS_STDIO_PATH="/spiffs"', defaults)
        qr_page = APP.split("static void build_qr_page(void)", 1)[1].split(
            "static lv_obj_t *dashboard_label", 1)[0]
        uploaded = qr_page.split("if (badge_portal_has_qr())", 1)[1].split("} else {", 1)[0]
        self.assertNotIn("build_status_bar()", qr_page)
        self.assertNotIn("add_profile_text", uploaded)
        self.assertIn("lv_image_set_src(image, BADGE_QR_LVGL_PATH)", uploaded)
        self.assertIn("lv_obj_set_size(image, BADGE_QR_WIDTH, BADGE_QR_HEIGHT)", uploaded)
        self.assertIn("lv_obj_set_pos(image, 0, 0)", uploaded)

    def test_logo_tab_supports_upload_preview_and_reset(self):
        for route in ('HTTP_GET, logo_get', 'HTTP_POST, logo_post'):
            self.assertIn(f'"/api/logo", {route}', PORTAL)
        self.assertIn("LOGO_BYTES", PORTAL)
        self.assertIn("pickImage(event,240,66,'/api/logo',false)", HTML)
        self.assertIn("uploadImage('/api/logo',new Uint8Array(0))", HTML)
        self.assertIn("if (badge_portal_has_logo())", APP)
        self.assertIn("else add_profile_image(&badge_logo, 240, 66, 0, 5)", APP)

    def test_profile_export_excludes_wifi_password_and_imports_city(self):
        self.assertIn("a.download='passport-profile.json'", HTML)
        self.assertIn("data.place=p.place||''", HTML)
        self.assertIn("JSON.parse(await f.text())", HTML)
        self.assertNotIn("data.password", HTML)

    def test_auto_off_choices_and_hourly_weather_refresh_remain(self):
        self.assertIn("const uint32_t off_seconds[] = { 0, 60, 120, 300, 600, 15, 30 }", APP)
        self.assertIn("(s_auto_off + 1) % 7", APP)
        self.assertIn("3600000000LL", APP)
        self.assertIn("last_success_place", APP)


if __name__ == "__main__":
    unittest.main()
