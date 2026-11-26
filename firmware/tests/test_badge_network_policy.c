#include <assert.h>
#include <stdio.h>
#include "badge_network_policy.h"

int main(void)
{
    assert(!badge_network_needs_connect("home", "saved", "home", "", true));
    assert(!badge_network_needs_connect("home", "saved", "home", "saved", true));
    assert(badge_network_needs_connect("home", "saved", "home", "new", true));
    assert(badge_network_needs_connect("home", "saved", "other", "", true));
    assert(badge_network_needs_connect("home", "saved", "home", "", false));
    puts("Network reconnect decisions: PASS");
}
