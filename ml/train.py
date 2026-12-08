"""Feature preprocessing, the small MLP and its training loop.

Model: 40 features -> 64 -> 32 -> n_classes, ReLU. Confidence is the largest softmax
probability.

Preprocessing applied to the raw features from `features.py`, and to be repeated
identically on the target:
    1. log1p on the three amplitude features (RMS, MAV, waveform length) per channel
    2. subtract the training mean and divide by the training standard deviation
"""

import numpy as np

from features import FEATURE_NAMES, N_FEATURES_PER_CHANNEL

HIDDEN = (64, 32)
EPOCHS = 20
# One person's data is about 4,000 windows, so a per-participant model needs more passes.
PER_USER_EPOCHS = 150
BATCH = 512
LEARNING_RATE = 1e-3
LOG_FEATURES = ("rms", "mav", "wl")

# The gesture set, as GRABMyo gesture numbers (1-based), in model class order.
# Class 5 is wrist extension; it took the slot the key grip (GRABMyo 1) had.
GESTURES = {
    "rest": 17,
    "hand open": 15,
    "hand close": 16,
    "pinch": 4,             # thumb and index finger opposition
    "point": 9,             # index finger extension
    "wrist extension": 11,
}

# Sets of the comparison run that the choice above was taken from. GRABMyo gesture numbers.
GESTURE_SETS = {
    "earlier six (lateral)": [17, 15, 16, 4, 9, 1],
    "lateral -> wrist extension": [17, 15, 16, 4, 9, 11],
    "lateral -> wrist flexion": [17, 15, 16, 4, 9, 12],
    "lateral -> supination": [17, 15, 16, 4, 9, 13],
    "five, no lateral": [17, 15, 16, 4, 9],
}


def log_columns(n_features: int) -> np.ndarray:
    cols = [i for i in range(n_features)
            if FEATURE_NAMES[i % N_FEATURES_PER_CHANNEL] in LOG_FEATURES]
    return np.array(cols)


def compress(x: np.ndarray) -> np.ndarray:
    """Step 1 of preprocessing."""
    x = x.astype(np.float64).copy()
    cols = log_columns(x.shape[1])
    x[:, cols] = np.log1p(x[:, cols])
    return x


def fit_normaliser(x_train: np.ndarray):
    c = compress(x_train)
    mean, std = c.mean(axis=0), c.std(axis=0)
    std[std == 0] = 1.0
    return mean, std


def preprocess(x: np.ndarray, mean: np.ndarray, std: np.ndarray) -> np.ndarray:
    return ((compress(x) - mean) / std).astype(np.float32)


def train_mlp(x_train, y_train, n_classes: int, seed: int = 0, epochs: int = EPOCHS):
    """Train for a fixed number of epochs. No checkpoint selection, so an evaluation
    set never influences the model. Returns (model, mean, std)."""
    import torch
    from torch import nn

    torch.manual_seed(seed)
    mean, std = fit_normaliser(x_train)
    x = torch.from_numpy(preprocess(x_train, mean, std))
    y = torch.from_numpy(y_train.astype(np.int64))
    model = nn.Sequential(
        nn.Linear(x.shape[1], HIDDEN[0]), nn.ReLU(),
        nn.Linear(HIDDEN[0], HIDDEN[1]), nn.ReLU(),
        nn.Linear(HIDDEN[1], n_classes),
    )
    opt = torch.optim.Adam(model.parameters(), lr=LEARNING_RATE)
    loss_fn = nn.CrossEntropyLoss()
    gen = torch.Generator().manual_seed(seed)
    for _ in range(epochs):
        order = torch.randperm(x.shape[0], generator=gen)
        for i in range(0, x.shape[0], BATCH):
            idx = order[i : i + BATCH]
            opt.zero_grad()
            loss_fn(model(x[idx]), y[idx]).backward()
            opt.step()
    model.eval()
    return model, mean, std


def predict(model, mean, std, x):
    """Returns (predicted class, confidence) per row."""
    import torch

    with torch.no_grad():
        p = torch.softmax(model(torch.from_numpy(preprocess(x, mean, std))), dim=1).numpy()
    return p.argmax(axis=1), p.max(axis=1)


def confusion(y_true, y_pred, n_classes: int) -> np.ndarray:
    m = np.zeros((n_classes, n_classes), dtype=np.int64)
    np.add.at(m, (y_true, y_pred), 1)
    return m


def summarise(y_true, y_pred, conf, groups, n_classes: int, conf_floor: float = 0.6) -> dict:
    """Accuracy figures for one evaluation. `groups` is the participant per row."""
    m = confusion(y_true, y_pred, n_classes)
    recall = m.diagonal() / np.maximum(m.sum(axis=1), 1)
    group_ids = np.unique(groups)
    per_group = np.array([(y_pred[groups == g] == y_true[groups == g]).mean()
                          for g in group_ids])
    keep = conf >= conf_floor
    return {
        "n_windows": int(len(y_true)),
        "accuracy": float((y_pred == y_true).mean()),
        "balanced_accuracy": float(recall.mean()),
        "recall_per_class": [float(r) for r in recall],
        "participant_accuracy": {
            "min": float(per_group.min()), "p25": float(np.percentile(per_group, 25)),
            "median": float(np.median(per_group)), "max": float(per_group.max()),
        },
        "participant_accuracy_each": {int(g): float(a) for g, a in zip(group_ids, per_group)},
        "confidence_floor": conf_floor,
        "share_above_floor": float(keep.mean()),
        "accuracy_above_floor": float((y_pred[keep] == y_true[keep]).mean()) if keep.any() else None,
        "wrong_and_above_floor": float(((y_pred != y_true) & keep).mean()),
        "confusion": m.tolist(),
    }
