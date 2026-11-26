#pragma once
#include <stdbool.h>

typedef enum {
    BADGE_BLE_ENABLE,
    BADGE_BLE_DISABLE,
    BADGE_BLE_RETRY,
} badge_ble_action_t;

/* A failed start must remain enabled so a press retries instead of turning
 * the feature off.  The settings page remains available to disable it. */
static inline badge_ble_action_t badge_ble_confirm_action(bool enabled, bool started)
{
    if (!enabled) return BADGE_BLE_ENABLE;
    return started ? BADGE_BLE_DISABLE : BADGE_BLE_RETRY;
}
