"""Use one private Atlas animation export for matched source and SWC captures."""

import hashlib
import json
import math
import os
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory

from .discovery import compute_paths_from_atlas_dir, default_install_dirs
from .trace_png import check_capture_png
from .trace_topology import inspect_topology
from .tracing import TracingSession, _file_stamp


def _executable(atlas):
    for path in [atlas.expanduser()] if atlas else default_install_dirs():
        if path.is_dir():
            path, _ = compute_paths_from_atlas_dir(path)
        if path.is_file() and os.access(path, os.X_OK):
            return path.absolute()
    raise ValueError("Supply --atlas with an Atlas installation or executable")


def _unit(values):
    length = math.hypot(*values)
    if not math.isfinite(length) or length == 0:
        raise ValueError("Expected a finite, nonzero camera vector")
    return [v / length for v in values]


def _cameras(shape, spacing, center, directions, args):
    width, height = args.size
    if min(width, height) < 1:
        raise ValueError("Expected positive image dimensions")
    if not all(0 <= x <= n - 1 for x, n in zip(center, shape, strict=True)):
        raise ValueError("Center must be a voxel in the volume")
    target = [x * s for x, s in zip(center, spacing, strict=True)]
    half = math.radians(15)
    if args.span is None:
        # Fit a sphere around all voxel faces, including off-center targets.
        radius = math.hypot(
            *(
                max(x + 0.5, n - 0.5 - x) * s
                for n, x, s in zip(shape, center, spacing, strict=True)
            )
        )
        distance = radius / math.sin(
            math.atan(math.tan(half) * min(1.0, width / height))
        )
    elif math.isfinite(args.span) and args.span > 0:
        distance = args.span / (2 * math.tan(half))
    else:
        raise ValueError("Expected a finite, positive span")
    for vector in directions:
        direction = _unit(vector)
        up = _unit(args.up or ([0, 0, 1] if abs(direction[1]) > 0.99 else [0, -1, 0]))
        if abs(math.sumprod(up, direction)) > 1 - 1e-7:
            raise ValueError("Up must be independent of every viewing direction")
        yield {
            "Projection Type StringIntOption": "Perspective",
            "Eye Position Vec3": [
                (x - distance * d) / spacing[0]
                for x, d in zip(target, direction, strict=True)
            ],
            "Center Position Vec3": [x / spacing[0] for x in target],
            "Up Vector Vec3": up,
            "Field of View Float": 30.0,
            "Eye Separation Angle Float": 5.0,
        }


def _track(values):
    return {
        "keys": [
            {"time": float(i), "type": "Switch", "value": v}
            for i, v in enumerate(values)
        ]
    }


def _settings(values):
    return {k: _track([v]) for k, v in values.items()}


