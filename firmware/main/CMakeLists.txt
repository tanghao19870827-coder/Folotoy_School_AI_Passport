idf_component_register(
    SRCS "badge_app.c" "badge_navigation.c" "badge_portal.c" "badge_assets.c"
         "badge_pc.c" "badge_wallet.c" "token_ble.c" "token_pairing.c" "token_model.c"
         "badge_font_12.c"
         "badge_font_18.c"
         "badge_font_24.c"
         "badge_font_sym_24.c"
    INCLUDE_DIRS "."
    EMBED_TXTFILES "badge_portal.html"
    REQUIRES bsp bt esp_event esp_http_client esp_http_server esp_netif esp_timer esp_wifi json lwip mbedtls nvs_flash spiffs
)
