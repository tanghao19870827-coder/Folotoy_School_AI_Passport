#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    BADGE_NAV_SETUP,
    BADGE_NAV_HOME,
    BADGE_NAV_MENU,
    BADGE_NAV_FEATURE,
    BADGE_NAV_CARD,
} badge_nav_mode_t;

typedef enum {
    BADGE_NAV_UP,
    BADGE_NAV_UP_LONG,
    BADGE_NAV_DOWN,
    BADGE_NAV_DOWN_LONG,
    BADGE_NAV_CONFIRM,
    BADGE_NAV_CONFIRM_LONG,
    BADGE_NAV_SETUP_READY,
} badge_nav_event_t;

typedef enum {
    BADGE_FEATURE_VIBE, BADGE_FEATURE_WEATHER, BADGE_FEATURE_SETTINGS,
    BADGE_FEATURE_COUNT,
} badge_feature_t;

typedef struct {
    badge_nav_mode_t mode;
    uint8_t selected_menu;
    uint8_t feature;
} badge_nav_t;

void badge_nav_init(badge_nav_t *nav, bool configured);
bool badge_nav_dispatch(badge_nav_t *nav, badge_nav_event_t event);
