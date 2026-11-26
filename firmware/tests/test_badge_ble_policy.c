#include <assert.h>
#include <stdio.h>
#include "badge_ble_policy.h"

int main(void)
{
    assert(badge_ble_confirm_action(false, false) == BADGE_BLE_ENABLE);
    assert(badge_ble_confirm_action(false, true) == BADGE_BLE_ENABLE);
    assert(badge_ble_confirm_action(true, false) == BADGE_BLE_RETRY);
    assert(badge_ble_confirm_action(true, true) == BADGE_BLE_DISABLE);
    puts("BLE switch and failed-start retry: PASS");
    return 0;
}
