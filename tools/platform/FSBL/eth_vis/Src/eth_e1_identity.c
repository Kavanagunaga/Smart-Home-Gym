#include "eth_e1_identity.h"
#include <stddef.h>

bool eth_e1_make_mac(const uint32_t uid[3], uint8_t mac[6]) {
    if (uid == NULL || mac == NULL || (uid[0] | uid[1] | uid[2]) == 0U ||
        (uid[0] & uid[1] & uid[2]) == UINT32_MAX) {
        return false;
    }
    /* Stable, board-specific locally administered address. UID is read, never programmed. */
    uint64_t hash = UINT64_C(14695981039346656037);
    for (unsigned i = 0; i < 3; ++i) {
        for (unsigned byte = 0; byte < 4; ++byte) {
            hash = (hash ^ ((uid[i] >> (8U * byte)) & 0xffU)) * UINT64_C(1099511628211);
        }
    }
    mac[0] = 0x02U;
    for (unsigned i = 1; i < 6; ++i) {
        mac[i] = (uint8_t)(hash >> (8U * (i - 1U)));
    }
    return true;
}
