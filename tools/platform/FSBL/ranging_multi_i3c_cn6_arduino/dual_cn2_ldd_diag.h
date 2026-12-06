#ifndef DUAL_CN2_LDD_DIAG_H
#define DUAL_CN2_LDD_DIAG_H

#include <stdint.h>

void dual_ldd_profile(uint8_t id);
void dual_ldd_boundary(uint8_t id, const char *phase, int operation_rc);
void dual_ldd_check(uint8_t id, const char *phase);
void dual_ldd_verified(uint8_t id, uint32_t frame);
void dual_ldd_report(void);

#endif
