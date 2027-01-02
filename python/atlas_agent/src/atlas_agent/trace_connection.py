"""Read-only evidence for a possible connection between two points on a trace."""

from dataclasses import dataclass
from heapq import heappop, heappush
from itertools import product

import numpy as np
from numpy.typing import ArrayLike
from scipy import ndimage

from .trace_sections import _path_inputs, _trilinear, trace_edge_minima


@dataclass(frozen=True)
class TraceConnection:
    """Raw intensity minima and a supporting path in absolute XYZ voxels."""

    endpoint_signals: np.ndarray
    direct_minimum: float
    direct_minimum_xyz: np.ndarray
    supported_minimum: float
    path_xyz: np.ndarray
    bounds_clipped: bool


def _corridor(shape, start, end, spacing, radius):
    # Work in XYZ on just the bounding box of the segment plus its radius.
    extent = radius / spacing
    low = np.ceil(np.minimum(start, end) - extent)
    high = np.floor(np.maximum(start, end) + extent)
    clipped = bool(np.any(low < 0) or np.any(high >= shape))
    low = np.maximum(low, 0).astype(np.intp)
    high = np.minimum(high, np.array(shape) - 1).astype(np.intp)
    box = tuple(slice(a, b + 1) for a, b in zip(low, high))
    direction = (end - start) * spacing
    length = np.hypot.reduce(direction)
    if not 0 < length < np.inf:
        raise ValueError("Endpoints must have a finite, positive physical separation")
    # Test the middle with |offset x direction| <= radius * length.
    # Normalizing the direction and subtracting the projection can exclude
    # boundary voxels even for integer inputs. Test the two end caps separately.
    offset = [(x - a) * step for x, a, step in zip(np.ogrid[box], start, spacing)]
    dot = sum(d * u for d, u in zip(offset, direction))

    def norm(x, y, z):
        return np.hypot(np.hypot(x, y), z)

    x, y, z = offset
    u, v, w = direction
    cross = norm(y * w - z * v, z * u - x * w, x * v - y * u)
    inside = (dot > 0) & (dot < direction @ direction) & (cross <= radius * length)
    inside |= norm(x, y, z) <= radius
    inside |= norm(x - u, y - v, z - w) <= radius
    return box, low, inside, clipped


def _links(volume, point, low, inside):
    # A fractional endpoint connects to its enclosing cell corners. Measure
    # each link continuously so a bright corner cannot bypass a dim flank.
    axes = [np.unique([int(np.floor(x)), int(np.ceil(x))]) for x in point]
    links = {}
    for corner in product(*axes):
        idx = tuple(np.asarray(corner) - low)
        if any(i < 0 or i >= n for i, n in zip(idx, inside.shape)) or not inside[idx]:
            continue
        values, _ = trace_edge_minima(volume, [point, corner], origin_xyz=(0, 0, 0))
        if not np.isfinite(values[0]):
            raise ValueError("Endpoint links require finite intensities")
        links[idx] = values[0]
    return links


def _threshold(signal, inside, left, right, direct):
    # On a face-neighbor edge the trilinear interpolant is linear. A path
    # survives a threshold exactly when its vertices and both end links do.
    if not left or not right:
        return direct
    levels = np.unique(np.r_[signal[inside], list(left.values()), list(right.values())])
    levels = levels[levels > direct]
    lo, hi = 0, len(levels)
    while lo < hi:
        mid = (lo + hi) // 2
        level = levels[mid]
        labels, _ = ndimage.label(inside & (signal >= level))
        starts = {labels[i] for i, value in left.items() if value >= level}
        starts.discard(0)
        if any(labels[i] in starts for i, value in right.items() if value >= level):
            lo = mid + 1
        else:
            hi = mid
    return levels[lo - 1] if lo else direct


def _shortest_path(mask, left, right, level, start, end, spacing):
    # At the winning threshold, prefer a short physical route. Combining
    # distance with the bottleneck in one greedy pass can lose a shorter path.
    queue, distances, parent = [], {}, {}
    for idx, value in left.items():
        if value >= level and mask[idx]:
            distances[idx] = np.linalg.norm((idx - start) * spacing)
            parent[idx] = None
            heappush(queue, (distances[idx], idx))
    best = np.inf
    last = None
    while queue:
        distance, idx = heappop(queue)
        if distance >= best:
            break
        if distance > distances[idx]:
            continue
        if idx in right and right[idx] >= level:
            total = distance + np.linalg.norm((idx - end) * spacing)
            if total < best:
                last, best = idx, total
        for axis, step in enumerate(spacing):
            length = distance + step
            for sign in (-1, 1):
                i = idx[axis] + sign
                if 0 <= i < mask.shape[axis]:
                    nxt = idx[:axis] + (i,) + idx[axis + 1 :]
                    if mask[nxt] and length < distances.get(nxt, np.inf):
                        distances[nxt] = length
                        parent[nxt] = idx
                        heappush(queue, (length, nxt))
    if last is None:
        raise RuntimeError("Connected voxel components yielded no path")
    path = []
    while last is not None:
        path.append(last)
        last = parent[last]
    return np.asarray(path[::-1])


