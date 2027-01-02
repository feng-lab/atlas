"""Orthogonal Atlas projections with a saved arbor and optional trial overlay."""

import json
import math
from importlib.resources import files
from io import BytesIO
from itertools import pairwise
from pathlib import Path
from tempfile import TemporaryDirectory

from PIL import Image, ImageDraw


def _xyz(v):
    return [int(v.x), int(v.y), int(v.z)]


def _project(a, b, u, v, origin, size, slab):
    # Clip a 3D edge to the projection box, including the depth slab.
    # Each voxel owns [i - 1/2, i + 1/2), including at the volume boundary.
    start, end = 0.0, 1.0
    depth = 3 - u - v
    for i in range(3):
        low, high = slab if i == depth else (origin[i], origin[i] + size[i] - 1)
        low, high = low - 0.5, high + 0.5
        if min(a[i], b[i]) >= high or max(a[i], b[i]) < low:
            return None
        delta = b[i] - a[i]
        if delta:
            left, right = (low - a[i]) / delta, (high - a[i]) / delta
            start, end = max(start, min(left, right)), min(end, max(left, right))
    if start > end:
        return None
    if start == end:
        # A corner touched only on an excluded upper face is outside.
        for i in range(3):
            upper = slab[1] + 1 if i == depth else origin[i] + size[i]
            if a[i] + start * (b[i] - a[i]) >= upper - 0.5:
                return None

    def pixel(i, t):
        pos = a[i] + t * (b[i] - a[i]) - origin[i]
        return max(0, min(size[i] - 1, math.floor(pos + 0.5)))

    return [(pixel(u, t), pixel(v, t)) for t in (start, end)]


def _edges(graph):
    for i, parent in enumerate(graph.parents):
        yield graph.xyzr[i if parent is None else parent], graph.xyzr[i]


def _overlay(plane, graph, trial, u, v, origin, size, slab):
    overlay = plane.convert("RGB")
    draw = ImageDraw.Draw(overlay)

    def plot(edges, color):
        for a, b in edges:
            line = _project(a, b, u, v, origin, size, slab)
            if line:
                draw.line(line, fill=color)

    plot(_edges(graph), "#00e5c7")
    if trial:
        plot(pairwise([trial[0], *trial]), "#ff914a")
    return overlay


def export_trace_views(
    directory,
    session,
    client,
    *,
    image=None,
    center=None,
    radius=None,
    slab_radius=None,
    window=None,
    trial_id=None,
):
    """Write the native source PNGs and companion overlays without moving the camera.

    Coordinates and half widths are in XYZ voxels. By default each plane
    projects the entire image. With a center alone each projection still
    covers the full image. Provide slab_radius for a thinner depth range.
    """
    directory = Path(directory)
    if directory.exists():
        raise FileExistsError(f"Choose a new view directory: {directory}")
    graph = session.snapshot()
    shape = session.config["source"]["volume_size"]
    if center is None:
        center = [n // 2 for n in shape]
    if radius is None:
        radius = [max(c, n - 1 - c) for c, n in zip(center, shape, strict=True)]
    if slab_radius is None:
        slab_radius = radius
    trial = None
    if trial_id is not None:
        session._current_trial(trial_id)
        trial = session.trial_path(trial_id)
    views = session.inspect_source(
        client,
        image=image,
        center=center,
        radius=radius,
        slab_radius=slab_radius,
        window=window,
    )
    origin, size = _xyz(views.origin), _xyz(views.size)
    center, slab_radius = _xyz(views.center), _xyz(views.slab_radius)
    report = {
        "branch": session.branch,
        "snapshot_id": session.snapshot_id,
        "snapshot_sha256": session.snapshot_digest(),
        "source": session.config["source"],
        "trial_id": trial_id,
        "center": center,
        "origin": origin,
        "size": size,
        "spacing_xyz": session.config["spacing"],
        "window": [views.window.low, views.window.high],
        "planes": {},
    }
    with TemporaryDirectory(dir=directory.parent) as tmp:
        root = Path(tmp)
        for name, u, v in (("xy", 0, 1), ("xz", 0, 2), ("yz", 1, 2)):
            k = 3 - u - v
            slab = (
                max(origin[k], center[k] - slab_radius[k]),
                min(origin[k] + size[k] - 1, center[k] + slab_radius[k]),
            )
            png = getattr(views, name + "_png")
            with Image.open(BytesIO(png)) as plane:
                if plane.size != (size[u], size[v]):
                    raise ValueError("Unexpected Atlas projection dimensions")
                overlay = _overlay(plane, graph, trial, u, v, origin, size, slab)
            raw, marked = f"{name}.png", f"{name}-overlay.png"
            (root / raw).write_bytes(png)
            overlay.save(root / marked)
            report["planes"][name] = {
                "source": raw,
                "overlay": marked,
                "depth_axis": "xyz"[k],
                "depth_range": slab,
            }
        manifest = json.dumps(report, indent=2, allow_nan=False)
        (root / "views.json").write_text(manifest + "\n", encoding="utf-8")
        template = (
            files(__package__).joinpath("trace_views.html").read_text(encoding="utf-8")
        )
        (root / "index.html").write_text(
            template.replace("/*ATLAS_VIEWS*/", manifest.replace("<", r"\u003c")),
            encoding="utf-8",
        )
        directory.mkdir()
        for output in root.iterdir():
            output.rename(directory / output.name)
    return report
