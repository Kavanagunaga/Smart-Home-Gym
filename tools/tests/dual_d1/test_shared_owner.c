/* Reuse the Stage 3 fake HAL and cache fixtures to exercise the D1 transport. */
#define main baseline_fixture_main
#include "../i3c_async_lifetime/test_async_lifetime.c"
#undef main

int main(void) {
    setup();
    devices[1].bus = &handles[0];
    CHECK(platform_i3c_dma_rx_prepare(&devices[0], output[0], sizeof output[0]) == 0);
    CHECK(platform_i3c_dma_rx_prepare(&devices[1], output[1], sizeof output[1]) < 0);
    CHECK(vl53l9_read_async(&devices[1], 0x1234, output[0], 4) < 0);
    CHECK(add_calls == 0 && prepare_calls == 1);

    CHECK(vl53l9_read_async(&devices[0], 0x1234, output[0], 4) == 0);
    const I3C_XferTypeDef *context = handles[0].pXferData;
    clobber_stack();
    CHECK(context->RxBuf.pBuffer == output[0] && context->RxBuf.Size == 4);
    CHECK(platform_i3c_dma_rx_finish(&devices[0], true) < 0); /* HAL still owns DMA. */
    stop_hardware(0);
    CHECK(platform_i3c_dma_rx_finish(&devices[1], true) < 0);
    CHECK(platform_i3c_dma_rx_finish(&devices[1], false) < 0);
    CHECK(start(1) < 0 && invalidate_calls == 0);
    CHECK(platform_i3c_dma_rx_finish(&devices[0], true) == 0);
    CHECK(invalidate_calls == 1);

    CHECK(start(1) == 0);
    CHECK(handles[0].pXferData == context);
    CHECK(context->RxBuf.pBuffer == output[1]);
    stop_hardware(0);
    CHECK(platform_i3c_dma_rx_finish(&devices[1], true) == 0);
    CHECK(invalidate_calls == 2);

    /* Each controller has its own persistent context and completion ownership. */
    devices[1].bus = &handles[1];
    CHECK(start(0) == 0 && start(1) == 0);
    CHECK(handles[0].pXferData != handles[1].pXferData);
    stop_hardware(1);
    CHECK(platform_i3c_dma_rx_finish(&devices[1], true) == 0);
    CHECK(platform_i3c_dma_rx_finish(&devices[0], true) < 0);
    CHECK(handles[0].pXferData->RxBuf.pBuffer == output[0]);
    stop_hardware(0);
    CHECK(platform_i3c_dma_rx_finish(&devices[0], true) == 0);
    CHECK(invalidate_calls == 4);
    return 0;
}
