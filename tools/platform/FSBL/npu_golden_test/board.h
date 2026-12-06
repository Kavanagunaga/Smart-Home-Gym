#ifndef GOLDEN_BOARD_H
#define GOLDEN_BOARD_H

void board_init(void);
void board_init_npu(void);
void golden_fail(const char *stage, unsigned long status) __attribute__((noreturn));

#endif
