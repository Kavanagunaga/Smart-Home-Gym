"""Compact frame encoder with a temporal Conv2d classifier."""

from dataclasses import dataclass
import math

import torch
from torch import nn

HEIGHT, WIDTH = 54, 42


@dataclass(frozen=True)
class ModelConfig:
    frames: int
    channels: int
    classes: int
    height: int = HEIGHT
    width: int = WIDTH

    def __post_init__(self):
        if min(self.frames, self.channels, self.classes, self.height, self.width) < 1:
            raise ValueError("model dimensions must be positive")

    @property
    def input_shape(self):
        return 1, self.frames, self.channels, self.height, self.width


def conv_block(in_channels, out_channels, kernel=3, *, stride=1, padding=1, groups=1):
    return nn.Sequential(
        nn.Conv2d(in_channels, out_channels, kernel, stride=stride, padding=padding, groups=groups, bias=False),
        nn.BatchNorm2d(out_channels),
        nn.ReLU(inplace=True),
    )


class SpatialTemporalClassifier(nn.Module):
    """Accept (N,T,C,H,W) and return class logits for each window."""

    def __init__(self, config, dropout=0.0):
        super().__init__()
        self.config = config
        # Each early vertical pooling stage must divide the tile height exactly.
        self.tile_height = ((config.height + 17) // 18) * 18
        width = config.width
        pools = []
        for vertical, horizontal in ((2, 2), (3, 3), (3, 2)):
            horizontal = min(width, horizontal)
            pools.append(nn.AvgPool2d((vertical, horizontal)))
            width //= horizontal
        self.spatial = nn.Sequential(
            pools[0],
            conv_block(config.channels, 16, kernel=(1, 3), padding=(0, 1)),
            pools[1],
            conv_block(16, 16, kernel=(1, 3), padding=(0, 1), groups=16),
            conv_block(16, 32, kernel=1, padding=0),
            pools[2],
            conv_block(32, 48, kernel=(1, 3), padding=(0, 1)),
            conv_block(48, 64, kernel=(1, 3), padding=(0, 1)),
            nn.AvgPool2d((self.tile_height // 18, width)),
        )
        self.temporal = nn.Sequential(
            conv_block(64, 64, kernel=(3, 1), padding=(1, 0)),
            conv_block(64, 96, kernel=(3, 1), stride=(2, 1), padding=(1, 0)),
            conv_block(96, 96, kernel=(3, 1), stride=(2, 1), padding=(1, 0)),
            nn.AdaptiveAvgPool2d(1),
        )
        self.dropout = nn.Dropout(dropout)
        self.head = nn.Linear(96, config.classes)

    def frame_features(self, window):
        # Stack frames along height to preserve batch size one on Neural-ART.
        # Pad each frame separately so pooling cannot cross frame boundaries.
        config = self.config
        if self.tile_height != config.height:
            window = window.reshape(-1, config.frames * config.channels, config.height, config.width)
            pad = window.new_zeros((window.shape[0], config.frames * config.channels,
                                    self.tile_height - config.height, config.width))
            window = torch.cat((window, pad), dim=2)
        frames = window.reshape(-1, config.frames, config.channels, self.tile_height * config.width)
        tiled = frames.transpose(1, 2).reshape(-1, config.channels, config.frames * self.tile_height, config.width)
        return self.spatial(tiled)

    def pooled_features(self, window):
        return self.temporal(self.frame_features(window)).flatten(1)

    def classify_features(self, features):
        if self.training and self.dropout.p:
            features = self.dropout(features)
        return self.head(features)

    def forward(self, window):
        return self.classify_features(self.pooled_features(window))


def model_cost(model):
    """Count parameters and estimate convolution and linear MACs for one window."""
    macs = 0

    def count(module, inputs, output):
        nonlocal macs
        fan_in = (module.in_channels // module.groups * math.prod(module.kernel_size)
                  if isinstance(module, nn.Conv2d) else module.in_features)
        macs += output.numel() * fan_in

    hooks = [layer.register_forward_hook(count) for layer in model.modules()
             if isinstance(layer, (nn.Conv2d, nn.Linear))]
    previous_mode = model.training
    try:
        model.eval()
        parameter = next(model.parameters())
        with torch.inference_mode():
            model(parameter.new_zeros(model.config.input_shape))
    finally:
        for hook in hooks:
            hook.remove()
        model.train(previous_mode)
    return sum(p.numel() for p in model.parameters()), macs


def load_checkpoint(path):
    """Recreate the CPU model and recover run metadata from a state-dict checkpoint."""
    checkpoint = torch.load(path, map_location="cpu", weights_only=True)
    config = ModelConfig(**checkpoint["model_config"])
    model = SpatialTemporalClassifier(config, dropout=checkpoint.get("dropout", 0.0))
    model.load_state_dict(checkpoint["model_state"])
    return model.eval(), checkpoint
