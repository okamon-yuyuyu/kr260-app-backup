#!/usr/bin/env python3
"""Export the current CNN_BASE stick3 regression checkpoint to TorchScript."""

from __future__ import annotations

import argparse
from collections.abc import Mapping
from pathlib import Path
from typing import Any

import torch
from torch import nn


IMAGE_HEIGHT = 160
IMAGE_WIDTH = 90
IMAGENET_MEAN = (0.485, 0.456, 0.406)
IMAGENET_STD = (0.229, 0.224, 0.225)

# -----------------------------------------------------------------------------
# F5 / no-command-line settings: edit these paths before running.
# Example: Path(r"C:\Users\yuma\KR260_AI\best_model\Point1\..._best_model.pth")
# PT_PATH and YAML_PATH=None save the outputs beside PTH_PATH automatically.
# -----------------------------------------------------------------------------
PTH_PATH: Path | None = None
PT_PATH: Path | None = None
YAML_PATH: Path | None = None
METHOD = "expert"  # expert, algorithm, or command
DROPOUT = 0.3


class Point1CNNRegressor(nn.Module):
    """CNN_BASE regression model used for stick3 / 100 prediction."""

    def __init__(self, dropout: float = 0.3) -> None:
        super().__init__()
        self.features = nn.Sequential(
            nn.Conv2d(3, 32, 3, padding=1), nn.BatchNorm2d(32), nn.ReLU(), nn.MaxPool2d(2),
            nn.Conv2d(32, 64, 3, padding=1), nn.BatchNorm2d(64), nn.ReLU(), nn.MaxPool2d(2),
            nn.Conv2d(64, 128, 3, padding=1), nn.BatchNorm2d(128), nn.ReLU(), nn.MaxPool2d(2),
            nn.Conv2d(128, 256, 3, padding=1), nn.BatchNorm2d(256), nn.ReLU(),
            nn.AdaptiveAvgPool2d((4, 4)),
        )
        self.regressor = nn.Sequential(
            nn.Flatten(),
            nn.Linear(256 * 4 * 4, 256),
            nn.ReLU(),
            nn.Dropout(dropout),
            nn.Linear(256, 1),
        )

    def forward(self, image: torch.Tensor) -> torch.Tensor:
        return self.regressor(self.features(image))


def load_checkpoint(path: Path) -> Any:
    try:
        return torch.load(path, map_location="cpu", weights_only=True)
    except TypeError:
        # Compatibility with PyTorch versions predating weights_only.
        return torch.load(path, map_location="cpu")


def extract_state_dict(checkpoint: Any) -> tuple[dict[str, torch.Tensor], Mapping[str, Any]]:
    if not isinstance(checkpoint, Mapping):
        raise ValueError("Checkpoint must be a mapping containing a state_dict.")

    metadata: Mapping[str, Any] = checkpoint
    candidate: Any = None
    for key in ("state_dict", "model_state_dict", "model"):
        value = checkpoint.get(key)
        if isinstance(value, Mapping) and value and all(torch.is_tensor(v) for v in value.values()):
            candidate = value
            break

    if candidate is None and checkpoint and all(torch.is_tensor(v) for v in checkpoint.values()):
        candidate = checkpoint

    if candidate is None:
        raise ValueError(
            "Could not find model weights. Expected a raw state_dict or a "
            "'state_dict', 'model_state_dict', or 'model' entry."
        )

    state: dict[str, torch.Tensor] = {}
    for original_name, value in candidate.items():
        if not torch.is_tensor(value):
            raise ValueError(f"Non-tensor state_dict entry: {original_name}")
        name = str(original_name)
        changed = True
        while changed:
            changed = False
            for prefix in ("module.", "_orig_mod."):
                if name.startswith(prefix):
                    name = name[len(prefix):]
                    changed = True
        state[name] = value

    # Some training wrappers save the actual CNN under a single "model." prefix.
    if state and all(name.startswith("model.") for name in state):
        state = {name[len("model."):]: value for name, value in state.items()}

    return state, metadata


def yaml_quote(value: str) -> str:
    return '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'


def write_config(path: Path, method: str) -> None:
    lines = [
        "%YAML:1.0",
        "---",
        f"architecture: {yaml_quote('cnn')}",
        f"model_type: {yaml_quote('regression')}",
        f"method: {yaml_quote(method)}",
        f"image_mode: {yaml_quote('GRAY_REPLICATED_RGB')}",
        f"normalization: {yaml_quote('IMAGENET')}",
        f"target_name: {yaml_quote('stick3')}",
        f"image_height: {IMAGE_HEIGHT}",
        f"image_width: {IMAGE_WIDTH}",
        "input_channels: 3",
        "target_scale: 100.0",
        "target_min: 0.0",
        "target_max: 100.0",
        "",
    ]
    path.write_text("\n".join(lines), encoding="utf-8")


