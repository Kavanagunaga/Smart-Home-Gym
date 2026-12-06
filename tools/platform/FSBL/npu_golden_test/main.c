#include "board.h"
#include "golden_expected.h"
#include "stai_network.h"
#include "stm32n6xx_hal.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

enum { GOLDEN_RUNS = 5, OUTPUT_CLASSES = 16, ORT_MAX_DIFF = 6 };
_Static_assert(STAI_NETWORK_IN_1_SIZE_BYTES == GOLDEN_INPUT_BYTES, "Golden input size differs");
_Static_assert(STAI_NETWORK_OUT_1_SIZE_BYTES == OUTPUT_CLASSES, "Unexpected output size");
_Static_assert(STAI_NETWORK_IN_1_FORMAT == STAI_FORMAT_S8, "Expected signed input");
_Static_assert(STAI_NETWORK_OUT_1_FORMAT == STAI_FORMAT_S8, "Expected signed output");

extern uint8_t __weights_start[], __weights_end[], __weights_load[];
extern uint8_t __activation_start[], __activation_end[];

static uint8_t golden_shadow[GOLDEN_INPUT_BYTES]
    __attribute__((section(".golden_shadow"), aligned(64)));
STAI_ALIGNED(STAI_NETWORK_CONTEXT_ALIGNMENT)
static stai_network network_context[STAI_NETWORK_CONTEXT_SIZE];

static uint32_t input_crc32(const uint8_t *data)
{
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < GOLDEN_INPUT_BYTES; ++i) {
        crc ^= data[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1U) ? UINT32_C(0xEDB88320) : 0U);
    }
    return ~crc;
}

static void check_stai(const char *stage, stai_return_code status)
{
    if (status != STAI_SUCCESS)
        golden_fail(stage, status);
}

/* Put a hardware breakpoint here to inject the input after SRAM and caches
   have been initialized, and before the first CRC read. */
__attribute__((noipa, used))
void golden_input_breakpoint(void)
{
    __asm volatile("" ::: "memory");
}

/* UART uses blocking writes. The result has left the MCU at this breakpoint. */
__attribute__((noipa, used))
void golden_result_breakpoint(void)
{
    __asm volatile("" ::: "memory");
}

static void wait_for_input(uint8_t *input)
{
    memset(input, 0, GOLDEN_INPUT_BYTES);
    SCB_CleanInvalidateDCache_by_Addr(input, GOLDEN_INPUT_BYTES);
    printf("[GOLDEN WAIT] input=%p bytes=%u crc32=%08" PRIX32 "\r\n",
           (void *)input, GOLDEN_INPUT_BYTES, GOLDEN_INPUT_CRC32);
    printf("[GOLDEN GDB] restore golden_input_s8.bin binary 0x%08" PRIxPTR "\r\n",
           (uintptr_t)input);
    golden_input_breakpoint();
    for (;;) {
        /* ST-LINK writes RAM independently of the CPU D-cache. */
        SCB_InvalidateDCache_by_Addr(input, GOLDEN_INPUT_BYTES);
        if (input_crc32(input) == GOLDEN_INPUT_CRC32)
            break;
        HAL_Delay(250);
    }
    memcpy(golden_shadow, input, GOLDEN_INPUT_BYTES);
    puts("[GOLDEN INPUT] CRC32 verified\r");
}

static void print_vector(const char *tag, const int8_t *values)
{
    printf("%s", tag);
    for (unsigned i = 0; i < OUTPUT_CLASSES; ++i)
        printf(" %d", values[i]);
    printf("\r\n");
}

