#include "badge_navigation.h"

void badge_nav_init(badge_nav_t *nav, bool configured)
{
    if (!nav) return;
    nav->mode = configured ? BADGE_NAV_HOME : BADGE_NAV_SETUP;
    nav->selected_menu = 0;
    nav->feature = 0;
}

bool badge_nav_dispatch(badge_nav_t *nav, badge_nav_event_t event)
{
    if (!nav) return false;
    const badge_nav_t before = *nav;

    switch (nav->mode) {
    case BADGE_NAV_SETUP:
        if (event == BADGE_NAV_SETUP_READY) nav->mode = BADGE_NAV_HOME;
        break;
    case BADGE_NAV_HOME:
        // 工牌主页：下键长按进入应用，避免确认键短按误触。
        if (event == BADGE_NAV_DOWN_LONG) nav->mode = BADGE_NAV_MENU;
        else if (event == BADGE_NAV_UP_LONG) nav->mode = BADGE_NAV_CARD;
        break;
    case BADGE_NAV_MENU:
        if (event == BADGE_NAV_UP) {
            nav->selected_menu = (uint8_t)((nav->selected_menu +
                BADGE_FEATURE_COUNT - 1) % BADGE_FEATURE_COUNT);
        } else if (event == BADGE_NAV_DOWN) {
            nav->selected_menu = (uint8_t)((nav->selected_menu + 1) %
                                            BADGE_FEATURE_COUNT);
        } else if (event == BADGE_NAV_CONFIRM) {
            nav->feature = nav->selected_menu;
            nav->mode = BADGE_NAV_FEATURE;
        } else if (event == BADGE_NAV_CONFIRM_LONG) {
            nav->mode = BADGE_NAV_HOME;
        }
        break;
    case BADGE_NAV_CARD:
        if (event == BADGE_NAV_CONFIRM_LONG || event == BADGE_NAV_CONFIRM ||
            event == BADGE_NAV_UP_LONG) nav->mode = BADGE_NAV_HOME;
        break;
    case BADGE_NAV_FEATURE:
        if (event == BADGE_NAV_CONFIRM_LONG) nav->mode = BADGE_NAV_MENU;
        break;
    }
    return nav->mode != before.mode || nav->selected_menu != before.selected_menu ||
           nav->feature != before.feature;
}
