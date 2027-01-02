"""Optional NumPy sampling for read-only inspection of SWC paths and trees."""

from collections import defaultdict
from dataclasses import dataclass

import numpy as np
from numpy.typing import ArrayLike


def _path_tangents(path, spacing):
    """Unit tangents for a physical path without consecutive repeats."""
    for i, point in enumerate(path):
        before = path[max(i - 1, 0)]
        after = path[min(i + 1, len(path) - 1)]
        # At an exact turnaround the centered difference vanishes.
        direction = point - before if np.array_equal(before, after) else after - before
        normal = direction * spacing
        length = np.hypot.reduce(normal)
        if not np.isfinite(length) or length == 0:
            raise ValueError("Cannot represent the physical direction at this point")
        yield normal / length


def _section_axes(path, spacing):
    """Transport a pair of in-plane unit vectors along the physical path."""
    previous = None
    for normal in _path_tangents(path, spacing):
        if previous is None:
            # Choose a reproducible initial orientation even for a reversed line.
            if normal[np.argmax(abs(normal))] < 0:
                normal = -normal
            column = np.eye(3)[np.argmin(abs(normal))]
        else:
            # Either normal defines the same plane. Choose the shorter rotation
            # and transport the column by reflecting it across the bisector.
            if previous @ normal < 0:
                normal = -normal
            bisector = previous + normal
            column = column - 2 * (column @ bisector) / (bisector @ bisector) * bisector
        row = np.cross(normal, column)
        row /= np.linalg.norm(row)
        column = np.cross(row, normal)
        yield column, row
        previous = normal


def _trilinear(volume, local_xyz):
    inside = np.all(
        (local_xyz >= 0) & (local_xyz <= np.array(volume.shape[::-1]) - 1), axis=-1
    )
    positions = local_xyz[inside]
    low = np.floor(positions).astype(np.intp)
    # Ceil keeps exact samples on the last voxel and works for singleton axes.
    x1, y1, z1 = np.ceil(positions).astype(np.intp).T
    x0, y0, z0 = low.T
    fx, fy, fz = (positions - low).T

    def blend(a, b, t):
        # Weighted sums can introduce false peaks on constant plateaus.
        return np.where(a == b, a, (1 - t) * a + t * b)

    def line(z, y):
        return blend(volume[z, y, x0], volume[z, y, x1], fx)

    def plane(z):
        return blend(line(z, y0), line(z, y1), fy)

    result = np.full(inside.shape, np.nan)
    result[inside] = blend(plane(z0), plane(z1), fz)
    return result


def _path_inputs(volume_zyx, points_xyz, origin_xyz):
    volume = np.asarray(volume_zyx)
    if volume.ndim != 3 or not volume.size or volume.dtype.kind not in "iuf":
        raise ValueError("volume_zyx must be a nonempty real numeric 3D array")
    points = np.asarray(points_xyz, dtype=float)
    if points.ndim != 2 or points.shape[1] != 3 or not np.isfinite(points).all():
        raise ValueError("points_xyz must be a finite N by 3 array")
    origin = np.asarray(origin_xyz, dtype=float)
    if origin.shape != (3,) or not np.isfinite(origin).all():
        raise ValueError("origin_xyz must contain three finite values")
    return volume, points, origin


def _cell_breaks(start, end):
    """Split one edge where the trilinear interpolation cell changes."""
    cuts = [np.array([0.0, 1.0])]
    for a, b in zip(start, end):
        if a != b:
            planes = np.arange(np.floor(min(a, b)) + 1, max(a, b))
            cuts.append((planes - a) / (b - a))
    t = np.unique(np.concatenate(cuts))[:, None]
    return np.vstack((start, start + t[1:-1] * (end - start), end))


def _cell_minima(volume, lo, hi):
    # Inside a single cell, restricting the trilinear interpolant to a
    # straight edge gives a cubic. Fit it at t = 0, 1, 2, 3 using forward
    # differences. Its minimum is at an endpoint or a root of its derivative.
    def positions(t):
        f = t[..., None] / 3
        return np.where(f == 1, hi[:, None], lo[:, None] + f * (hi - lo)[:, None])

    samples = _trilinear(volume, positions(np.arange(4.0)))
    valid = np.isfinite(samples).all(axis=1)
    samples[~valid] = 0
    samples /= np.maximum(1.0, np.abs(samples).max(axis=1, keepdims=True))
    first = np.diff(samples)
    second = np.diff(first)
    third = second[:, 1] - second[:, 0]
    a = third / 2
    b = second[:, 0] - third
    c = first[:, 0] - second[:, 0] / 2 + third / 3
    # Solve a*t*t + b*t + c = 0 without cancellation. For a linear
    # derivative q = -b and c/q is the only root we need.
    with np.errstate(divide="ignore", invalid="ignore"):
        q = -0.5 * (b + np.copysign(np.sqrt(b * b - 4 * a * c), b))
        roots = np.column_stack((q / a, c / q))
    roots = np.where((roots > 0) & (roots < 3), roots, 0.0)
    t = np.column_stack((np.zeros(len(lo)), np.sort(roots), np.full(len(lo), 3.0)))
    xyz = positions(t)
    values = _trilinear(volume, xyz)
    values[~valid] = np.nan
    i = np.arange(len(lo)), values.argmin(axis=1)
    return values[i], xyz[i]


