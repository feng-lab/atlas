"""Orthogonal Atlas projections with a saved arbor and optional trial overlay."""

import json
from pathlib import Path
from tempfile import TemporaryDirectory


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
    shape = session.config["source"]["volume_size"]
    if center is None:
        center = [n // 2 for n in shape]
    if radius is None:
        radius = [max(c, n - 1 - c) for c, n in zip(center, shape, strict=True)]
    if slab_radius is None:
        slab_radius = radius
    origin = [max(0, c - r) for c, r in zip(center, radius, strict=True)]
    size = [
        min(n, c + r + 1) - start
        for n, c, r, start in zip(shape, center, radius, origin, strict=True)
    ]

    with TemporaryDirectory(dir=directory.parent) as tmp:
        root = Path(tmp)

        def save_layer(name, png):
            (root / (name.replace("_", "-") + ".png")).write_bytes(png)

        views = session.inspect_source(
            client,
            image=image,
            center=center,
            radius=radius,
            slab_radius=slab_radius,
            window=window,
            trial_id=trial_id,
            save_layer=save_layer,
        )
        if any(
            getattr(views.origin, k) != start or getattr(views.size, k) != extent
            for k, start, extent in zip("xyz", origin, size, strict=True)
        ):
            raise ValueError("Unexpected Atlas projection bounds")
        report = {
            "branch": session.branch,
            "snapshot_id": session.snapshot_id,
            "snapshot_sha256": session.snapshot_digest(),
            "source": session.config["source"],
            "trial_id": trial_id,
            "center": list(center),
            "origin": origin,
            "size": size,
            "spacing_xyz": session.config["spacing"],
            "window": [views.window.low, views.window.high],
            "planes": {},
        }
        for name, k in (("xy", 2), ("xz", 1), ("yz", 0)):
            slab = (
                max(origin[k], center[k] - slab_radius[k]),
                min(origin[k] + size[k] - 1, center[k] + slab_radius[k]),
            )
            report["planes"][name] = {
                "source": f"{name}.png",
                "overlay": f"{name}-overlay.png",
                "depth_axis": "xyz"[k],
                "depth_range": slab,
            }
        manifest = json.dumps(report, indent=2, allow_nan=False)
        (root / "views.json").write_text(manifest + "\n", encoding="utf-8")
        directory.mkdir()
        for output in root.iterdir():
            output.rename(directory / output.name)
    return report
