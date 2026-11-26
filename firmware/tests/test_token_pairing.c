#include "token_pairing.h"

#include <assert.h>
#include <stdio.h>

int main(void)
{
    token_pairing_t pair;
    token_pairing_reset(&pair);
    assert(token_pairing_visible(&pair, 0) == TOKEN_NO_PASSKEY);

    token_pairing_open(&pair, 1000, 0);
    assert(pair.code >= 100000u && pair.code <= 999999u);
    assert(token_pairing_open_at(&pair, 1000));
    assert(token_pairing_visible(&pair, 1000) == pair.code);
    assert(token_pairing_start(&pair, 1000, true) == pair.code);

    token_pairing_reset(&pair);
    assert(token_pairing_start(&pair, 1000, false) == TOKEN_NO_PASSKEY);
    puts("token pairing tests: PASS");
    return 0;
}
