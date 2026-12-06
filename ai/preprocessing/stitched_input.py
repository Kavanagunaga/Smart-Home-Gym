"""Shared manifest and model contract for masked stitched inputs."""

from dataclasses import asdict, dataclass, replace

from .align import PORTRAIT_SHAPE, PORTRAIT_TRANSFORM, StitchGeometry

STITCHED_MASK = "stitched_mask"
STITCHED_CHANNELS = ("stitched_depth_norm", "stitched_valid_mask")
STITCHED_INPUT_KEY = "vl53l9_stitched_input"


@dataclass(frozen=True)
class StitchedInput:
    frames: int
    geometry: StitchGeometry
    motion_stride: int = 0

    def __post_init__(self):
        if type(self.frames) is not int or self.frames < 1:
            raise ValueError("stitched window_frames must be positive")
        if type(self.motion_stride) is not int or self.motion_stride < 0:
            raise ValueError("motion_stride must be a nonnegative integer")

    @property
    def shape(self):
        height, width = PORTRAIT_SHAPE
        return (1, self.frames, 2 + int(self.motion_stride > 0),
                2 * height - self.geometry.overlap_rows_px, width - abs(self.geometry.sensor_b_dx_px))

    def with_stride(self, motion_stride):
        return replace(self, motion_stride=motion_stride)

    def as_metadata(self):
        return {"input_shape": list(self.shape), "geometry": asdict(self.geometry), "motion_stride": self.motion_stride}

    def match(self, metadata):
        """Resolve the model's stride while checking the stored dataset geometry."""
        if not isinstance(metadata, dict):
            raise ValueError("model is missing its stitched input geometry and motion stride")
        spec = self.with_stride(metadata.get("motion_stride"))
        if spec.as_metadata() != metadata:
            raise ValueError("model stitched input shape or geometry differs from the manifest")
        return spec

    @classmethod
    def from_manifest(cls, manifest):
        alignment = manifest["alignment"]
        geometry = StitchGeometry(alignment["overlap_rows_px"], alignment["sensor_b_dx_px"], alignment["stitch_blend_mode"])
        spec = cls(manifest["window_frames"], geometry)
        if (manifest.get("window_shape") != list(spec.shape[1:])
                or tuple(manifest["normalization"]["channels"]) != STITCHED_CHANNELS
                or manifest.get("depth_mode", "absolute") != "absolute"
                or alignment.get("stitch_top_sensor") != "sensor_a"):
            raise ValueError("stitched manifest shape, channels or orientation differs from its geometry")
        if alignment["portrait_transform"] != PORTRAIT_TRANSFORM:
            raise ValueError("stitched manifest portrait transform differs from the supported orientation")
        expected_geometry = asdict(geometry)
        for group in manifest.get("splits", {}).values():
            for record in group:
                if record.get("geometry") != expected_geometry:
                    raise ValueError(f"stitched take geometry differs from manifest: {record['session']}")
        return spec
