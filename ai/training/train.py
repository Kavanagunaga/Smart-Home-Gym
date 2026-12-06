"""Train on manifest-defined sessions and export the best validation checkpoint."""

import argparse
import csv
from dataclasses import asdict
from itertools import chain
import json
from pathlib import Path
import random

import numpy as np
import torch
from torch import nn
from torch.utils.data import DataLoader

from .data import DEPTH_MODES, DEFAULT_MANIFEST, DEFAULT_REPORT_DIR, DepthAugment, WindowManifest, class_weights
from .ema import WeightEMA
from .evaluate import run_epoch, save_validation
from .export import save_export
from .losses import SupConLoss
from .model import SpatialTemporalClassifier, load_checkpoint, model_cost
from .sampling import SubjectBalancedBatchSampler

MIN_LR = 1e-5
LABEL_SMOOTHING = 0.05
WEIGHT_DECAY = 1e-4
BN_MOMENTUM = 0.05


def training_augmentation(manifest, args):
    depth_offset = args.depth_offset_mm if manifest.depth_mode == "absolute" else 0.0
    return DepthAugment(manifest.depth_span_mm, manifest.invalid_fill, depth_offset_mm=depth_offset,
                        max_shift_px=args.spatial_shift_px, scale_jitter=args.scale_jitter,
                        pixel_dropout=args.pixel_dropout, region_dropout_prob=args.region_dropout_prob)


def load_motion_teacher(path, manifest, device):
    model, checkpoint = load_checkpoint(path)
    if model.config != manifest.teacher_model_config or tuple(checkpoint.get("classes", ())) != manifest.classes:
        raise ValueError("teacher checkpoint must use six channels and match the manifest's class order and window shape")
    if (checkpoint.get("depth_mode", "absolute") != manifest.depth_mode
            or checkpoint.get("relative_depth") != manifest.relative_depth):
        raise ValueError("teacher checkpoint depth normalization or background reference differs from the manifest")
    return model.to(device).requires_grad_(False).eval()