def trace_edge_minima(
    volume_zyx: np.ndarray,
    points_xyz: ArrayLike,
    *,
    origin_xyz: ArrayLike,
) -> tuple[np.ndarray, np.ndarray]:
    """Locate the weakest continuous centerline signal on each consecutive edge.

    Return float64 minima[N-1] and absolute XYZ voxel positions[N-1, 3].
    Both endpoints are included. A repeated point gives its own intensity.
    Edges extending outside this block or lacking finite signal return NaNs.
    Inspect dim locations in context before deciding whether a gap is real.
    """
    volume, points, origin = _path_inputs(volume_zyx, points_xyz, origin_xyz)
    if len(points) < 2:
        raise ValueError("points_xyz must contain at least two points")
    local = points - origin
    return _edge_minima(volume, local[:-1], local[1:], origin)


def _edge_minima(volume, start, end, origin):
    values = np.full(len(start), np.nan)
    xyz = np.full((len(values), 3), np.nan)
    last = np.array(volume.shape[::-1]) - 1
    edges = np.flatnonzero(
        np.all((start >= 0) & (start <= last) & (end >= 0) & (end <= last), axis=1)
    )
    if edges.size:
        cells = [_cell_breaks(start[i], end[i]) for i in edges]
        lo = np.vstack([cell[:-1] for cell in cells])
        hi = np.vstack([cell[1:] for cell in cells])
        low, pos = _cell_minima(volume, lo, hi)
        offset = 0
        for i, cell in zip(edges, cells):
            stop = offset + len(cell) - 1
            j = offset + low[offset:stop].argmin()
            if np.isfinite(low[j]):
                values[i] = low[j]
                xyz[i] = pos[j] + origin
            offset = stop
    return values, xyz


@dataclass(frozen=True)
class WeakTraceRegion:
    """Indices refer to the supplied edge and point arrays, not SWC IDs."""

    edge_indices: tuple[int, ...]
    anchor_indices: tuple[int, ...]
    weakest_edge: int
    minimum: float
    minimum_xyz: tuple[float, float, float]


def find_weak_trace_regions(
    volume_zyx: np.ndarray,
    points_xyz: ArrayLike,
    edges: ArrayLike,
    *,
    origin_xyz: ArrayLike,
    threshold: float,
) -> list[WeakTraceRegion]:
    """Group edges dipping below a raw intensity through shared dim nodes.

    Each row of edges is a pair of zero-based indices into points_xyz. Each
    edge is a review unit, even if it crosses multiple dips. Edges sharing
    a node at or above threshold stop there and report it as an anchor.
    A region can have any number of anchors, including none. All requested
    edges must have complete signal. Values within interpolation roundoff
    of the threshold count as reaching it. This check makes no edits.
    """
    volume, points, origin = _path_inputs(volume_zyx, points_xyz, origin_xyz)
    level = np.asarray(threshold)
    if level.ndim or level.dtype.kind not in "iuf" or not np.isfinite(level):
        raise ValueError("threshold must be a finite real number")
    links = np.asarray(edges)
    if links.shape in ((0,), (0, 2)):
        return []
    if (
        links.ndim != 2
        or links.shape[1] != 2
        or links.dtype.kind not in "iu"
        or np.any(links < 0)
        or np.any(links >= len(points))
    ):
        raise ValueError("edges must contain pairs of valid point indices")

    local = points - origin
    values, xyz = _edge_minima(volume, local[links[:, 0]], local[links[:, 1]], origin)
    if not np.isfinite(values).all():
        raise ValueError("All edges need finite signal inside the volume")

    # Apply the same small allowance as inspect_trace_connection. Otherwise
    # even a constant-intensity diagonal can register a dip of one ulp.
    cutoff = float(level) - 16 * np.finfo(float).eps * abs(float(level))
    dim = _trilinear(volume, local) < cutoff
    weak = np.flatnonzero(values < cutoff).tolist()
    incident = defaultdict(list)
    for i in weak:
        for node in links[i]:
            if dim[node]:
                incident[node].append(i)

    regions = []
    unseen = set(weak)
    for first in weak:
        if first not in unseen:
            continue
        unseen.remove(first)
        group = [first]
        anchors = set()
        for i in group:
            for node in links[i]:
                if not dim[node]:
                    anchors.add(int(node))
                    continue
                for j in incident.pop(node, ()):
                    if j in unseen:
                        unseen.remove(j)
                        group.append(j)
        group.sort()
        lowest = min(group, key=values.__getitem__)
        regions.append(
            WeakTraceRegion(
                tuple(group),
                tuple(sorted(anchors)),
                lowest,
                float(values[lowest]),
                tuple(map(float, xyz[lowest])),
            )
        )
    return regions