def _animation(image, config, poses, layers, frames, args):
    source = config["source"]
    c, t = source["channel"], source["time"]
    scale = [s / config["spacing"][0] for s in config["spacing"]]

    def transform(offset):
        # SWC integer coordinates mark voxel centers. Atlas image geometry
        # starts at the first voxel face, half a scaled voxel earlier.
        return {
            "Scale Vec3": scale,
            "Rotation Vec4": [0.0, 0.0, 0.0, 1.0],
            "Rotation Center Vec3": [0.0, 0.0, 0.0],
            "Translation Vec3": [offset * s for s in scale],
        }

    doc = {
        "Image 100": {
            "filenames": [str(image)],
            "catDim": "Z",
            "catScenes": False,
            "region": {"start": [0, 0, 0, c, t], "end": [-1, -1, -1, c + 1, t + 1]},
            "scene": 0,
            "format": "Unknown",
            "expandXY": True,
            "expandWithMaxValue": False,
        }
    }
    vol = {
        "Visible Bool": True,
        "Bound Box StringIntOption": "No Bound Box",
        "Show Channel 1 Bool": True,
        "Full Resolution Rendering Bool": True,
        "Compositing StringIntOption": {
            "mip": "MIP Opaque",
            "dvr": "Direct Volume Rendering",
        }[args.mode],
        "Coord Transform 3DTransform": transform(-0.5),
        "Transfer Function 1 3DTransferFunction": [
            {"intensity": float(i), "colorL": color, "colorR": color, "split": False}
            for i, color in enumerate(([0] * 4, [255] * 4))
        ],
    }
    if args.sampling_rate is not None:
        if not 0.01 <= args.sampling_rate <= 20:
            raise ValueError("Atlas sampling rate must be between 0.01 and 20")
        vol["Sampling Rate Float"] = args.sampling_rate
    if args.window is not None:
        lo, hi = args.window
        if not (math.isfinite(lo) and math.isfinite(hi) and lo < hi):
            raise ValueError("Expected a finite increasing display window")
        vol["Channel 1 Display Range DoubleSpan"] = args.window
    scene = {
        "Version": 1.0,
        "Duration": float(len(frames)),
        "Doc": doc,
        "100": _settings(vol),
        "Camera 3DCamera": _track(poses[i] for i, _ in frames),
        "Axis": _settings({"Show Axis Bool": False}),
        "Background": _settings(
            {
                "Show Background Bool": True,
                "First Color Vec4": [0.0, 0.0, 0.0, 1.0],
                "Second Color Vec4": [0.0, 0.0, 0.0, 1.0],
            }
        ),
    }
    for n, (filename, style) in enumerate(layers.items(), 101):
        doc[f"Swc {n}"] = filename
        color = (
            [1.0, 0.57, 0.29, 1.0]
            if filename == "trial.swc"
            else [0.0, 0.98, 0.76, 1.0]
        )
        obj = _settings(
            {
                "Stay On Top Bool": not args.depth_tested,
                "Color Mode StringIntOption": "Single Color",
                "Color Vec4": color,
                "Rendering Mode StringIntOption": style,
                "Coord Transform 3DTransform": transform(0.0),
            }
        )
        obj["Visible Bool"] = _track(filename in visible for _, visible in frames)
        scene[str(n)] = obj
    return {"Animation3D": scene}


def _capture(binary, root, count, size):
    # One process loads the full image once for all angles and variants.
    with TemporaryDirectory(dir=root) as scratch:
        home = Path(scratch)
        env = os.environ.copy()
        env.update(
            HOME=scratch,
            CFFIXED_USER_HOME=scratch,
            USERPROFILE=scratch,
            XDG_CONFIG_HOME=str(home / "config"),
            XDG_CACHE_HOME=str(home / "cache"),
            XDG_DATA_HOME=str(home / "data"),
        )
        log = home / "atlas.log"
        cmd = [
            str(binary),
            "-platform",
            "offscreen",
            "--run_export_3d_animation",
            f"--atlas_diagnostic_log={log}",
            f"--filename={root}/views.animation3d",
            f"--output_filename={home}/unused.mp4",
            "--skip_video_compression",
            f"--output_image_folder_name={home}/frames",
            "--output_image_name_prefix=view_",
            "--output_image_name_field_width=4",
            "--output_fps=1",
            "--output_start_frame=0",
            f"--output_end_frame={count}",
            f"--output_width={size[0]}",
            f"--output_height={size[1]}",
        ]
        with (home / "console").open("wb") as console:
            result = subprocess.run(
                cmd,
                check=False,
                cwd=root,
                env=env,
                stdin=subprocess.DEVNULL,
                stdout=console,
                stderr=console,
            )
        if result.returncode:
            detail = log if log.exists() else home / "console"
            with detail.open("rb") as f:
                f.seek(max(0, detail.stat().st_size - 1600))
                raise RuntimeError(
                    f"Atlas export failed ({result.returncode})\n"
                    + f.read().decode(errors="replace")
                )
        for index in range(count):
            name = f"view_{index:04}.png"
            path = home / "frames" / name
            check_capture_png(path.read_bytes(), *size)
            path.rename(root / name)


def _write(path, doc):
    path.write_text(json.dumps(doc, indent=2, allow_nan=False) + "\n", encoding="utf-8")


