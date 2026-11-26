#include "badge_navigation.h"

#include <assert.h>
#include <stdio.h>

int main(void)
{
    badge_nav_t nav;
    badge_nav_init(&nav, false);
    assert(nav.mode == BADGE_NAV_SETUP);
    assert(!badge_nav_dispatch(&nav, BADGE_NAV_CONFIRM_LONG));
    assert(nav.mode == BADGE_NAV_SETUP);
    assert(badge_nav_dispatch(&nav, BADGE_NAV_SETUP_READY));
    assert(nav.mode == BADGE_NAV_HOME);

    /* 工牌主页：短按确认不动作，下键长按进入应用轮播。 */
    assert(!badge_nav_dispatch(&nav, BADGE_NAV_UP));
    assert(!badge_nav_dispatch(&nav, BADGE_NAV_DOWN));
    assert(!badge_nav_dispatch(&nav, BADGE_NAV_CONFIRM));
    assert(!badge_nav_dispatch(&nav, BADGE_NAV_CONFIRM_LONG));
    assert(badge_nav_dispatch(&nav, BADGE_NAV_DOWN_LONG));
    assert(nav.mode == BADGE_NAV_MENU);
    assert(badge_nav_dispatch(&nav, BADGE_NAV_CONFIRM_LONG));
    assert(nav.mode == BADGE_NAV_HOME);
    assert(badge_nav_dispatch(&nav, BADGE_NAV_UP_LONG));
    assert(nav.mode == BADGE_NAV_CARD);
    assert(!badge_nav_dispatch(&nav, BADGE_NAV_DOWN));
    assert(badge_nav_dispatch(&nav, BADGE_NAV_CONFIRM_LONG));
    assert(nav.mode == BADGE_NAV_HOME);
    assert(badge_nav_dispatch(&nav, BADGE_NAV_DOWN_LONG));
    assert(nav.mode == BADGE_NAV_MENU);

    assert(badge_nav_dispatch(&nav, BADGE_NAV_UP));
    assert(nav.selected_menu == BADGE_FEATURE_SETTINGS);
    assert(badge_nav_dispatch(&nav, BADGE_NAV_CONFIRM));
    assert(nav.mode == BADGE_NAV_FEATURE && nav.feature == BADGE_FEATURE_SETTINGS);
    /* 应用内长按返回轮播，再长按返回工牌。 */
    assert(badge_nav_dispatch(&nav, BADGE_NAV_CONFIRM_LONG));
    assert(nav.mode == BADGE_NAV_MENU);
    assert(badge_nav_dispatch(&nav, BADGE_NAV_CONFIRM_LONG));
    assert(nav.mode == BADGE_NAV_HOME);

    badge_nav_init(&nav, true);
    assert(!badge_nav_dispatch(&nav, BADGE_NAV_CONFIRM));
    assert(badge_nav_dispatch(&nav, BADGE_NAV_DOWN_LONG));
    assert(nav.selected_menu == BADGE_FEATURE_VIBE);
    assert(badge_nav_dispatch(&nav, BADGE_NAV_CONFIRM));
    assert(nav.mode == BADGE_NAV_FEATURE && nav.feature == BADGE_FEATURE_VIBE);
    assert(badge_nav_dispatch(&nav, BADGE_NAV_CONFIRM_LONG));
    assert(nav.mode == BADGE_NAV_MENU);

    badge_nav_init(&nav, true);
    assert(nav.mode == BADGE_NAV_HOME);
    puts("badge navigation tests: PASS");
    return 0;
}
