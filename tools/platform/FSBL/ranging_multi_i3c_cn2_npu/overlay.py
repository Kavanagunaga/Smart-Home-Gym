"""Apply live-NPU changes to the baseline sources only in this target's build."""

import argparse
import importlib.util
import json
from pathlib import Path


FSBL = Path(__file__).resolve().parents[1]
BASELINE = FSBL / "ranging_multi_i3c_cn6_arduino_eth_vis"
spec = importlib.util.spec_from_file_location("baseline", BASELINE / "overlay.py")
base = importlib.util.module_from_spec(spec)
spec.loader.exec_module(base)
replace = base.replace


def eth_memory():
    src = (FSBL / "eth_vis/Src/eth_memory.c").read_text()
    src = replace(src, "static uint32_t entry_mpu_control;", """extern uint8_t __eth_desc_limit[], __eth_data_limit[];
#define DESC_BASE ((uintptr_t)__eth_desc_start)
#define DESC_END ((uintptr_t)__eth_desc_limit)
#define DATA_BASE ((uintptr_t)__eth_data_start)
#define DATA_END ((uintptr_t)__eth_data_limit)
static uint32_t entry_mpu_control;""")
    src = replace(src, """        SCB_CleanInvalidateDCache_by_Addr((void *)ETH_E1_DESC_BASE,
                                        ETH_E1_MEMORY_END - ETH_E1_DESC_BASE);""", """        SCB_CleanInvalidateDCache_by_Addr((void *)DESC_BASE, DESC_END - DESC_BASE);
        SCB_CleanInvalidateDCache_by_Addr((void *)DATA_BASE, DATA_END - DATA_BASE);""")
    return (src.replace("ETH_E1_DATA_BASE - 1U", "DESC_END - 1U")
            .replace("ETH_E1_DESC_BASE", "DESC_BASE").replace("ETH_E1_DATA_BASE", "DATA_BASE")
            .replace("ETH_E1_MEMORY_END", "DATA_END"))


def eth_board():
    src = (FSBL / "eth_e2/Src/eth_board_e2.c").read_text()
    start = src.index("void eth_e1_security_dump(void)")
    end = src.index("void HAL_ETH_MspInit", start)
    return src[:start] + r"""void eth_e1_security_dump(void) {
    /* RISAF2 covers Ethernet DMA, RISAF3 covers the ToF heap, and
       RISAF4..6 cover the NPU's interconnect. The HAL clears on read. */
    static RISAF_TypeDef *const controllers[] = {RISAF2, RISAF3, RISAF4, RISAF5, RISAF6};
    static RISAF_IllegalAccess_t first_fault[sizeof(controllers) / sizeof(controllers[0])];
    for (unsigned i = 0; i < sizeof(controllers) / sizeof(controllers[0]); ++i) {
        if (first_fault[i].ErrorType == RISAF_ILLEGAL_ACCESS_NONE)
            HAL_RIF_RISAF_GetIllegalAccess(controllers[i], &first_fault[i]);
        const RISAF_IllegalAccess_t *fault = &first_fault[i];
        printf("[E1 RIF] RISAF%u first_error=0x%lX cid=0x%lX attr=0x%lX access=%lu addr=0x%08lX\n",
               i + 2, (unsigned long)fault->ErrorType, (unsigned long)fault->Data.CID,
               (unsigned long)fault->Data.SecPriv, (unsigned long)fault->Data.AccessType,
               (unsigned long)fault->Data.Address);
    }
}

""" + src[end:]


def network_contract(manifest, run):
    config = json.loads(manifest.read_text())
    model = json.loads(run.read_text())
    align, norm = config["alignment"], config["normalization"]
    if (tuple(model["input_shape"]) != (1, 32, 3, 86, 39)
            or model["motion_stride"] != 6 or config["depth_mode"] != "absolute"
            or config["representation"] != "stitched_mask" or config["window_frames"] != 32
            or config["stride_frames"] != 8 or config["background_subtraction"]["enabled"]
            or tuple(align[k] for k in ("overlap_rows_px", "sensor_b_dx_px", "stitch_blend_mode", "max_pair_skew_us"))
            != (22, 3, "depth_gated_blend", 50000)
            or tuple(norm[k] for k in ("min_mm", "max_mm", "invalid_depth_mm", "invalid_fill"))
            != (300, 3000, 12000, 0)):
        raise ValueError("manifest and checkpoint do not match the live preprocessing contract")
    names = sorted(config["class_labels"], key=config["class_labels"].get)
    if names != model["classes"] or len(names) != 16:
        raise ValueError("manifest class order differs from the classifier")
    return "static const char *const live_class_names[16] = {\n    " + ",\n    ".join(map(json.dumps, names)) + "\n};\n"


def source_for(kind):
    if kind == "eth_memory":
        return eth_memory()
    if kind == "eth_board":
        return eth_board()
    if kind == "event":
        return base.event_source(i3c2_route="cn2", cn2_dual_sdr_5mhz=True)
    if kind == "eth_dual":
        src = (BASELINE / "eth_dual.c").read_text()
        src = replace(src, "        eth_e1_security_dump();\n    }",
                      "    }\n    eth_e1_security_dump();")
        return '#include "npu_live.h"\n' + replace(src,
            "    if (cycles > service_max_cycles) service_max_cycles = cycles;",
            "    if (cycles > service_max_cycles) service_max_cycles = cycles;\n    npu_live_service();")
    src = base.SOURCES[kind]("cn2") if kind in base.ROUTED_SOURCES else base.SOURCES[kind]()
    if kind == "main":
        src = '#include "npu_live.h"\n' + replace(src, "  SystemIsolation_Config();",
                                                  "  SystemIsolation_Config();\n  npu_live_init();")
    elif kind == "app":
        src = '#include "npu_live.h"\n' + replace(src, "    eth_dual_network_init();",
                                                  "    live_heap_report();\n    eth_dual_network_init();")
    elif kind == "ranging":
        src = '#include "npu_live.h"\n#include "live_preprocess.h"\n' + replace(
            src, "    eth_dual_offer(id, depth, s->processed_frame, s->capture_stamp_us);",
            "    npu_live_frame(id == DUAL_ARDUINO ? LIVE_A : LIVE_B, depth, s->capture_stamp_us);\n"
            "    eth_dual_offer(id, depth, s->processed_frame, s->capture_stamp_us);")
    return src


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kind")
    parser.add_argument("output", type=Path)
    parser.add_argument("--manifest", type=Path)
    parser.add_argument("--run", type=Path)
    args = parser.parse_args()
    content = network_contract(args.manifest, args.run) if args.kind == "contract" else source_for(args.kind)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(content)
