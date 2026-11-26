#pragma once
#include <stdbool.h>
#include <string.h>

/* Empty password means keep the current password only for the same SSID. */
static inline bool badge_network_needs_connect(const char *old_ssid, const char *old_password,
                                                const char *new_ssid, const char *new_password,
                                                bool connected)
{
    bool same = strcmp(old_ssid, new_ssid) == 0;
    bool keep_password = same && !new_password[0];
    return !connected || !same || (!keep_password && strcmp(old_password, new_password) != 0);
}
