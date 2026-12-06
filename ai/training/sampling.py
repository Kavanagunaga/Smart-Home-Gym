"""Build training batches balanced across exercise classes and subjects."""

from collections import defaultdict
from itertools import cycle, islice
import random

from torch.utils.data import Sampler


class SubjectBalancedBatchSampler(Sampler[list[int]]):
    """Target four classes and four subjects per class, filling the requested batch size."""

    def __init__(self, files, batch_size=32, *, minimum_gap=4, seed=42):
        if batch_size < 1 or minimum_gap < 1:
            raise ValueError("batch size and minimum window gap must be positive")
        self.batch_size = batch_size
        self.minimum_gap = minimum_gap
        self.seed = seed
        self.epoch = 0
        self.groups = defaultdict(lambda: defaultdict(list))
        self.windows = 0
        for file in files:
            self.groups[file.label][file.person].append(range(self.windows, self.windows + file.windows))
            self.windows += file.windows
        if not self.windows:
            raise ValueError("subject-balanced batches require training windows")

    def __len__(self):
        return (self.windows + self.batch_size - 1) // self.batch_size

    def __iter__(self):
        rng = random.Random(self.seed + self.epoch)
        self.epoch += 1
        labels = sorted(self.groups)
        rng.shuffle(labels)
        classes_per_batch = min(4, len(labels), self.batch_size)
        class_quota, extra = divmod(self.batch_size, classes_per_batch)
        rotation = cycle(labels)
        for _ in range(len(self)):
            batch = []
            for index, label in enumerate(islice(rotation, classes_per_batch)):
                batch.extend(self._sample_class(self.groups[label], class_quota + (index < extra), rng))
            rng.shuffle(batch)
            yield batch

    def _sample_class(self, subjects, quota, rng):
        people = sorted(subjects)
        rng.shuffle(people)
        count = min(4, len(people), quota)
        per_person, extra = divmod(quota, count)
        capacities = [sum(map(len, subjects[person])) for person in people]
        allocation = [min(capacity, per_person + (i < extra)) if i < count else 0
                      for i, capacity in enumerate(capacities)]
        remaining = quota - sum(allocation)
        # Reassign unused slots before repeating any window from this class.
        for i, capacity in enumerate(capacities):
            if not remaining:
                break
            extra = min(remaining, capacity - allocation[i])
            allocation[i] += extra
            remaining -= extra
        windows = [index for person, size in zip(people, allocation) if size
                   for index in self._sample_subject(subjects[person], size, rng)]
        return windows + rng.choices(windows, k=remaining)

    def _sample_subject(self, takes, count, rng):
        # Sample once per take before returning to a take for its next window.
        order = rng.sample(takes, len(takes))
        selected = {take: [] for take in order}
        windows = []
        while len(windows) < count:
            for take in order:
                chosen = selected[take]
                if len(chosen) == len(take):
                    continue
                if chosen:
                    distances = {i: min(abs(i - prior) for prior in chosen) for i in take if i not in chosen}
                    gap = min(self.minimum_gap, max(distances.values()))
                    index = rng.choice([i for i, distance in distances.items() if distance >= gap])
                elif count > len(order) and len(take) > self.minimum_gap:
                    # Leave room for a later non-overlapping draw when one is possible.
                    index = rng.choice([i for i in take if max(i - take.start, take.stop - 1 - i) >= self.minimum_gap])
                else:
                    index = rng.choice(take)
                chosen.append(index)
                windows.append(index)
                if len(windows) == count:
                    break
        return windows