def make_verification_inputs() -> list[torch.Tensor]:
    # Match the deployed preprocessing: one gray image copied to RGB, then
    # normalized independently with ImageNet channel statistics.
    generator = torch.Generator(device="cpu").manual_seed(12345)
    inputs: list[torch.Tensor] = []
    for _ in range(3):
        gray = torch.rand((1, 1, IMAGE_HEIGHT, IMAGE_WIDTH), generator=generator)
        rgb = gray.expand(1, 3, IMAGE_HEIGHT, IMAGE_WIDTH).clone()
        for channel, (mean, std) in enumerate(zip(IMAGENET_MEAN, IMAGENET_STD)):
            rgb[:, channel].sub_(mean).div_(std)
        inputs.append(rgb)
    return inputs


def export(args: argparse.Namespace) -> None:
    if not args.pth.is_file():
        raise FileNotFoundError(f"Checkpoint not found: {args.pth}")

    checkpoint = load_checkpoint(args.pth)
    state, metadata = extract_state_dict(checkpoint)

    model = Point1CNNRegressor(dropout=args.dropout)
    model.load_state_dict(state, strict=True)
    model.cpu().eval()

    output_dir = args.output_dir
    pt_path = args.pt or (
        output_dir / f"{args.pth.stem}_regression_torchscript.pt"
        if output_dir
        else args.pth.with_name(f"{args.pth.stem}_regression_torchscript.pt")
    )
    yaml_path = args.yaml or pt_path.with_suffix(".yaml")
    pt_path.parent.mkdir(parents=True, exist_ok=True)
    yaml_path.parent.mkdir(parents=True, exist_ok=True)

    example = torch.zeros((1, 3, IMAGE_HEIGHT, IMAGE_WIDTH), dtype=torch.float32)
    with torch.inference_mode():
        traced = torch.jit.trace(model, example, strict=True).eval()
        traced.save(str(pt_path))
        loaded = torch.jit.load(str(pt_path), map_location="cpu").eval()

        max_abs_error = 0.0
        outputs_close = True
        for sample in make_verification_inputs():
            expected = model(sample)
            actual = loaded(sample)
            if expected.shape != (1, 1) or actual.shape != (1, 1):
                raise RuntimeError(
                    f"Expected output shape [1,1], got eager={tuple(expected.shape)}, "
                    f"TorchScript={tuple(actual.shape)}"
                )
            error = float((expected - actual).abs().max().item())
            max_abs_error = max(max_abs_error, error)
            outputs_close = outputs_close and torch.allclose(
                expected, actual, rtol=1e-5, atol=1e-6
            )

    if not outputs_close:
        pt_path.unlink(missing_ok=True)
        raise RuntimeError(
            f"TorchScript output differs from PyTorch (max abs error {max_abs_error:.8g})."
        )

    write_config(yaml_path, args.method)
    print(f"Checkpoint: {args.pth}")
    print(f"TorchScript: {pt_path}")
    print(f"Config:      {yaml_path}")
    print(f"Input:       [1, 3, {IMAGE_HEIGHT}, {IMAGE_WIDTH}]")
    print("Output:      [1, 1] normalized stick3/100")
    print(f"Max abs error: {max_abs_error:.8g}")
    print("PyTorch/TorchScript outputs match: True")
    if isinstance(metadata, Mapping):
        keys = ("condition_id", "method", "seed", "epoch", "model_type")
        available = {key: metadata[key] for key in keys if key in metadata}
        if available:
            print(f"Checkpoint metadata: {available}")


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Export the Point1 CNN_BASE stick3 regression checkpoint for KR260 LibTorch."
    )
    parser.add_argument(
        "--pth", "--checkpoint", dest="pth", type=Path, default=PTH_PATH,
        help="trained regression checkpoint (.pth); defaults to PTH_PATH above",
    )
    parser.add_argument(
        "--pt", "--out", dest="pt", type=Path, default=PT_PATH,
        help="TorchScript output path; defaults beside the checkpoint",
    )
    parser.add_argument("--yaml", type=Path, default=YAML_PATH, help="OpenCV YAML output path")
    parser.add_argument(
        "--output-dir", type=Path,
        help="Directory for default .pt/.yaml names (ignored when explicit paths are given)",
    )
    parser.add_argument(
        "--method", choices=("expert", "algorithm", "command"), default=METHOD,
        help="dataset/control method represented by this checkpoint",
    )
    parser.add_argument("--dropout", type=float, default=DROPOUT)
    args = parser.parse_args()
    if not 0.0 <= args.dropout < 1.0:
        parser.error("--dropout must be in [0,1)")
    if args.pth is None:
        parser.error("Set PTH_PATH near the top of this script, or pass --pth /path/to/checkpoint.pth.")
    return args


def main() -> None:
    export(parse_args())


if __name__ == "__main__":
    main()
