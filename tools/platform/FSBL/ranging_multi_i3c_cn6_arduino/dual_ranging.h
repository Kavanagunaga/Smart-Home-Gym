#ifndef DUAL_RANGING_H
#define DUAL_RANGING_H

#include <stdint.h>

enum { DUAL_CAMERA = 0, DUAL_ARDUINO = 1, DUAL_BOARD = 255 };

void dual_start_camera_clock(void);
void dual_require(uint8_t id, const char *stage, int rc);
void dual_log_ready(uint8_t id);
void dual_begin_stream(void);
void dual_frame_irq(uint16_t pin);
void dual_trigger(uint8_t id, uint32_t period_us);
void dual_wait_frame_ready(uint8_t id);
void dual_retire_frame(uint8_t id, const uint8_t *raw, uint16_t size,
                       uint16_t width, uint16_t height, uint8_t binning, uint8_t dss);
void dual_record_processed(uint8_t id, const float *depth, uint16_t width, uint16_t height);
void dual_report_frames(void);

#endif
