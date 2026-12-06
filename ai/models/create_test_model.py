import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper

out_dir = "/home/shreyas/gym-station/ai/models"
rng = np.random.default_rng(42)

# Input: batch=1, channel=1, height=32, width=32
input_info = helper.make_tensor_value_info(
    "input", TensorProto.FLOAT, [1, 1, 32, 32]
)

output_info = helper.make_tensor_value_info(
    "output", TensorProto.FLOAT, [1, 3]
)

# Small convolution: 1 input channel, 4 output channels, 3x3 kernel
weights = rng.normal(0, 0.1, (4, 1, 3, 3)).astype(np.float32)
bias = np.zeros(4, dtype=np.float32)

# Three output classes
fc_weights = rng.normal(0, 0.1, (4, 3)).astype(np.float32)
fc_bias = np.zeros(3, dtype=np.float32)

initializers = [
    numpy_helper.from_array(weights, "conv_w"),
    numpy_helper.from_array(bias, "conv_b"),
    numpy_helper.from_array(fc_weights, "fc_w"),
    numpy_helper.from_array(fc_bias, "fc_b"),
]

nodes = [
    helper.make_node(
        "Conv", ["input", "conv_w", "conv_b"], ["conv"],
        kernel_shape=[3, 3], pads=[1, 1, 1, 1]
    ),
    helper.make_node("Relu", ["conv"], ["relu"]),
    helper.make_node("GlobalAveragePool", ["relu"], ["pool"]),
    helper.make_node("Flatten", ["pool"], ["flat"], axis=1),
    helper.make_node("Gemm", ["flat", "fc_w", "fc_b"], ["output"]),
]

graph = helper.make_graph(
    nodes,
    "STM32N6_TestCNN",
    [input_info],
    [output_info],
    initializer=initializers,
)

model = helper.make_model(
    graph,
    producer_name="gym-station-test",
    opset_imports=[helper.make_opsetid("", 13)],
)

model.ir_version = 9
onnx.checker.check_model(model)

path = f"{out_dir}/test_cnn.onnx"
onnx.save(model, path)

print(f"Model created: {path}")
print("Input shape:  [1, 1, 32, 32]")
print("Output shape: [1, 3]")
print("Format: ONNX, opset 13")
