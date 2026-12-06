"""Compute window and session metrics and save the validation report."""

import argparse
import json
from pathlib import Path

import numpy as np
import torch
from torch import nn
from torch.utils.data import DataLoader, SequentialSampler

from preprocessing.motion import TEACHER_CHANNEL_COUNT

from .data import CHANNELS, DEFAULT_MANIFEST, WindowManifest
from .losses import distillation_loss
from .model import load_checkpoint

FOCUS_GROUPS = (
    frozenset(("forward_lunge", "static_lunge_hold")),
    frozenset(("front_raise", "lateral_raise", "y_raise")),
)
SMOOTHING_WINDOWS = 3


def classification_metrics(confusion, names):
    """Calculate class metrics from a matrix indexed by [actual, predicted]."""
    true = np.diag(confusion)
    support = confusion.sum(axis=1)
    predicted = confusion.sum(axis=0)

    def divide(numerator, denominator):
        return np.divide(numerator, denominator, out=np.zeros(len(names), dtype=float), where=denominator != 0)

    precision = divide(true, predicted)
    recall = divide(true, support)
    f1 = divide(2 * true, support + predicted)
    per_class = {
        name: {"precision": float(precision[i]), "recall": float(recall[i]), "f1": float(f1[i]),
               "support": int(support[i])}
        for i, name in enumerate(names)
    }
    errors = [{"actual": actual, "predicted": guess, "count": int(confusion[i, j])}
              for i, actual in enumerate(names) for j, guess in enumerate(names)
              if i != j and confusion[i, j]]
    errors.sort(key=lambda error: (-error["count"], error["actual"], error["predicted"]))
    focus = [{"actual": actual, "predicted": guess, "count": int(confusion[i, j])}
             for i, actual in enumerate(names) for j, guess in enumerate(names)
             if i != j and any({actual, guess} <= group for group in FOCUS_GROUPS)]
    return {"accuracy": float(true.sum() / support.sum()) if support.sum() else 0.0,
            "macro_f1": float(f1.mean()), "windows": int(support.sum()), "per_class": per_class,
            "top_confusions": errors[:10], "focus_confusions": focus}


def session_metrics(probabilities, sessions, names):
    """Score causal probability smoothing and raw-window majority votes within each take."""
    count = sum(take.windows for take in sessions)
    if not count or probabilities.shape != (count, len(names)):
        raise ValueError("expected one probability vector per window in manifest order")
    per_session = []
    start = smooth_correct = majority_correct = 0
    for take in sessions:
        scores = probabilities[start:start + take.windows]
        start += take.windows
        predicted = scores.argmax(axis=1)
        prefix = np.vstack((np.zeros((1, len(names))), np.cumsum(scores, axis=0, dtype=np.float64)))
        end = np.arange(1, take.windows + 1)
        begin = np.maximum(0, end - SMOOTHING_WINDOWS)
        smoothed = ((prefix[end] - prefix[begin]) / (end - begin)[:, None]).argmax(axis=1)
        correct_smoothed = int(np.count_nonzero(smoothed == take.label))
        smooth_correct += correct_smoothed

        votes = np.bincount(predicted, minlength=len(names))
        # Use mean confidence among tied classes, then the lower class index.
        majority = int(np.where(votes == votes.max(), scores.mean(axis=0), -np.inf).argmax())
        majority_correct += int(majority == take.label)
        per_session.append({
            "session": take.session, "actual": names[take.label], "windows": take.windows,
            "accuracy": float(np.mean(predicted == take.label)),
            "smoothed_accuracy": correct_smoothed / take.windows,
            "majority_prediction": names[majority],
        })
    return {"smoothing_windows": SMOOTHING_WINDOWS, "smoothed_accuracy": smooth_correct / count,
            "session_accuracy": majority_correct / len(sessions), "sessions": len(sessions),
            "per_session": per_session}


