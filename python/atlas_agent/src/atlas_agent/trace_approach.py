"""Measure where a seed trial approaches an ordered parent path."""

import itertools
from dataclasses import dataclass

import numpy as np
from numpy.typing import ArrayLike


@dataclass(frozen=True)
class TraceApproach:
    """One row per candidate sample, in input order.

    Positions are absolute XYZ voxels. Arclengths from each path's first
    point, distances and parent radii use the units of spacing_xyz.
    seed_index locates the seed projection on the candidate.
    """

    candidate_xyz: np.ndarray
    candidate_arc: np.ndarray
    parent_xyz: np.ndarray
    parent_arc: np.ndarray
    parent_radius: np.ndarray
    distance: np.ndarray
    seed_index: int

    @property
    def first_contact(self) -> int | None:
        """First sample within the local parent radius, walking from the seed.

        Search both directions by candidate arclength. Exact ties favor the
        earlier sample in input order. No contact returns None, even when
        the gap is small.
        """
        # Interpolation in physical units can move a boundary sample by a
        # few ulps. Keep the allowance local to the radius, even for tiny voxels.
        limit = self.parent_radius * (1 + 8 * np.finfo(float).eps)
        hits = np.flatnonzero(self.distance <= limit)
        if not hits.size:
            return None
        travel = self.candidate_arc[hits] - self.candidate_arc[self.seed_index]
        return int(hits[np.abs(travel).argmin()])


def _real(values):
    array = np.asarray(values)
    if array.dtype.kind not in "iuf":
        raise ValueError("Expected real numeric coordinates and radii")
    return array.astype(float, copy=False)


def _arc(path, spacing):
    lengths = np.hypot.reduce(np.diff(path, axis=0) * spacing, axis=1)
    arc = np.r_[0.0, lengths.cumsum()]
    if not np.isfinite(arc).all() or (np.diff(arc) <= 0).any():
        raise ValueError("Every edge must advance in physical arclength")
    return arc


def _project(points, path, arc, spacing):
    # Visit one segment at a time to avoid a samples-by-segments matrix.
    best = np.full(len(points), np.inf)
    positions = np.zeros(len(points))
    for i, (a, b) in enumerate(itertools.pairwise(path)):
        edge = (b - a) * spacing
        delta = (points - a) * spacing
        # Scale both vectors alike. A point equal to the far endpoint
        # projects to exactly t=1 even on an oblique segment.
        scale = np.max(np.abs(edge))
        unit = edge / scale
        t = np.clip(((delta / scale) * unit).sum(axis=1) / (unit * unit).sum(), 0, 1)
        distance = np.hypot.reduce(delta - t[:, None] * edge, axis=1)
        closer = distance < best
        positions[closer] = arc[i] + t[closer] * (arc[i + 1] - arc[i])
        best[closer] = distance[closer]
    return positions, best


def _interpolate(path, arc, positions):
    return np.column_stack([np.interp(positions, arc, col) for col in path.T])


def sample_trace_approach(
    candidate_xyz: ArrayLike,
    parent_xyzr: ArrayLike,
    seed_xyz: ArrayLike,
    *,
    spacing_xyz: ArrayLike,
    step: float,
) -> TraceApproach:
    """Compare a trial with a possible parent without editing either path.

    Supply ordered paths and the original seed in absolute XYZ voxels. Split
    the candidate at the seed projection and sample every edge at most step
    physical units apart, retaining all vertices. Project each sample onto
    the closest point of the parent centerline, interpolating its radius
    there. Use the first segment on exact projection ties.

    This is a sampled centerline comparison. It can miss a brief contact
    between samples. On a tapered edge, a different center can have a larger
    radius and contain the sample. Check the image and competing branches
    before interpreting a contact as a fork.
    """
    candidate = _real(candidate_xyz)
    parent = _real(parent_xyzr)
    seed = _real(seed_xyz)
    spacing = _real(spacing_xyz)
    for name, path, width in (
        ("candidate_xyz", candidate, 3),
        ("parent_xyzr", parent, 4),
    ):
        if (
            path.ndim != 2
            or path.shape[1] != width
            or len(path) < 2
            or not np.isfinite(path).all()
        ):
            raise ValueError(f"{name} needs at least two finite rows of width {width}")
    if (parent[:, 3] <= 0).any():
        raise ValueError("Parent radii must be positive")
    if seed.shape != (3,) or not np.isfinite(seed).all():
        raise ValueError("seed_xyz must contain three finite values")
    if spacing.shape != (3,) or not np.isfinite(spacing).all() or (spacing <= 0).any():
        raise ValueError("spacing_xyz must contain three finite positive values")
    value = np.asarray(step)
    if (
        value.ndim
        or value.dtype.kind not in "iuf"
        or not np.isfinite(value)
        or value <= 0
    ):
        raise ValueError("step must be finite and positive")

    arc = _arc(candidate, spacing)
    parent_arc = _arc(parent[:, :3], spacing)
    seed_arc, _ = _project(seed[None, :], candidate, arc, spacing)
    knots = np.unique(np.r_[arc, seed_arc])
    # Avoid adding a whole interval for a rounded integer step count.
    steps = np.diff(knots) / float(step)
    counts = np.maximum(1, np.ceil(steps * (1 - 8 * np.finfo(float).eps)))
    if counts.sum() >= np.iinfo(np.intp).max:
        raise ValueError("step is too small for the path length")
    samples = [
        np.linspace(lo, hi, int(n), endpoint=False)
        for (lo, hi), n in zip(itertools.pairwise(knots), counts)
    ]
    sample_arc = np.concatenate([*samples, knots[-1:]])
    points = _interpolate(candidate, arc, sample_arc)
    positions, gaps = _project(points, parent[:, :3], parent_arc, spacing)
    feet = _interpolate(parent, parent_arc, positions)
    return TraceApproach(
        points,
        sample_arc,
        feet[:, :3],
        positions,
        feet[:, 3],
        gaps,
        int(np.searchsorted(sample_arc, seed_arc[0])),
    )
