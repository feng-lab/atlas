"""Find competing seed positions near clicks on an XY projection."""

import itertools
import math

import numpy as np
from numpy.typing import ArrayLike

_NEIGHBORS = tuple(
    offset for offset in itertools.product((-1, 0, 1), repeat=3) if any(offset)
)


def _maxima(samples):
    """Visit each connected flat top in full, including any brighter neighbor."""
    pending = set(samples)
    while pending:
        start = pending.pop()
        level = samples[start]
        plateau = [start]
        maximum = True
        # Growing this queue also keeps the members for midpoint selection.
        for z, y, x in plateau:
            for dz, dy, dx in _NEIGHBORS:
                neighbor = z + dz, y + dy, x + dx
                value = samples.get(neighbor)
                if value is None:
                    continue
                if value > level:
                    maximum = False
                elif value == level and neighbor in pending:
                    pending.remove(neighbor)
                    plateau.append(neighbor)
        if maximum:
            yield level, plateau


def _peak(level, plateau, x, y):
    low = min(p[0] for p in plateau)
    high = max(p[0] for p in plateau)

    def rank(point):
        pz, py, px = point
        return math.hypot(px - x, py - y), abs(2 * pz - low - high), point

    z_peak, y_peak, x_peak = min(plateau, key=rank)
    return {
        "xyz": [x_peak, y_peak, z_peak],
        "intensity": level,
        "z_range": [low, high],
        "plateau_size": len(plateau),
    }


def _bounds(center, radius, size):
    # Clip before rounding so a disc entirely outside the image stays empty.
    first = math.ceil(min(size, max(0, center - radius)))
    stop = math.floor(max(-1, min(size - 1, center + radius))) + 1
    return first, stop


def _query(volume, x, y, radius, cutoff, origin_xy, size_xy):
    width, height = size_xy
    ox, oy = origin_xy
    x0, x1 = _bounds(x, radius, width)
    y0, y1 = _bounds(y, radius, height)
    yy, xx = np.ogrid[y0:y1, x0:x1]
    disc = np.hypot(xx - x, yy - y) <= radius
    block = volume[:, y0 - oy : y1 - oy, x0 - ox : x1 - ox]
    finite = np.isfinite(block)
    active = disc & finite & (block > cutoff)

    # Only above-threshold voxels can join or disqualify a peak. Keep raw
    # integer levels exact and avoid copying the rest of the image.
    positions = np.argwhere(active) + [0, y0, x0]
    samples = dict(
        zip(map(tuple, positions.tolist()), block[active].tolist(), strict=True)
    )
    peaks = [_peak(level, plateau, x, y) for level, plateau in _maxima(samples)]
    peaks.sort(key=lambda peak: (-peak["intensity"], peak["xyz"][::-1]))
    return {
        "xy": [x, y],
        "clipped": x - radius < 0
        or y - radius < 0
        or x + radius > width - 1
        or y + radius > height - 1,
        "column_count": int(np.count_nonzero(disc)),
        "missing_voxels": int(np.count_nonzero(disc & ~finite)),
        "peaks": peaks,
    }


def _inputs(points_xy, radius, threshold):
    points = np.asarray(points_xy)
    if (
        points.ndim != 2
        or points.shape[1] != 2
        or not len(points)
        or points.dtype.kind not in "iuf"
        or not np.isfinite(points).all()
    ):
        raise ValueError("points_xy must contain one or more finite XY pairs")
    for name, value in (("radius", radius), ("threshold", threshold)):
        v = np.asarray(value)
        if v.ndim or v.dtype.kind not in "iuf" or not np.isfinite(v):
            raise ValueError(f"{name} must be a finite number")
    radius = float(radius)
    if radius < 0:
        raise ValueError("radius must be nonnegative")
    return points.astype(float, copy=False), radius, np.asarray(threshold).item()


def _report(volume, points, radius, threshold, origin_xy, size_xy):
    # Avoid rounding float32 comparisons or promoting wide integers to double.
    cutoff = (
        np.float64(threshold) if volume.dtype.kind == "f" else math.floor(threshold)
    )
    return {
        "radius": radius,
        "threshold": threshold,
        "queries": [
            _query(volume, x, y, radius, cutoff, origin_xy, size_xy)
            for x, y in points.tolist()
        ],
    }


def inspect_trace_depth(
    volume_zyx: ArrayLike, points_xy: ArrayLike, *, radius: float, threshold: float
) -> dict:
    """Report every local maximum strictly above threshold for each XY click.

    Supply the full source in ZYX order and absolute, possibly fractional XY
    coordinates. Each closed disc includes voxel centers within radius in XY
    voxels, at every depth. A clipped disc extends past the outermost centers.
    Nonfinite voxels are gaps. Only neighbors inside the disc participate,
    so image edges and the edge of the disc can also contain peaks.

    A 26-connected plateau counts once unless it touches a brighter voxel.
    Its z_range includes both ends of the flat top. Choose a measured voxel
    nearest the click in XY, then nearest the middle of that range, then in
    ZYX order. Keep queries in input order and sort their peaks by decreasing
    intensity, then ZYX. Peaks do not establish branch identity.
    """
    volume = np.asarray(volume_zyx)
    if volume.ndim != 3 or not volume.size or volume.dtype.kind not in "iuf":
        raise ValueError("volume_zyx must be a nonempty real numeric 3D array")
    points, radius, threshold = _inputs(points_xy, radius, threshold)
    _, height, width = volume.shape
    return _report(volume, points, radius, threshold, (0, 0), (width, height))


def inspect_project_depth(
    session,
    client,
    points_xy: ArrayLike,
    *,
    radius: float,
    threshold: float,
    image=None,
) -> dict:
    """Inspect projection clicks using one verified block through all depths.

    Click centers must lie within the outermost XY voxel centers of the saved
    image. Discs can cross the image boundary. Coordinates, clipping and
    peaks match inspect_trace_depth on the full source.
    """
    points, radius, threshold = _inputs(points_xy, radius, threshold)
    width, height, depth = session.config["source"]["volume_size"]
    if np.any(points < 0) or np.any(points > (width - 1, height - 1)):
        raise ValueError("Projection points must lie inside the source image")

    # Round inward to voxel centers. For a fractional click between columns
    # verify at least one column even if the disc contains no samples.
    low_x, low_y = points.min(axis=0).tolist()
    high_x, high_y = points.max(axis=0).tolist()
    x0, _ = _bounds(low_x, radius, width)
    y0, _ = _bounds(low_y, radius, height)
    _, x1 = _bounds(high_x, radius, width)
    _, y1 = _bounds(high_y, radius, height)
    size = (max(1, x1 - x0), max(1, y1 - y0), depth)
    block = session.read_block(
        client, origin=(x0, y0, 0), size=size, image=image
    ).as_numpy()
    return _report(block, points, radius, threshold, (x0, y0), (width, height))