def _report(root, output, session, choices, center, directions, args):
    from .trace_report import write_report

    summary = inspect_topology(
        session.snapshot(), spacing_xyz=session.config["spacing"]
    )["summary"]
    source = session.config["source"]
    center_label = ", ".join(f"{v:g}" for v in center)
    sampling = f" · sampling rate {args.sampling_rate:g}" if args.sampling_rate else ""
    panels = []
    for i, direction in enumerate(directions):
        images = [
            {
                "label": label,
                "reason": reason,
                "png": (root / f"view_{i * len(choices) + j:04}.png").read_bytes(),
            }
            for j, (_, label, reason) in enumerate(choices)
        ]
        panels.append(
            {
                "title": f"View {i + 1} · direction ({', '.join(f'{v:g}' for v in direction)})",
                "note": (
                    f"Target ({center_label}) · Atlas {args.mode.upper()}{sampling}"
                    f" · channel {source['channel']} · time {source['time']}"
                    f" · {'depth tested' if args.depth_tested else 'SWC on top'}"
                ),
                "images": images,
            }
        )
    write_report(
        output,
        title=choices[1][1],
        summary=f"{summary['node_count']} nodes · {summary['fork_count']} forks · {summary['tip_count']} tips",
        panels=panels,
    )


def render_views(session, args):
    output = args.output.absolute()
    if output.exists():
        raise FileExistsError(f"Choose a new output path: {output}")
    config = session.config
    source = config["source"]
    shape = source["volume_size"]
    center = args.center or [(n - 1) / 2 for n in shape]
    directions = args.direction or [[0, 0, 1]]
    poses = list(_cameras(shape, config["spacing"], center, directions, args))
    binary = _executable(args.atlas)
    image = (args.image or Path(config["image"])).expanduser().resolve(strict=True)
    stamp = _file_stamp(image)
    with image.open("rb") as f:
        if hashlib.file_digest(f, "sha256").hexdigest() != source["sha256"]:
            raise ValueError("Project image checksum changed")
    with TemporaryDirectory(dir=output.parent) as scratch:
        root = Path(scratch)
        layers = {}
        style = {"line": "Line", "tube": "Normal", "sphere": "Sphere"}[args.style]
        choices = [([], "Source", "")]

        def tree(saved, name, reason):
            saved.export(root / name)
            # Line rendering cannot represent a single isolated soma.
            layers[name] = (
                "Sphere"
                if style == "Line" and all(p is None for p in saved.snapshot().parents)
                else style
            )
            choices.append(
                ([name], f"{saved.branch} · snapshot {saved.snapshot_id}", reason)
            )

        tree(session, "trace.swc", getattr(args, "reason", ""))
        for i, (branch, reason) in enumerate(
            getattr(args, "alternative", None) or (), 1
        ):
            tree(
                TracingSession.open(args.project, branch=branch),
                f"alternative-{i}.swc",
                reason,
            )
        trial_id = getattr(args, "trial", None)
        if trial_id is not None:
            session._current_trial(trial_id)
            points = session.trial_path(trial_id)
            with (root / "trial.swc").open("x", encoding="ascii") as f:
                for i, (x, y, z, r) in enumerate(points, 1):
                    print(i, 0, x, y, z, r, i - 1 if i > 1 else -1, file=f)
            layers["trial.swc"] = "Sphere" if len(points) == 1 else style
            choices[1][0].append("trial.swc")
        frames = [(i, visible) for i in range(len(poses)) for visible, _, _ in choices]
        _write(
            root / "views.animation3d",
            _animation(image, config, poses, layers, frames, args),
        )
        _capture(binary, root, len(frames), args.size)
        if stamp != _file_stamp(image):
            raise RuntimeError("Source changed during Atlas export")
        info = {
            "branch": session.branch,
            "snapshot_id": session.snapshot_id,
            "snapshot_sha256": session.snapshot_digest(),
        }
        if args.action == "report":
            _report(root, output, session, choices, center, directions, args)
            return info | {"file": str(output)}
        result = info | {
            "source": source,
            "spacing_xyz": config["spacing"],
            "trial_id": trial_id,
            "center": center,
            "span": args.span,
            "mode": args.mode,
            "sampling_rate": args.sampling_rate,
            "depth_tested": args.depth_tested,
            "window": args.window,
            "size": args.size,
            "layers": layers,
            "views": [
                {
                    "camera": pose,
                    "direction": directions[i],
                    "source": f"view_{2 * i:04}.png",
                    "overlay": f"view_{2 * i + 1:04}.png",
                }
                for i, pose in enumerate(poses)
            ],
        }
        _write(root / "render.json", result)
        output.mkdir()
        for path in root.iterdir():
            path.rename(output / path.name)
        return result