int main(void)
{
    board_init();
    printf("\r\n[GOLDEN BOOT] CPU=%" PRIu32 " Hz input=%u bytes runs=%u\r\n",
           SystemCoreClock, GOLDEN_INPUT_BYTES, GOLDEN_RUNS);
    board_init_npu();
    size_t weights_size = (uintptr_t)__weights_end - (uintptr_t)__weights_start;
    memcpy(__weights_start, __weights_load, weights_size);
    SCB_CleanDCache_by_Addr(__weights_start, (int32_t)weights_size);

    check_stai("runtime_init", stai_runtime_init());
    check_stai("network_init", stai_network_init(network_context));
    stai_ptr inputs[STAI_NETWORK_IN_NUM], outputs[STAI_NETWORK_OUT_NUM];
    stai_size input_count = STAI_NETWORK_IN_NUM, output_count = STAI_NETWORK_OUT_NUM;
    check_stai("get_inputs", stai_network_get_inputs(network_context, inputs, &input_count));
    check_stai("get_outputs", stai_network_get_outputs(network_context, outputs, &output_count));
    uint8_t *input = inputs[0];
    const int8_t *output = (const int8_t *)outputs[0];
    if (input_count != 1 || output_count != 1 || input != __activation_start ||
        (uintptr_t)output < (uintptr_t)__activation_start ||
        (uintptr_t)output > (uintptr_t)__activation_end - OUTPUT_CLASSES ||
        ((uintptr_t)output % STAI_NETWORK_OUT_1_ALIGNMENT) != 0)
        golden_fail("buffer_contract", (uintptr_t)input);

    wait_for_input(input);
    bool all_match = true;
    int8_t first_run[OUTPUT_CLASSES];
    for (unsigned iteration = 1; iteration <= GOLDEN_RUNS; ++iteration) {
        /* The current graph shares output and activation scratch with input. */
        memcpy(input, golden_shadow, GOLDEN_INPUT_BYTES);
        uint32_t crc = input_crc32(input);
        if (crc != GOLDEN_INPUT_CRC32)
            golden_fail("iteration_input_crc", crc);
        SCB_CleanDCache_by_Addr(input, GOLDEN_INPUT_BYTES);
        printf("[GOLDEN START] %u\r\n", iteration);
        uint32_t wall_start = HAL_GetTick();
        uint32_t start = DWT->CYCCNT;
        stai_return_code status = stai_network_run(network_context, STAI_MODE_SYNC);
        uint32_t cycles = DWT->CYCCNT - start;
        uint32_t wall_ms = HAL_GetTick() - wall_start;
        check_stai("network_run", status);
        SCB_InvalidateDCache_by_Addr((volatile void *)output, OUTPUT_CLASSES);

        unsigned best = 0;
        int max_abs_diff = 0;
        int sum_abs_diff = 0;
        int repeat_max_abs_diff = 0;
        if (iteration == 1)
            memcpy(first_run, output, sizeof(first_run));
        for (unsigned i = 0; i < OUTPUT_CLASSES; ++i) {
            int difference = (int)output[i] - (int)expected_out_s8[i];
            if (difference < 0)
                difference = -difference;
            if (difference > max_abs_diff)
                max_abs_diff = difference;
            sum_abs_diff += difference;
            difference = (int)output[i] - first_run[i];
            if (difference < 0)
                difference = -difference;
            if (difference > repeat_max_abs_diff)
                repeat_max_abs_diff = difference;
            if (output[i] > output[best])
                best = i;
        }
        uint32_t us = (uint32_t)((uint64_t)cycles * 1000000U / SystemCoreClock);
        double top_logit = (output[best] - GOLDEN_OUTPUT_OFFSET) * (double)GOLDEN_OUTPUT_SCALE;
        all_match &= repeat_max_abs_diff == 0 && max_abs_diff <= ORT_MAX_DIFF && best == expected_class_idx;
        print_vector("[GOLDEN ACTUAL]  ", output);
        print_vector("[GOLDEN EXPECTED]", expected_out_s8);
        printf("[GOLDEN RUN] %u max_abs_diff=%d mean_abs_diff=%.2f repeat_max_abs_diff=%d "
               "top1=%u:%s logit=%.6f expected=%u:%s "
               "ort_logit=%.6f cycles=%" PRIu32 " dwt_ms=%" PRIu32 ".%03" PRIu32
               " wall_ms=%" PRIu32 "\r\n",
               iteration, max_abs_diff, (double)sum_abs_diff / OUTPUT_CLASSES, repeat_max_abs_diff,
               best, golden_class_names[best], top_logit, expected_class_idx,
               expected_class_name, (double)expected_logits_f32[expected_class_idx],
               cycles, us / 1000U, us % 1000U, wall_ms);
    }
    printf("[GOLDEN RESULT] %s (%u runs)\r\n", all_match ? "PASS" : "FAIL", GOLDEN_RUNS);
    golden_result_breakpoint();
    for (;;)
        __WFI();
}
