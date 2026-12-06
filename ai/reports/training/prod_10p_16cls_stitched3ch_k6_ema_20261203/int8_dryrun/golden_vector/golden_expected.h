#ifndef GOLDEN_EXPECTED_H
#define GOLDEN_EXPECTED_H
#include <stdint.h>

/* Validation take person_1/biceps_curl/20261128_120939_person_1_biceps_curl, paired frame start 128. */
#define GOLDEN_INPUT_BYTES 321984U
#define GOLDEN_INPUT_CRC32 UINT32_C(0x7398E02D)
#define GOLDEN_OUTPUT_SCALE 0.0481774881482124f
#define GOLDEN_OUTPUT_OFFSET 9
static const int8_t expected_out_s8[16] = { 96, -50, -73, -39, -68, -20, -31, -30, -39, -37, -37, -58, -35, -30, -41, -24 };
static const float expected_logits_f32[16] = { 0x1.0c40940000000p+2f, -0x1.6bd61e0000000p+1f, -0x1.f9abc20000000p+1f, -0x1.2800a40000000p+1f, -0x1.dad65a0000000p+1f, -0x1.65ab700000000p+0f, -0x1.ed56640000000p+0f, -0x1.e101080000000p+0f, -0x1.2800a40000000p+1f, -0x1.1bab460000000p+1f, -0x1.1bab460000000p+1f, -0x1.9d2b8e0000000p+1f, -0x1.0f55ea0000000p+1f, -0x1.e101080000000p+0f, -0x1.3456000000000p+1f, -0x1.9700e00000000p+0f };
static const unsigned expected_class_idx = 0U;
static const char expected_class_name[] = "biceps_curl";
static const char *const golden_class_names[16] = {
    "biceps_curl", "chest_fly", "cross_body_hammer_curl", "forward_lunge", "front_raise", "goblet_squat_hold", "idle_background", "lateral_drag_curl", "lateral_raise", "reverse_fly", "shoulder_press", "simple_standing", "squat", "static_lunge_hold", "straight_leg_deadlift_glute_bridge", "y_raise"
};
#endif
