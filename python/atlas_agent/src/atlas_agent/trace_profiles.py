"""Measure opposite edges on transverse intensity profiles of a fixed path."""

from dataclasses import dataclass

import numpy as np
from numpy.typing import ArrayLike

from .trace_sections import _path_tangents, _section_inputs, _trilinear


@dataclass(frozen=True)
class TraceProfiles:
    """Transverse profiles and signed sampling increments.

    values[point, diameter, sample] holds the interpolated signal. The middle
    sample lies on the path. step_xyz[point, diameter] gives the change in
    XYZ voxel coordinates per step toward increasing sample indices.
    """

    values: np.ndarray
    step_xyz: np.ndarray
    step: float

    def edge_distances(
        self, *, background: ArrayLike, fraction: float = 0.5
    ) -> np.ndarray:
        """Return distances [point, diameter, side] in physical units.

        Supply one background intensity or one per path point. On each
        side, walk outward from the center until the signal falls to the
        requested fraction of center contrast. Interpolate between the two
        samples bracketing this first crossing. Side 0 follows -step_xyz
        and side 1 follows +step_xyz. A nonpositive contrast, missing data
        before a crossing or no observed crossing yields NaN. A missing
        background at a point can be marked with NaN.
        """
        base = np.asarray(background)
        if (
            base.dtype.kind not in "iuf"
            or base.shape not in ((), (len(self.values),))
            or np.isinf(base).any()
        ):
            raise ValueError("background must be a scalar or one intensity per point")
        f = np.asarray(fraction)
        if f.ndim or f.dtype.kind not in "iuf" or not 0 < f < 1:
            raise ValueError("fraction must be strictly between zero and one")
        mid = self.values.shape[2] // 2
        center = self.values[:, 0, mid]
        level = (1 - float(f)) * base.astype(float) + float(f) * center

        def first_edge(ray):
            crossed = (ray <= level[:, None, None]) | ~np.isfinite(ray)
            index = crossed.argmax(axis=2)
            # Index zero also covers rows with no crossing.
            i, j = np.nonzero((index > 0) & (center > base)[:, None])
            k = index[i, j]
            high = ray[i, j, k - 1]
            low = ray[i, j, k]
            edges = np.full(index.shape, np.nan)
            ok = np.isfinite(low)
            t = (high[ok] - level[i[ok]]) / (high[ok] - low[ok])
            edges[i[ok], j[ok]] = (k[ok] - 1 + t) * self.step
            return edges

        return np.stack(
            (
                first_edge(self.values[:, :, mid::-1]),
                first_edge(self.values[:, :, mid:]),
            ),
            axis=-1,
        )


def sample_trace_profiles(
    volume_zyx: ArrayLike,
    points_xyz: ArrayLike,
    *,
    origin_xyz: ArrayLike,
    spacing_xyz: ArrayLike,
    half_width: int,
    step: float,
    diameters: int,
) -> TraceProfiles:
    """Sample evenly spaced diameters perpendicular to an ordered path.

    Use absolute XYZ voxel positions. Sample half_width steps in both
    directions with trilinear interpolation, returning NaN outside the
    block. Step and voxel spacing are in the same physical units. The first
    diameter lies in XY, along X for a vertical tangent. For an even count
    the middle diameter is perpendicular to the first in the same section.
    The frame follows the projected tangent and can turn sharply near Z.
    """
    if type(diameters) is not int or diameters <= 0:
        raise ValueError("diameters must be a positive integer")
    volume, points, origin, spacing, bounds, pitch = _section_inputs(
        volume_zyx, points_xyz, origin_xyz, spacing_xyz, half_width, step
    )
    if half_width == 0:
        raise ValueError("half_width must be positive")
    path = points[bounds[:-1]]
    angles = np.arange(diameters) * (np.pi / diameters)
    cosines, sines = np.cos(angles), np.sin(angles)
    if diameters % 2 == 0:
        cosines[diameters // 2] = 0
        sines[diameters // 2] = 1
    offsets = np.arange(-half_width, half_width + 1)[:, None]
    steps = np.empty((len(points), diameters, 3))
    values = np.empty((len(points), diameters, len(offsets)))
    for i, tangent in enumerate(_path_tangents(path, spacing)):
        # Canonical sign makes each pair comparable after reversing a path.
        if tangent[np.argmax(abs(tangent))] < 0:
            tangent = -tangent
        lateral = np.array([-tangent[1], tangent[0], 0.0])
        length = np.hypot(*lateral[:2])
        if length:
            lateral /= length
        else:
            lateral[0] = 1
        other = np.cross(tangent, lateral)
        directions = cosines[:, None] * lateral + sines[:, None] * other
        slots = slice(bounds[i], bounds[i + 1])
        voxel_steps = directions * pitch
        steps[slots] = voxel_steps
        grid = path[i] + voxel_steps[:, None, :] * offsets
        values[slots] = _trilinear(volume, grid - origin)
    return TraceProfiles(values, steps, float(step))
