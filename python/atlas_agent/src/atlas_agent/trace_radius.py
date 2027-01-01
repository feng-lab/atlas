"""Optional image-derived starting radii for independent neuTube seed trials."""

import numpy as np
from numpy.typing import ArrayLike
from scipy.ndimage import gaussian_filter, map_coordinates

# Leave room for both edges of an off-center shaft and nearby background.
_REACH = 48
_ANGLES = np.arange(64) * np.pi / 32
_DIRECTIONS = np.column_stack((np.sin(_ANGLES), np.cos(_ANGLES)))
_RAYS = _DIRECTIONS.T[:, :, None] * np.arange(0, _REACH + 0.5, 0.5)


def _edge_distances(values, background, peak):
    """First half-height crossing on each ray, sampled every half pixel."""
    threshold = (background + peak) / 2
    k = (values < threshold).argmax(axis=1)
    rows = np.arange(len(k))
    distances = np.full(len(k), np.nan)
    ok = k > 0  # Ignore rays that leave the patch without crossing an edge.
    before = values[rows[ok], k[ok] - 1]
    after = values[rows[ok], k[ok]]
    distances[ok] = 0.5 * (k[ok] - 1 + (before - threshold) / (before - after))

    # A neighboring shaft can obscure the crossing. Split at a substantial
    # dip followed by a rise before this ray reaches half height.
    valley = np.minimum.accumulate(values, axis=1)
    contrast = peak - background
    rise = (values - valley > 0.2 * contrast) & (
        values[:, :1] - valley > 0.15 * contrast
    )
    j = rise.argmax(axis=1)
    split = (j > 0) & ((k == 0) | (j < k))
    minimum = valley[rows[split], j[split]]
    distances[split] = 0.5 * (values[split] == minimum[:, None]).argmax(axis=1)
    return distances.reshape(2, -1)


def estimate_seed_radius(
    volume_zyx: np.ndarray,
    seed_xyz: ArrayLike,
    *,
    origin_xyz: ArrayLike,
    z_to_xy_ratio: float,
) -> float | None:
    """Suggest an initial radius in native XY voxels for a bright, isolated shaft.

    Supply a raw ZYX voxel block, its absolute XYZ origin and an absolute seed.
    Use the same Z/XY spacing ratio as the trace. Include 48 pixels around the
    seed in XY and at least max(1, round(4 / z_to_xy_ratio)) planes either side
    in Z where available. The method targets radii of roughly 2–22 XY pixels.

    Return None for insufficient contrast or too few visible edge pairs. A
    projection can merge neighboring fibers, especially at forks and crossings.
    Compare against an ordinary seed trial before accepting the fitted path.
    """
    volume = np.asarray(volume_zyx)
    if volume.ndim != 3 or not volume.size or volume.dtype.kind not in "iuf":
        raise ValueError("volume_zyx must be a nonempty real numeric 3D array")
    seed = np.asarray(seed_xyz, dtype=float)
    origin = np.asarray(origin_xyz, dtype=float)
    if seed.shape != (3,) or not np.isfinite(seed).all():
        raise ValueError("seed_xyz must contain three finite values")
    if (
        origin.shape != (3,)
        or not np.isfinite(origin).all()
        or np.any(origin != np.rint(origin))
    ):
        raise ValueError("origin_xyz must contain three finite voxel indices")
    ratio = np.asarray(z_to_xy_ratio)
    if (
        ratio.ndim
        or ratio.dtype.kind not in "iuf"
        or not np.isfinite(ratio)
        or ratio <= 0
    ):
        raise ValueError("z_to_xy_ratio must be finite and positive")
    if np.any(seed < origin) or np.any(
        seed > origin + np.array(volume.shape[::-1]) - 1
    ):
        raise ValueError("seed_xyz must be inside the voxel block")
    # Round in absolute coordinates so a crop cannot change a half-voxel tie.
    x, y, z = (np.rint(seed) - origin).astype(np.intp)
    nz, ny, nx = volume.shape
    if min(ny, nx) < 3:
        return None

    # A short Z projection of a cylinder spans a disk or strip. Its shortest
    # central chord approximates the diameter in either case.
    h = max(1, round(min(nz, 4 / float(ratio))))
    x0, y0, z0 = max(0, x - _REACH), max(0, y - _REACH), max(0, z - h)
    slab = volume[z0 : z + h + 1, y0 : y + _REACH + 1, x0 : x + _REACH + 1]
    if not np.isfinite(slab).all():
        raise ValueError("the sampled region must contain finite intensities")
    image = gaussian_filter(slab.max(axis=0).astype(float), 0.45)
    y, x = y - y0, x - x0
    center = np.array([y, x], dtype=float)
    bg = np.percentile(image, 12)
    noise = np.median(np.abs(np.diff(image, axis=0)))
    oy, ox = max(0, y - 1), max(0, x - 1)
    neighborhood = image[oy : y + 2, ox : x + 2]
    peak = neighborhood.max()
    # A bright fiber in another plane can dominate a projection even when
    # the seed itself contains only background fluctuations.
    local_peak = slab[z - z0, oy : y + 2, ox : x + 2].max()
    if peak - bg <= 6 * noise or local_peak - bg <= 0.2 * (peak - bg):
        return None
    if image[y, x] <= (bg + peak) / 2:
        center = np.array(
            np.unravel_index(neighborhood.argmax(), neighborhood.shape), float
        ) + [oy, ox]

    for step in range(4):
        values = map_coordinates(
            image, _RAYS + center[:, None, None], order=1, cval=np.nan
        )
        if not values[0, 0] > (bg + peak) / 2:
            return None
        left, right = _edge_distances(values, bg, peak)
        radius = (left + right) / 2
        if np.isfinite(radius).sum() < 8:
            return None
        if step == 3:
            break
        # Recenter on shorter chords. Long chords tend to follow the
        # shaft's axis and their midpoints can be arbitrarily far away.
        keep = radius <= np.nanmedian(radius)
        offset = (left - right) / 2
        center += np.mean(_DIRECTIONS[:32][keep] * offset[keep, None], axis=0)
        peak = max(peak, map_coordinates(image, center[:, None], order=1)[0])

    # A low percentile resists single noisy edges and nearly axial rays.
    hint = float(np.nanpercentile(radius, 15))
    return hint if hint >= 0.5 else None