def train(args):
    torch.set_num_threads(args.cpu_threads)
    torch.manual_seed(args.seed)
    random.seed(args.seed)
    np.random.seed(args.seed)
    device = torch.device("cuda" if args.device == "auto" and torch.cuda.is_available() else
                          "cpu" if args.device == "auto" else args.device)
    if device.type == "cuda" and not torch.cuda.is_available():
        raise ValueError("CUDA is unavailable. Use --device cpu or --device auto.")

    manifest = WindowManifest.load(args.manifest)
    if args.depth_mode != manifest.depth_mode:
        raise ValueError(f"--depth-mode {args.depth_mode} does not match the manifest ({manifest.depth_mode})")
    augment = training_augmentation(manifest, args)
    if manifest.depth_mode == "relative" and args.depth_offset_mm:
        print("Relative depth uses --depth-offset-mm 0.", flush=True)
    use_supcon = args.supcon_weight > 0
    balanced_batches = args.subject_balanced_batches or use_supcon
    teacher = load_motion_teacher(args.teacher_checkpoint, manifest, device) if args.teacher_checkpoint else None
    model_config = manifest.teacher_model_config if args.teacher_motion_delta else manifest.config_for_motion(args.motion_stride)
    stitched_input = (manifest.stitched_input.with_stride(args.motion_stride).as_metadata()
                      if manifest.stitched_input is not None else None)
    train_data = manifest.dataset("train", augment=augment, include_identity=use_supcon,
                                  motion_channels=args.teacher_motion_delta or teacher is not None,
                                  motion_stride=args.motion_stride)
    val_data = manifest.dataset("val", motion_channels=args.teacher_motion_delta, motion_stride=args.motion_stride)
    weights = class_weights(train_data.class_counts)
    loaders = {}
    for split, data in (("train", train_data), ("val", val_data)):
        batch_options = {"batch_size": args.batch_size, "shuffle": split == "train"}
        if split == "train" and balanced_batches:
            gap = (manifest.frames + manifest.stride_frames - 1) // manifest.stride_frames
            batch_options = {"batch_sampler": SubjectBalancedBatchSampler(
                data.files, args.batch_size, minimum_gap=gap, seed=args.seed,
            )}
        loaders[split] = DataLoader(data, **batch_options,
                                    num_workers=args.num_workers, persistent_workers=args.num_workers > 0,
                                    pin_memory=device.type == "cuda",
                                    generator=torch.Generator().manual_seed(args.seed + (split == "val")))
    model = SpatialTemporalClassifier(model_config, dropout=args.dropout).to(device)
    for layer in model.modules():
        if isinstance(layer, nn.BatchNorm2d):
            layer.momentum = BN_MOMENTUM
    parameters, macs = model_cost(model)
    ema = WeightEMA(model, args.ema_decay) if args.ema_decay else None
    validation_model = ema.model if ema is not None else model
    criterion = nn.CrossEntropyLoss(weight=weights.to(device), label_smoothing=LABEL_SMOOTHING)
    supcon = SupConLoss(model.head.in_features, args.supcon_temp).to(device) if use_supcon else None
    optimized = model.parameters() if supcon is None else chain(model.parameters(), supcon.parameters())
    optimizer = torch.optim.AdamW(optimized, lr=args.lr, weight_decay=args.weight_decay)
    scheduler = torch.optim.lr_scheduler.CosineAnnealingLR(optimizer, T_max=args.epochs, eta_min=MIN_LR)
    output = args.output_dir.resolve()
    output.mkdir(parents=True, exist_ok=True)
    artifacts = ("history.csv", "validation_sessions.csv", "best.pt", "classification_report.json", "confusion_matrix.png",
                 "model.onnx", "onnx_verification.json", "run.json")
    if any((output / name).exists() for name in artifacts):
        raise ValueError(f"output directory already contains a training run: {output}")

    run = {
        "manifest": str(manifest.path), "manifest_sha256": manifest.sha256, "device": str(device),
        "classes": list(manifest.classes), "input_shape": list(model.config.input_shape),
        "parameters": parameters, "estimated_macs": macs,
        "session_counts": {name: len(files) for name, files in manifest.splits.items()},
        "windows": {"train": len(train_data), "val": len(val_data)},
        "train_class_counts": dict(zip(manifest.classes, train_data.class_counts)),
        "class_weights": dict(zip(manifest.classes, weights.tolist())),
        "depth_mode": manifest.depth_mode, "relative_depth": manifest.relative_depth,
        "augmentation": asdict(augment),
        "stability": {"scheduler": "CosineAnnealingLR", "min_lr": MIN_LR, "weight_decay": args.weight_decay, "dropout": args.dropout,
                      "label_smoothing": LABEL_SMOOTHING, "batch_norm_momentum": BN_MOMENTUM},
        "hyperparameters": {key: value for key, value in vars(args).items() if not isinstance(value, Path)},
    }
    run.update(motion_stride=args.motion_stride, ema_decay=args.ema_decay)
    if stitched_input is not None:
        run["stitched_input"] = stitched_input
    if args.teacher_motion_delta:
        run["motion_teacher"] = True
    if teacher is not None:
        run["distillation"] = {"teacher_checkpoint": str(args.teacher_checkpoint.resolve()),
                               "alpha": args.kd_alpha, "temperature": args.kd_temp}
    if balanced_batches:
        run["subject_balanced_batches"] = True
    if supcon is not None:
        run["supcon"] = {"weight": args.supcon_weight, "temperature": args.supcon_temp,
                         "projection_parameters": sum(p.numel() for p in supcon.parameters())}
    (output / "run.json").write_text(json.dumps(run, indent=2) + "\n", encoding="utf-8")
    print(f"Device {device} · input {model.config.input_shape} · {parameters:,} parameters · {macs:,} MACs/window",
          flush=True)
    print(f"Train {len(train_data)} windows / {len(manifest.splits['train'])} sessions · "
          f"val {len(val_data)} windows / {len(manifest.splits['val'])} sessions", flush=True)

    best = -1.0
    names = manifest.classes
    with ((output / "history.csv").open("x", newline="", encoding="utf-8") as log,
          (output / "validation_sessions.csv").open("x", newline="", encoding="utf-8") as session_log):
        keys = ("loss", "accuracy", "macro_f1")
        auxiliary_keys = ["ce_loss"] if use_supcon or teacher is not None else []
        if use_supcon:
            auxiliary_keys.append("supcon_loss")
        if teacher is not None:
            auxiliary_keys.append("kd_loss")
        writer = csv.DictWriter(log, fieldnames=[
            "epoch", "learning_rate", *[f"{s}_{k}" for s in ("train", "val") for k in keys],
            "val_smoothed_accuracy", "val_session_accuracy", *[f"train_{key}" for key in auxiliary_keys],
        ])
        writer.writeheader()
        session_writer = csv.DictWriter(session_log, fieldnames=[
            "epoch", "session", "actual", "windows", "accuracy", "smoothed_accuracy", "majority_prediction",
        ])
        session_writer.writeheader()
        for epoch in range(1, args.epochs + 1):
            tr, _ = run_epoch(model, loaders["train"], criterion, names, device, optimizer,
                              supcon=supcon, supcon_weight=args.supcon_weight,
                              teacher=teacher, kd_alpha=args.kd_alpha, kd_temp=args.kd_temp, ema=ema)
            val, matrix = run_epoch(validation_model, loaders["val"], criterion, names, device, sessions=val_data.files)
            lr = scheduler.get_last_lr()[0]
            scheduler.step()
            writer.writerow({"epoch": epoch, "learning_rate": lr,
                             "val_smoothed_accuracy": val["smoothed_accuracy"],
                             "val_session_accuracy": val["session_accuracy"],
                             **{f"train_{key}": tr[key] for key in auxiliary_keys},
                             **{f"{split}_{key}": result[key] for split, result in (("train", tr), ("val", val))
                                for key in keys}})
            log.flush()
            session_writer.writerows({"epoch": epoch, **take} for take in val["per_session"])
            session_log.flush()
            loss_names = {"ce_loss": "CE", "supcon_loss": "SupCon", "kd_loss": "KD"}
            components = ", ".join(f"{loss_names[key]} {tr[key]:.4f}" for key in auxiliary_keys)
            if components:
                components = f" ({components})"
            print(f"Epoch {epoch:02d}/{args.epochs:02d} | "
                  f"lr {lr:.3g} | "
                  f"train loss {tr['loss']:.4f}{components} acc {tr['accuracy']:.2%} macro-F1 {tr['macro_f1']:.4f} | "
                  f"val loss {val['loss']:.4f} acc {val['accuracy']:.2%} macro-F1 {val['macro_f1']:.4f} | "
                  f"3-window {val['smoothed_accuracy']:.2%} session vote {val['session_accuracy']:.2%}",
                  flush=True)
            if val["macro_f1"] > best:
                best = val["macro_f1"]
                best_epoch, best_metrics, best_matrix = epoch, val, matrix.copy()
                temp = output / "best.pt.tmp"
                torch.save({"model_state": validation_model.state_dict(), "model_config": asdict(model.config),
                            "motion_stride": args.motion_stride, "stitched_input": stitched_input,
                            "ema_decay": args.ema_decay,
                            "classes": list(names), "class_weights": weights.tolist(), "epoch": epoch,
                            "dropout": args.dropout, "depth_mode": manifest.depth_mode,
                            "relative_depth": manifest.relative_depth,
                            "label_smoothing": LABEL_SMOOTHING,
                            "manifest_sha256": manifest.sha256, "val_metrics": val}, temp)
                temp.replace(output / "best.pt")

    save_validation(output, best_metrics, best_matrix, names, epoch=best_epoch, manifest_sha256=manifest.sha256)
    if not args.teacher_motion_delta:
        model, _ = load_checkpoint(output / "best.pt")
        sample_indices = np.linspace(0, len(val_data) - 1, min(3, len(val_data)), dtype=int)
        samples = torch.stack([val_data[int(index)][0] for index in sample_indices])
        save_export(model, output / "model.onnx", samples, stitched_input=stitched_input)
    print(f"Best epoch {best_epoch} · accuracy {best_metrics['accuracy']:.2%} · macro-F1 {best:.4f}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    parser.add_argument("--output-dir", type=Path, default=DEFAULT_REPORT_DIR)
    parser.add_argument("--epochs", type=int, default=20)
    parser.add_argument("--batch-size", type=int, default=32)
    parser.add_argument("--num-workers", type=int, default=2)
    parser.add_argument("--cpu-threads", type=int, default=4)
    parser.add_argument("--lr", type=float, default=1e-3)
    parser.add_argument("--seed", type=int, default=42)
    parser.add_argument("--device", choices=("auto", "cpu", "cuda"), default="auto")
    parser.add_argument("--dropout", type=float, default=0.0, help="Dropout probability before the classifier.")
    parser.add_argument("--weight-decay", type=float, default=WEIGHT_DECAY, help="AdamW weight decay.")
    parser.add_argument("--depth-mode", choices=DEPTH_MODES, default="absolute",
                        help="Depth encoding of the manifest's stored windows.")
    parser.add_argument("--depth-offset-mm", type=float, default=100.0, help="Maximum shared depth offset in mm.")
    parser.add_argument("--spatial-shift-px", type=int, default=2, help="Maximum shared translation in pixels.")
    parser.add_argument("--scale-jitter", type=float, default=0.0, help="Maximum fractional scale change.")
    parser.add_argument("--pixel-dropout", type=float, default=0.0, help="Probability of dropping a pixel for the window.")
    parser.add_argument("--region-dropout-prob", type=float, default=0.0, help="Probability of a short patch dropout.")
    parser.add_argument("--supcon-weight", type=float, default=0.0, help="Weight of the cross-subject SupCon loss.")
    parser.add_argument("--supcon-temp", type=float, default=.07, help="Temperature for SupCon similarities.")
    parser.add_argument("--subject-balanced-batches", action="store_true",
                        help="Balance exercise and subject sampling. Enabled automatically with SupCon.")
    teacher_options = parser.add_mutually_exclusive_group()
    teacher_options.add_argument("--teacher-motion-delta", action="store_true",
                                 help="Train a six-channel motion teacher and save its checkpoint.")
    teacher_options.add_argument("--teacher-checkpoint", type=Path,
                                 help="Distill a six-channel motion teacher into the four-channel student.")
    parser.add_argument("--kd-alpha", type=float, default=.5, help="Weight of the teacher distillation loss.")
    parser.add_argument("--kd-temp", type=float, default=2.0, help="Temperature for teacher and student softmax.")
    parser.add_argument("--motion-stride", type=int, default=0, help="Depth delta stride for stitched_mask.")
    parser.add_argument("--ema-decay", type=float, default=0., help="EMA decay for evaluation and exported weights.")
    args = parser.parse_args()
    if (min(args.epochs, args.batch_size, args.cpu_threads) < 1 or args.num_workers < 0
            or not np.isfinite(args.lr) or args.lr < MIN_LR or not 0 <= args.seed < 2**32):
        parser.error(f"invalid batch size, epoch count, thread/worker count, seed, or --lr below {MIN_LR:g}")
    if not 0 <= args.dropout <= 1:
        parser.error("--dropout must be in [0, 1]")
    if not np.isfinite(args.weight_decay) or args.weight_decay < 0:
        parser.error("--weight-decay must be finite and nonnegative")
    if not np.isfinite(args.supcon_weight) or args.supcon_weight < 0:
        parser.error("--supcon-weight must be finite and nonnegative")
    if not np.isfinite(args.supcon_temp) or args.supcon_temp <= 0:
        parser.error("--supcon-temp must be finite and positive")
    if not 0 <= args.kd_alpha <= 1:
        parser.error("--kd-alpha must be in [0, 1]")
    if not np.isfinite(args.kd_temp) or args.kd_temp <= 0:
        parser.error("--kd-temp must be finite and positive")
    if args.motion_stride < 0:
        parser.error("--motion-stride must be nonnegative")
    if not 0 <= args.ema_decay < 1:
        parser.error("--ema-decay must be in [0, 1)")
    try:
        train(args)
    except (OSError, ValueError) as exc:
        parser.exit(1, f"{exc}\n")


if __name__ == "__main__":
    main()
