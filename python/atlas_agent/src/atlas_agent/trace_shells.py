"""Inspect possible directions of neurite growth around a point in a volume."""

import math
from dataclasses import dataclass

import numpy as np
from numpy.typing import ArrayLike
from scipy.spatial import cKDTree

from .trace_peaks import _peak_spills
from .trace_sections import _path_inputs, _trilinear


@dataclass(frozen=True)
class ShellPeak:
    """One maximum on the sampled shell, in absolute XYZ voxel coordinates."""

    xyz: tuple[float, float, float]
    intensity: float
    spill_level: float
    plateau_size: int

    @property
    def prominence(self) -> float:
        return self.intensity - self.spill_level


@dataclass(frozen=True)
class ShellPeaks:
    """Peaks and coverage counts in vertices, not units of surface area."""

    peaks: tuple[ShellPeak, ...]
    observed: int
    total: int


def _lattice(n):
    # One integer vertex per point with |x| + |y| + |z| = n. Include
    # the equator once so peaks can straddle face and hemisphere boundaries.
    grid = np.arange(-n, n + 1)
    x, y = np.meshgrid(grid, grid)
    z = n - np.abs(x) - np.abs(y)
    north = np.column_stack([a[z >= 0] for a in (x, y, z)])
    return np.vstack((north, north[north[:, 2] > 0] * [1, 1, -1]))


def find_shell_peaks(
    volume_zyx: ArrayLike,
    center_xyz: ArrayLike,
    *,
    origin_xyz: ArrayLike,
    spacing_xyz: ArrayLike,
    radius: float,
    max_step: float,
) -> ShellPeaks:
    """Find candidate seeds around a point, without assuming a forward axis.

    Center and block origin are absolute XYZ voxel positions. Radius and the
    maximum chord between neighbors use the same physical units as spacing.
    The projected octahedron has 4*n**2 + 2 vertices for n subdivisions.
    Peaks use the same spill rule as section peaks. Missing samples count
    as escapes. On a fully observed sphere a unique highest peak spills at
    the global minimum. A constant sphere yields no peaks.

    Return all positive prominences in descending order. The first lattice
    vertex represents a flat top and breaks ties. Check the signal back to
    the center before interpreting a maximum as a branch of the same tree.
    """
    volume, centers, origin = _path_inputs(volume_zyx, [center_xyz], origin_xyz)
    spacing = np.asarray(spacing_xyz, dtype=float)
    if spacing.shape != (3,) or not np.isfinite(spacing).all() or np.any(spacing <= 0):
        raise ValueError("spacing_xyz must contain three finite positive values")
    for name, value in (("radius", radius), ("max_step", max_step)):
        v = np.asarray(value)
        if v.ndim or v.dtype.kind not in "iuf" or not np.isfinite(v) or v <= 0:
            raise ValueError(f"{name} must be finite and positive")

    # Adjacent lattice points are sqrt(2) apart and have norm >= n/sqrt(3).
    # Normalization therefore bounds each unit chord by sqrt(6)/n.
    n = max(1, math.ceil(math.sqrt(6) * (float(radius) / float(max_step))))
    lattice = _lattice(n)
    directions = lattice / np.linalg.norm(lattice, axis=1)[:, None]
    xyz = centers[0] + directions * (float(radius) / spacing)
    values = _trilinear(volume, xyz - origin)
    observed = np.flatnonzero(np.isfinite(values))

    # Before normalization the next distance after sqrt(2) is 2.
    # Including a vertex itself leaves its component unchanged.
    neighbors = cKDTree(lattice).query_ball_point(lattice, 1.5)
    peaks = tuple(
        ShellPeak(tuple(xyz[i].tolist()), float(values[i]), level, size)
        for i, level, size in _peak_spills(values, observed, neighbors.__getitem__)
    )
    return ShellPeaks(peaks, len(observed), len(values))
