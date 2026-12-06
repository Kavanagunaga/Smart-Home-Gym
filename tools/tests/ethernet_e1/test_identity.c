#include "eth_e1_identity.h"
#include <assert.h>
#include <string.h>

int main(void) {
    const uint32_t uid[3] = { 0x12345678, 0x9abcdef0, 0x01020304 };
    const uint32_t other[3] = { 0x12345679, 0x9abcdef0, 0x01020304 };
    const uint32_t empty[3] = {0}, missing[3] = { UINT32_MAX, UINT32_MAX, UINT32_MAX };
    uint8_t first[6], second[6], different[6];
    assert(eth_e1_make_mac(uid, first));
    assert((first[0] & 3U) == 2U); /* Locally administered, unicast. */
    assert(eth_e1_make_mac(uid, second));
    assert(memcmp(first, second, sizeof first) == 0);
    assert(eth_e1_make_mac(other, different));
    assert(memcmp(first, different, sizeof first) != 0);
    assert(!eth_e1_make_mac(empty, second));
    assert(!eth_e1_make_mac(missing, second));
    assert(!eth_e1_make_mac(NULL, second));
    assert(!eth_e1_make_mac(uid, NULL));
    return 0;
}