def run_epoch(model, batches, criterion, names, device, optimizer=None, *, sessions=None,
              supcon=None, supcon_weight=0.0, teacher=None, kd_alpha=.5, kd_temp=2.0, ema=None):
    training = optimizer is not None
    if supcon is not None and not training:
        raise ValueError("SupCon is only used during training")
    if teacher is not None:
        if not training:
            raise ValueError("teacher distillation is only used during training")
        teacher.eval()
    if sessions is not None and (training or not isinstance(batches.sampler, SequentialSampler) or batches.drop_last):
        raise ValueError("session metrics require an ordered validation loader with all windows")
    model.train(training)
    count = len(names)
    matrix = torch.zeros((count, count), dtype=torch.long)
    loss_total = 0.0
    weight_total = 0.0
    supcon_total = 0.0
    kd_total = 0.0
    auxiliary_windows = 0
    probabilities = []
    with torch.set_grad_enabled(training):
        for windows, targets, *identities in batches:
            windows = windows.to(device, non_blocking=True)
            targets = targets.to(device, non_blocking=True)
            if training:
                optimizer.zero_grad(set_to_none=True)
            motion_windows = windows if teacher is not None else None
            if teacher is not None:
                windows = motion_windows[:, :, :len(CHANNELS)].contiguous()
            if supcon is None:
                logits = model(windows)
            else:
                features = model.pooled_features(windows)
                logits = model.classify_features(features)
                subjects, takes = (ids.to(device, non_blocking=True) for ids in identities)
                contrastive = supcon(features, targets, subjects, takes)
                supcon_total += float(contrastive.detach()) * len(targets)
            ce = criterion(logits, targets)
            loss = ce
            if teacher is not None:
                with torch.no_grad():
                    soft_logits = teacher(motion_windows)
                kd = distillation_loss(logits, soft_logits, kd_temp)
                loss = (1 - kd_alpha) * ce + kd_alpha * kd
                kd_total += float(kd.detach()) * len(targets)
            if supcon is not None:
                loss = loss + supcon_weight * contrastive
            if supcon is not None or teacher is not None:
                auxiliary_windows += len(targets)
            if training:
                loss.backward()
                optimizer.step()
                if ema is not None:
                    ema.update(model)
            # CrossEntropyLoss's weighted mean divides by the sum of target weights.
            batch_weight = float(criterion.weight[targets].sum())
            loss_total += float(ce.detach()) * batch_weight
            weight_total += batch_weight
            pair_ids = targets * count + logits.detach().argmax(1)
            matrix += torch.bincount(pair_ids.cpu(), minlength=count * count).reshape(count, count)
            if sessions is not None:
                probabilities.append(logits.detach().softmax(1).cpu())
    confusion = matrix.numpy()
    metrics = classification_metrics(confusion, names)
    metrics["loss"] = loss_total / weight_total
    if supcon is not None or teacher is not None:
        metrics["ce_loss"] = metrics["loss"]
    if teacher is not None:
        metrics["kd_loss"] = kd_total / auxiliary_windows
        metrics["loss"] = (1 - kd_alpha) * metrics["ce_loss"] + kd_alpha * metrics["kd_loss"]
    if supcon is not None:
        metrics["supcon_loss"] = supcon_total / auxiliary_windows
        metrics["loss"] += supcon_weight * metrics["supcon_loss"]
    if sessions is not None:
        metrics.update(session_metrics(torch.cat(probabilities).numpy(), sessions, names))
    return metrics, confusion


