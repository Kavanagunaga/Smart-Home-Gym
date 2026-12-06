"""Training-only supervised contrastive and teacher distillation losses."""

import torch
from torch import nn
from torch.nn import functional as F


def distillation_loss(student_logits, teacher_logits, temperature):
    """Compute temperature-scaled KL(teacher || student) per window."""
    student = F.log_softmax(student_logits / temperature, dim=1)
    teacher = F.softmax(teacher_logits.detach() / temperature, dim=1)
    return temperature**2 * F.kl_div(student, teacher, reduction="batchmean")


def cross_subject_positives(labels, subjects, sessions):
    """Prefer same-class cross-subject pairs and fall back to distinct takes."""
    same_class = labels[:, None] == labels
    other_session = sessions[:, None] != sessions
    eligible = same_class & other_session
    cross_subject = eligible & (subjects[:, None] != subjects)
    return torch.where(cross_subject.any(dim=1, keepdim=True), cross_subject, eligible)


def cross_subject_supcon(projection, labels, subjects, sessions, *, temperature=.07):
    """Average log probabilities over positives and anchors with a positive."""
    if len(projection) < 2:
        return projection.sum() * 0
    z = F.normalize(projection.float(), dim=1)
    logits = (z @ z.T) / temperature
    diagonal = torch.eye(len(z), device=z.device, dtype=torch.bool)
    log_prob = F.log_softmax(logits.masked_fill(diagonal, -torch.inf), dim=1)
    positives = cross_subject_positives(labels, subjects, sessions)
    counts = positives.sum(dim=1)
    summed = log_prob.masked_fill(~positives, 0).sum(dim=1)
    return -(summed / counts.clamp_min(1)).sum() / counts.count_nonzero().clamp_min(1)


class SupConLoss(nn.Module):
    """Project pooled features in a module kept separate from the deployed CNN."""

    def __init__(self, feature_dim, temperature):
        super().__init__()
        self.temperature = temperature
        self.projection = nn.Sequential(nn.Linear(feature_dim, 128), nn.ReLU(), nn.Linear(128, 64))

    def forward(self, features, labels, subjects, sessions):
        return cross_subject_supcon(self.projection(features), labels, subjects, sessions,
                                    temperature=self.temperature)