def inspect_trace_connection(
    volume_zyx: np.ndarray,
    endpoints_xyz: ArrayLike,
    *,
    origin_xyz: ArrayLike,
    spacing_xyz: ArrayLike,
    radius: float,
) -> TraceConnection:
    """Compare a straight join with continuous signal along nearby 3D routes.

    Supply two distinct absolute XYZ positions, one on each side of the
    questionable stretch. The search extends up to radius in the physical
    units of spacing_xyz from the straight segment, including its ends.
    Input and output use base voxel coordinates throughout.

    Return the highest minimum intensity among the straight segment and
    six-connected voxel paths with straight links to the fractional endpoints.
    The dimmer of endpoint_signals sets an upper bound on both minima.
    Prefer a shortest physical path on ties within interpolation roundoff.
    A bright detour can follow an unrelated fiber. Inspect the path before
    assigning a branch.
    bounds_clipped indicates the supplied array omits part of the requested
    search box. In that case the best available route gives a lower bound.
    """
    volume, points, origin = _path_inputs(volume_zyx, endpoints_xyz, origin_xyz)
    spacing = np.asarray(spacing_xyz, dtype=float)
    if spacing.shape != (3,) or not np.isfinite(spacing).all() or np.any(spacing <= 0):
        raise ValueError("spacing_xyz must contain three finite positive values")
    radius = np.asarray(radius)
    if (
        radius.ndim
        or radius.dtype.kind not in "iuf"
        or not np.isfinite(radius)
        or radius < 0
    ):
        raise ValueError("radius must be finite and nonnegative")
    local = points - origin
    if (
        local.shape != (2, 3)
        or np.any(local < 0)
        or np.any(local > np.array(volume.shape[::-1]) - 1)
    ):
        raise ValueError("Supply two endpoints inside the voxel block")

    # Canonical order gives the same path when reviewing a reversed branch.
    reverse = tuple(local[1]) < tuple(local[0])
    if reverse:
        local = local[::-1]
    start, end = local
    box, low, inside, clipped = _corridor(
        volume.shape[::-1], start, end, spacing, float(radius)
    )
    signal = volume.T[box]
    values, minima = trace_edge_minima(volume, local, origin_xyz=(0, 0, 0))
    direct = values[0]
    if not np.isfinite(direct) or not np.isfinite(signal[inside]).all():
        raise ValueError("Connection inspection requires finite intensities")
    left = _links(volume, start, low, inside)
    right = _links(volume, end, low, inside)
    best = _threshold(signal, inside, left, right, direct)
    # A few ulps of interpolation noise on a flat link should never force
    # a longer route. Report the minimum actually attained on the chosen path.
    level = best - 16 * np.finfo(float).eps * abs(best)
    path = points.copy()
    supported = direct
    if level > direct:
        voxels = _shortest_path(
            inside & (signal >= level),
            left,
            right,
            level,
            start - low,
            end - low,
            spacing,
        )
        supported = min(
            left[tuple(voxels[0])],
            right[tuple(voxels[-1])],
            signal[tuple(voxels.T)].min(),
        )
        voxels = voxels + low + origin
        if reverse:
            voxels = voxels[::-1]
        path = np.vstack([points[0], voxels, points[1]])
        path = path[np.r_[True, np.any(np.diff(path, axis=0), axis=1)]]
    return TraceConnection(
        endpoint_signals=_trilinear(volume, points - origin),
        direct_minimum=float(direct),
        direct_minimum_xyz=minima[0] + origin,
        supported_minimum=float(supported),
        path_xyz=path,
        bounds_clipped=clipped,
    )


def inspect_trial_connection(
    session, client, trial_id, *, parent_index, node_index, radius, image=None
):
    """Measure a proposed bridge to an unedited trial without assigning ownership."""
    session._current_trial(trial_id)
    graph = session.snapshot()
    chain = session.trial_path(trial_id, include_parent=False)
    if not (0 <= parent_index < len(graph.xyzr) and 0 <= node_index < len(chain)):
        raise ValueError("Invalid parent or trial node index")
    if not np.isfinite(radius) or radius < 0:
        raise ValueError("Expected a finite nonnegative search radius")
    points = np.array([graph.xyzr[parent_index][:3], chain[node_index][:3]])
    config = session.config
    shape = np.asarray(config["source"]["volume_size"])
    spacing = np.asarray(config["spacing"])
    if (
        not np.isfinite(points).all()
        or np.any(points < 0)
        or np.any(points > shape - 1)
    ):
        raise ValueError("Both endpoints must lie inside the source image")
    # Include the endpoint interpolation cells and the entire search corridor.
    extent = radius / spacing
    lo = np.maximum(0, np.floor(points.min(axis=0) - extent)).astype(int)
    hi = np.minimum(shape - 1, np.ceil(points.max(axis=0) + extent)).astype(int)
    block = session.read_block(
        client,
        origin=tuple(lo.tolist()),
        size=tuple((hi - lo + 1).tolist()),
        image=image,
    )
    match = inspect_trace_connection(
        block.as_numpy(),
        points,
        origin_xyz=block.origin,
        spacing_xyz=spacing,
        radius=radius,
    )
    return {
        "trial_id": trial_id,
        "parent_index": parent_index,
        "node_index": node_index,
        "endpoints_xyz": points.tolist(),
        "spacing_xyz": spacing.tolist(),
        "radius": radius,
        "endpoint_signals": match.endpoint_signals.tolist(),
        "direct_minimum": match.direct_minimum,
        "direct_minimum_xyz": match.direct_minimum_xyz.tolist(),
        "supported_minimum": match.supported_minimum,
        "path_xyz": match.path_xyz.tolist(),
        "bounds_clipped": match.bounds_clipped,
    }