def save_validation(output, metrics, confusion, names, *, epoch, manifest_sha256):
    """Save metrics and a row-normalized matrix annotated with raw counts."""
    from matplotlib.figure import Figure
    from matplotlib.patches import Patch, Rectangle

    output = Path(output)
    output.mkdir(parents=True, exist_ok=True)
    report = {**metrics, "epoch": epoch, "manifest_sha256": manifest_sha256,
              "class_order": list(names), "confusion_matrix": confusion.tolist()}
    (output / "classification_report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")

    totals = confusion.sum(axis=1, keepdims=True)
    fractions = np.divide(confusion, totals, out=np.zeros_like(confusion, dtype=float), where=totals != 0)
    fig = Figure(figsize=(10, 8), layout="constrained")
    ax = fig.subplots()
    color = ax.imshow(fractions, cmap="Blues", vmin=0, vmax=1)
    fig.colorbar(color, ax=ax, label="Fraction of actual class")
    ticks = range(len(names))
    ax.set_xticks(ticks, names, rotation=35, ha="right")
    ax.set_yticks(ticks, names)
    ax.set_xlabel("Predicted class")
    ax.set_ylabel("Actual class")
    focus = {(pair["actual"], pair["predicted"]) for pair in metrics["focus_confusions"]}
    ax.set_title(f"Validation confusion matrix · epoch {epoch}\n"
                 f"Accuracy {metrics['accuracy']:.2%} · macro-F1 {metrics['macro_f1']:.4f}",
                 pad=28 if focus else 8)
    for i, actual in enumerate(names):
        for j, guess in enumerate(names):
            ax.text(j, i, str(confusion[i, j]), ha="center", va="center",
                    color="white" if fractions[i, j] > .55 else "#142334", fontsize=9)
            if (actual, guess) in focus:
                ax.add_patch(Rectangle((j - .48, i - .48), .96, .96, fill=False,
                                       edgecolor="#be541a", linewidth=1.25))
    if focus:
        ax.legend(handles=[Patch(facecolor="none", edgecolor="#be541a",
                                 label="Lunge and raise comparisons")],
                  loc="lower left", bbox_to_anchor=(0, 1.005), frameon=False)
    fig.savefig(output / "confusion_matrix.png", dpi=150)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--checkpoint", type=Path, required=True)
    parser.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--batch-size", type=int, default=32)
    parser.add_argument("--cpu-threads", type=int, default=4)
    args = parser.parse_args()
    if min(args.batch_size, args.cpu_threads) < 1:
        parser.error("batch size and CPU threads must be positive")
    torch.set_num_threads(args.cpu_threads)
    model, checkpoint = load_checkpoint(args.checkpoint)
    manifest = WindowManifest.load(args.manifest)
    motion_channels = model.config.channels == TEACHER_CHANNEL_COUNT
    motion_stride = checkpoint.get("motion_stride", 0)
    try:
        if manifest.stitched_input is not None:
            spec = manifest.stitched_input.match(checkpoint.get("stitched_input"))
            if spec.motion_stride != motion_stride:
                raise ValueError("checkpoint motion stride differs from its stitched input contract")
        elif checkpoint.get("stitched_input") is not None:
            raise ValueError("a stitched checkpoint requires a stitched_mask manifest")
        expected = manifest.teacher_model_config if motion_channels else manifest.config_for_motion(motion_stride)
    except ValueError as exc:
        parser.error(str(exc))
    if model.config != expected or tuple(checkpoint["classes"]) != manifest.classes:
        parser.error("checkpoint class order or input shape differs from the manifest")
    if (checkpoint.get("depth_mode", "absolute") != manifest.depth_mode
            or checkpoint.get("relative_depth") != manifest.relative_depth):
        parser.error("checkpoint depth normalization or background reference differs from the manifest")
    criterion = nn.CrossEntropyLoss(weight=torch.tensor(checkpoint["class_weights"]),
                                    label_smoothing=checkpoint.get("label_smoothing", 0.0))
    val_data = manifest.dataset("val", motion_channels=motion_channels, motion_stride=motion_stride)
    batches = DataLoader(val_data, batch_size=args.batch_size)
    metrics, confusion = run_epoch(model, batches, criterion, manifest.classes, torch.device("cpu"),
                                   sessions=val_data.files)
    save_validation(args.output_dir, metrics, confusion, manifest.classes, epoch=checkpoint["epoch"],
                    manifest_sha256=manifest.sha256)
    print(f"Validation accuracy {metrics['accuracy']:.2%}, macro-F1 {metrics['macro_f1']:.4f} · "
          f"3-window smoothed {metrics['smoothed_accuracy']:.2%} · "
          f"session majority {metrics['session_accuracy']:.2%} ({metrics['sessions']} takes)")


if __name__ == "__main__":
    main()