def _section_inputs(volume_zyx, points_xyz, origin_xyz, spacing_xyz, half_width, step):
    volume, points, origin = _path_inputs(volume_zyx, points_xyz, origin_xyz)
    spacing = np.asarray(spacing_xyz, dtype=float)
    if spacing.shape != (3,) or not np.isfinite(spacing).all() or np.any(spacing <= 0):
        raise ValueError("spacing_xyz must contain three finite positive values")
    if type(half_width) is not int or half_width < 0:
        raise ValueError("half_width must be a nonnegative integer")
    step = np.asarray(step)
    if step.ndim or step.dtype.kind not in "iuf" or not np.isfinite(step) or step <= 0:
        raise ValueError("step must be finite and positive")

    # Work once per run of identical points and broadcast back to its input slots.
    starts = np.flatnonzero(np.any(points[1:] != points[:-1], axis=1)) + 1
    if not starts.size:
        raise ValueError("points_xyz must contain at least two distinct points")
    # Convert the pitch once so equal step and spacing give exact unit
    # strides. Decimal multiples can also miss an integer by one ULP.
    pitch = step / spacing
    nearest = np.rint(pitch)
    pitch = np.where(np.abs(pitch - nearest) <= np.spacing(pitch), nearest, pitch)
    return volume, points, origin, spacing, np.r_[0, starts, len(points)], pitch


def sample_trace_sections(
    volume_zyx: np.ndarray,
    points_xyz: ArrayLike,
    *,
    origin_xyz: ArrayLike,
    spacing_xyz: ArrayLike,
    half_width: int,
    step: float,
) -> tuple[np.ndarray, np.ndarray]:
    """Sample a transverse square at every supplied point of an ordered path.

    Points and the center of volume_zyx[0, 0, 0] (origin_xyz) are absolute XYZ
    base-voxel coordinates. spacing_xyz gives the physical length of one voxel
    along each axis. step is the pixel pitch in those same physical units.

    Return float64 values[point, row, column] and matching absolute xyz[..., 3].
    The center pixel is [half_width, half_width]. Samples outside the voxel
    centers of the block have NaN values and retain their requested positions.

    The plane is perpendicular to the chord between adjacent distinct points.
    Endpoints use one segment. At an exact reversal use the incoming segment.
    Each plane follows the preceding frame by the shorter rotation, so reversing
    direction does not flip the image. Consecutive repeats get identical sections.
    Two distinct points are required.
    """
    volume, points, origin, spacing, bounds, pitch = _section_inputs(
        volume_zyx, points_xyz, origin_xyz, spacing_xyz, half_width, step
    )
    path = points[bounds[:-1]]
    offsets = np.arange(-half_width, half_width + 1, dtype=float)[:, None] * pitch
    values = np.empty((len(points), len(offsets), len(offsets)))
    xyz = np.empty((*values.shape, 3))
    for i, (column, row) in enumerate(_section_axes(path, spacing)):
        slots = slice(bounds[i], bounds[i + 1])
        grid = path[i] + (offsets * column + offsets[:, None] * row)
        xyz[slots] = grid
        values[slots] = _trilinear(volume, grid - origin)
    return values, xyz


def inspect_weak_edges(volume_zyx, snapshot, *, threshold):
    """Locate groups of weak links, including their saved parent/child indices."""
    from dataclasses import asdict

    edges = snapshot.edges
    regions = find_weak_trace_regions(
        volume_zyx,
        [p[:3] for p in snapshot.xyzr],
        edges,
        origin_xyz=(0, 0, 0),
        threshold=threshold,
    )
    return {
        "threshold": threshold,
        "edge_count": len(edges),
        "regions": [
            asdict(r)
            | {
                "edges": [edges[i] for i in r.edge_indices],
                "weakest_pair": edges[r.weakest_edge],
            }
            for r in regions
        ],
    }
