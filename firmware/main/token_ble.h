#pragma once
#include "esp_err.h"
#include "token_model.h"
#include <stdbool.h>
esp_err_t token_ble_start(void);
void token_ble_pair_window(void);
int token_ble_link(void);
unsigned token_ble_passkey(void);
bool token_ble_pairing(void);
bool token_ble_ready(void);
void token_ble_receipt(uint32_t sequence, uint8_t status);

#include <stdbool.h>
void token_ble_enable(bool enabled);
void token_ble_poll(void);
bool token_ble_has_data(void);
void token_ble_load_cache(void);
// Caller holds the LVGL lock while using the snapshot.
const token_snapshot_t *token_ble_snapshot(void);
