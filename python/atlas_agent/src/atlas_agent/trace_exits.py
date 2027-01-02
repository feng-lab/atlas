"""Propose source-image seeds outside a set of reviewed neurite paths."""

import itertools
from collections.abc import Iterable
from dataclasses import dataclass

import numpy as np
from numpy.typing import ArrayLike
from scipy import ndimage


@dataclass(frozen=True)
class TraceExit:
    """A connected patch on the band and its brightest voxel."""

    xyz: tuple[float, float, float]
    intensity: float
    voxel_count: int
    touches_boundary: bool


def _swept_mask(points, start, end, extra, spacing=1.0):
    """Membership in the union of balls swept along a linearly tapered edge."""
    # Use a stable endpoint order even at a floating-point boundary.
    if tuple(end) < tuple(start):
        start, end = end, start
    # Subtract in voxels before scaling so the same offset in two parts
    # of the image has the same physical length.
    v = (end[:3] - start[:3]) * spacing
    w = (points - start[:3]) * spacing
    r = start[3] + extra
    dr = end[3] - start[3]
    # For t in [0, 1], |w - t*v|² - (r + t*dr)² = a*t² - 2*b*t + c.
    # When |dr| >= |v| the larger end ball contains the whole sweep.
    # Otherwise evaluate the residual at the constrained minimizer.
    # Comparing a*c to b*b loses small radial differences on long edges.
    a = v @ v - dr**2
    if a <= 0:
        center = end if dr > 0 else start
        residual = (points - center[:3]) * spacing
        radius = center[3] + extra
    else:
        b = (w * v).sum(axis=1) + r * dr
        t = np.clip(b / a, 0, 1)
        residual = w - t[:, None] * v
        radius = (1 - t) * start[3] + t * end[3] + extra
    # Include surface points within roundoff of the projection and norm.
    error = 8 * np.finfo(float).eps * np.maximum(radius, np.max(np.abs(v)))
    return np.hypot.reduce(residual, axis=1) <= radius + error


def _path_masks(foreground, paths, origin, spacing, extras):
    reach = max(extras)
    masks = [np.zeros_like(foreground) for _ in extras]
    for path in paths:
        path = np.array(path, dtype=float, copy=True)
        if (
            path.ndim != 2
            or path.shape[1] != 4
            or len(path) < 2
            or not np.isfinite(path).all()
            or np.any(path[:, 3] <= 0)
        ):
            raise ValueError(
                "Each path needs at least two finite XYZR rows with positive radii"
            )
        path[:, :3] -= origin
        for a, b in itertools.pairwise(path):
            # Only visit foreground voxel centers within reach of this edge.
            pad = (max(a[3], b[3]) + reach) / spacing
            low = np.floor(np.minimum(a[:3], b[:3]) - pad)
            high = np.ceil(np.maximum(a[:3], b[:3]) + pad) + 1
            low, high = np.clip([low, high], 0, foreground.shape[::-1]).astype(int)
            box = tuple(slice(i, j) for i, j in zip(low[::-1], high[::-1]))
            indices = np.nonzero(foreground[box])
            if not indices[0].size:
                continue
            xyz = np.column_stack(indices[::-1]) + low
            for mask, extra in zip(masks, extras):
                mask[box][indices] |= _swept_mask(xyz, a, b, extra, spacing)
    return masks


def find_trace_exits(
    volume_zyx: ArrayLike,
    paths_xyzr: Iterable[ArrayLike],
    *,
    origin_xyz: ArrayLike,
    spacing_xyz: ArrayLike,
    threshold: float,
    offset: float,
    width: float,
) -> list[TraceExit]:
    """Look for bright signal leaving the union of reviewed paths.

    Supply separate ordered paths in absolute XYZ voxels. Radii, offset and
    band width use the physical units of spacing. Each edge sweeps balls of
    linearly interpolated radius. The band is outside the sweep at offset,
    up to and including offset + width. Points within roundoff of a sweep
    surface count as inside. Only finite voxels at or above the threshold
    participate. The caller chooses any smoothing beforehand.

    Require a face-connected route from a path that stays within the inner
    region until entering the band, then stays in the band. Group
    adjacent reachable band voxels including diagonals. Return one peak
    per patch in decreasing intensity, breaking ties in ZYX scan order.
    A patch touching a block face may be incomplete. Missing context can
    also hide exits entirely. A peak suggests a trial, never a parent.
    """
    exits, _ = _scan_trace_exits(
        volume_zyx,
        paths_xyzr,
        origin_xyz=origin_xyz,
        spacing_xyz=spacing_xyz,
        threshold=threshold,
        offset=offset,
        width=width,
    )
    return exits


def _scan_trace_exits(
    volume_zyx, paths_xyzr, *, origin_xyz, spacing_xyz, threshold, offset, width
) -> tuple[list[TraceExit], int]:
    """Also count qualifying voxels inside the original paths, before dilation."""
    volume = np.asarray(volume_zyx)
    if volume.ndim != 3 or not volume.size or volume.dtype.kind not in "iuf":
        raise ValueError("volume_zyx must be a nonempty real numeric 3D array")
    origin = np.asarray(origin_xyz, dtype=float)
    spacing = np.asarray(spacing_xyz, dtype=float)
    if origin.shape != (3,) or not np.isfinite(origin).all():
        raise ValueError("origin_xyz must contain three finite values")
    if spacing.shape != (3,) or not np.isfinite(spacing).all() or np.any(spacing <= 0):
        raise ValueError("spacing_xyz must contain three finite positive values")
    for name, value in (("threshold", threshold), ("offset", offset), ("width", width)):
        v = np.asarray(value)
        if v.ndim or v.dtype.kind not in "iuf" or not np.isfinite(v):
            raise ValueError(f"{name} must be a finite number")
    reach = float(offset) + float(width)
    if offset < 0 or width <= 0 or not np.isfinite(reach):
        raise ValueError("Require offset >= 0, width > 0 and finite reach")

    # Preserve a fractional cutoff when NumPy compares float32 voxels.
    cutoff = np.float64(threshold) if volume.dtype.kind == "f" else threshold
    foreground = volume >= cutoff
    if volume.dtype.kind == "f":
        foreground &= np.isfinite(volume)
    core, inner, outer = _path_masks(
        foreground, paths_xyzr, origin, spacing, (0.0, float(offset), reach)
    )
    # Release full-volume masks before allocating the integer labels.
    del foreground
    supported = int(np.count_nonzero(core))
    if not supported:
        return [], 0
    inside = ndimage.binary_propagation(core, mask=inner)
    del core
    band = outer & ~inner
    del outer, inner
    # Require face connectivity before grouping. A diagonal neighbor alone
    # must never promote a disconnected bright fiber to a seed.
    contact = band & ndimage.binary_dilation(inside)
    reached = ndimage.binary_propagation(contact, mask=band)
    del inside, contact, band
    labels, _ = ndimage.label(reached, structure=np.ones((3, 3, 3), bool))
    exits = []
    for i, box in enumerate(ndimage.find_objects(labels), 1):
        indices = np.nonzero(labels[box] == i)
        values = volume[box][indices]
        peak = values.argmax()
        zyx = [sl.start + idx[peak] for sl, idx in zip(box, indices)]
        boundary = any(
            sl.start == 0 or sl.stop == n for sl, n in zip(box, volume.shape)
        )
        exits.append(
            TraceExit(
                tuple((origin + zyx[::-1]).tolist()),
                float(values[peak]),
                len(values),
                boundary,
            )
        )
    return sorted(exits, key=lambda peak: (-peak.intensity, peak.xyz[::-1])), supported
