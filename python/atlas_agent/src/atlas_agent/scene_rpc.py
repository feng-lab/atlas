import hashlib
import json
import logging
import math
import os
import platform
import re
import subprocess
import sys
import tempfile
import time
from collections.abc import Callable, Iterable, Sequence
from contextlib import ExitStack
from dataclasses import dataclass, field
from importlib.resources import as_file, files
from itertools import batched, chain
from pathlib import Path
from typing import Any, Optional

import grpc  # type: ignore[import-untyped]

try:
    from jsonschema import Draft7Validator as JsonSchemaValidator  # type: ignore
    from jsonschema.exceptions import SchemaError as JsonSchemaError  # type: ignore
except Exception:  # pragma: no cover
    JsonSchemaValidator = None  # type: ignore[assignment]
    JsonSchemaError = Exception  # type: ignore[assignment]
from google.protobuf import empty_pb2, struct_pb2, wrappers_pb2  # type: ignore[import-untyped]
from google.protobuf.json_format import MessageToDict  # type: ignore[import-untyped]
from grpc_tools import protoc  # type: ignore[import-untyped]

from .discovery import (
    compute_paths_from_atlas_dir,
    compute_protos_dir_from_atlas_dir,
    default_install_dirs,
)
from .trace_png import check_capture_png

DEFAULT_RPC_LOG_LEVEL = logging.WARNING
DEFAULT_RPC_BOOTSTRAP_TIMEOUT_SEC = 1.0
DEFAULT_RPC_BOOTSTRAP_TOTAL_WAIT_SEC = 30.0
# How long we will wait for the 3D rendering engine to become ready after
# requesting a 3D window. This is distinct from "RPC bootstrap" (server up).
DEFAULT_ENGINE_READY_TOTAL_WAIT_SEC = 30.0
DEFAULT_ENGINE_READY_POLL_INTERVAL_SEC = 0.2
DEFAULT_ENGINE_READY_RPC_TIMEOUT_SEC = 10.0
# Default deadline for engine-backed operations (params/bbox/camera) that may
# need to auto-wait for object/view binding. This should be long enough for
# heavy local scenes and short enough to avoid hanging tool loops indefinitely.
DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC = 30.0
# Screenshot rendering can be slower than most single-shot engine ops.
DEFAULT_SCREENSHOT_RPC_TIMEOUT_SEC = 60.0
# Raw MIP export renders a frame and writes a float image to disk.
DEFAULT_RAW_MIP_RPC_TIMEOUT_SEC = 60.0
# Screen-space sufficiency audit renders a frame and aggregates counters on the engine thread.
DEFAULT_SCREEN_SPACE_AUDIT_RPC_TIMEOUT_SEC = 60.0


def _expand_path(s: str) -> str:
    t = os.path.expanduser(os.path.expandvars(str(s)))
    # Normalize obvious Windows separators on POSIX (best-effort)
    if os.name != "nt" and "\\" in t and ":" in t[:3]:
        t = t.replace("\\", "/")
        # strip drive prefix like C:
        if ":" in t:
            t = t.split(":", 1)[1]
    return t


def _looks_like_url(s: str) -> bool:
    # Examples: precomputed://, gs://, s3://, http://, https://
    try:
        return bool(re.match(r"^[a-zA-Z][a-zA-Z0-9+.-]*://", str(s or "")))
    except Exception:
        return False


def _expand_local_dir_non_recursive(dir_path: Path) -> list[str]:
    """List regular files directly inside dir_path (non-recursive; skips symlinks).

    Matches the GUI drag-and-drop semantics: folder load expands to immediate
    files only (not subdirectories), and ignores symlinks.
    """

    files: list[str] = []
    for entry in dir_path.iterdir():
        try:
            if entry.is_symlink():
                continue
            if entry.is_file():
                files.append(str(entry.resolve()))
        except Exception:
            continue
    files.sort()
    return files


def _expand_sources_for_load(
    sources: Iterable[str],
) -> tuple[list[str], dict[str, Any]]:
    """Expand local directory sources to immediate files (non-recursive).

    Returns:
      (expanded_sources, info)

    info fields are best-effort and intended for debugging/user-facing summaries:
      - expanded_dirs: [{dir, file_count}]
      - skipped_dirs: [{dir, reason}]
    """

    expanded: list[str] = []
    expanded_dirs: list[dict[str, Any]] = []
    skipped_dirs: list[dict[str, Any]] = []

    for s in sources:
        try:
            t0 = str(s or "").strip()
        except Exception:
            t0 = ""
        if not t0:
            continue

        t = _expand_path(t0)

        # Network sources pass through unchanged.
        if _looks_like_url(t):
            expanded.append(t)
            continue

        # Local path: normalize to an absolute path so the GUI process does not
        # interpret it relative to an unexpected working directory.
        p = Path(t)
        try:
            if not p.is_absolute():
                p = Path.cwd() / p
        except Exception:
            pass

        try:
            if p.exists() and p.is_dir():
                try:
                    dir_files = _expand_local_dir_non_recursive(p)
                except Exception as e:
                    skipped_dirs.append({"dir": str(p), "reason": str(e)})
                    continue

                if dir_files:
                    expanded.extend(dir_files)
                    try:
                        expanded_dirs.append(
                            {"dir": str(p.resolve()), "file_count": len(dir_files)}
                        )
                    except Exception:
                        expanded_dirs.append(
                            {"dir": str(p), "file_count": len(dir_files)}
                        )
                else:
                    skipped_dirs.append(
                        {
                            "dir": str(p),
                            "reason": "directory contains no regular files (folder load is non-recursive)",
                        }
                    )
                continue

            if p.exists():
                expanded.append(str(p.resolve()))
            else:
                # Keep the best-effort absolute path string (even if missing) so
                # the server can surface a concrete error message.
                expanded.append(str(p))
        except Exception:
            expanded.append(t0)

    return expanded, {"expanded_dirs": expanded_dirs, "skipped_dirs": skipped_dirs}


def _to_proto_value(py: Any) -> struct_pb2.Value:
    v = struct_pb2.Value()
    if py is None:
        v.null_value = 0
    elif isinstance(py, bool):
        v.bool_value = bool(py)
    elif isinstance(py, (int, float)) and not isinstance(py, bool):
        v.number_value = float(py)
    elif isinstance(py, str):
        v.string_value = py
    elif isinstance(py, (list, tuple)):
        lv = struct_pb2.ListValue()
        for item in py:
            lv.values.append(_to_proto_value(item))
        v.list_value.CopyFrom(lv)
    elif isinstance(py, dict):
        st = struct_pb2.Struct()
        for k, val in py.items():
            st.fields[k].CopyFrom(_to_proto_value(val))
        v.struct_value.CopyFrom(st)
    else:
        v.string_value = str(py)
    return v


def _compile_proto(proto_path: Path, out_dir: Path) -> None:
    # Standard well-known types (e.g., google/protobuf/struct.proto) live here
    with ExitStack() as stack:
        std_include: Path | None = None
        try:
            std_include = stack.enter_context(
                as_file(files("grpc_tools").joinpath("_proto"))
            )
        except Exception:
            std_include = None
        args = [
            "protoc",
            f"-I{proto_path.parent}",
            *([f"-I{std_include}"] if std_include else []),
            f"--python_out={out_dir}",
            f"--grpc_python_out={out_dir}",
            str(proto_path),
        ]
        if protoc.main(args) != 0:
            raise RuntimeError(f"Failed to compile {proto_path.name} stubs")


def _load_stubs(atlas_dir: Path):
    """Compile Python gRPC stubs for the Scene service.

    Source of truth:
      - The running Atlas app bundle/resources (atlas_dir/Resources/protos/scene.proto)

    Rationale: the agent must match the exact running Atlas version; we do not
    fall back to monorepo protos to avoid drift.
    """
    with ExitStack() as stack:
        proto_path = compute_protos_dir_from_atlas_dir(atlas_dir) / "scene.proto"
        if not proto_path.exists():
            raise FileNotFoundError(
                "scene.proto not found in the running Atlas app bundle.\n"
                f"- expected: {proto_path}\n"
                "Rebuild/reinstall Atlas so it ships Resources/protos/scene.proto."
            )
        td = tempfile.TemporaryDirectory()
        out_dir = Path(td.name)
        _compile_proto(proto_path, out_dir)
        sys.path.insert(0, str(out_dir))
        scene_pb2 = __import__("scene_pb2")
        scene_pb2_grpc = __import__("scene_pb2_grpc")
        return td, scene_pb2, scene_pb2_grpc


def _try_get_atlas_dir_from_rpc(
    channel: Any, *, timeout_sec: float = 1.0
) -> str | None:
    """Best-effort bootstrap: ask the running Atlas RPC server where it is installed.

    This uses a generic gRPC call with well-known protobuf types, so it does not
    require compiling scene.proto stubs first.
    """
    try:
        rpc = channel.unary_unary(
            "/atlas.rpc.Scene/GetAppLocation",
            request_serializer=empty_pb2.Empty.SerializeToString,
            response_deserializer=wrappers_pb2.StringValue.FromString,
        )
    except Exception:
        return None
    try:
        resp = rpc(empty_pb2.Empty(), timeout=float(timeout_sec))
    except Exception:
        return None
    try:
        val = str(getattr(resp, "value", "") or "").strip()
        return val if val else None
    except Exception:
        return None


def _wait_for_atlas_dir_from_rpc(
    channel: Any,
    *,
    total_wait_sec: float,
    poll_interval_sec: float = 0.5,
) -> str | None:
    """Poll GetAppLocation until the RPC server responds (or a timeout elapses)."""
    deadline = time.time() + max(0.0, float(total_wait_sec))
    while True:
        remaining = deadline - time.time()
        if remaining <= 0.0:
            return None
        timeout = min(DEFAULT_RPC_BOOTSTRAP_TIMEOUT_SEC, max(0.1, remaining))
        val = _try_get_atlas_dir_from_rpc(channel, timeout_sec=timeout)
        if val:
            return val
        time.sleep(max(0.05, float(poll_interval_sec)))


def _resolve_install_dir_for_launch(*, atlas_dir_hint: str | None) -> Path | None:
    """Return an Atlas install dir to launch, if available on disk."""
    if isinstance(atlas_dir_hint, str) and atlas_dir_hint.strip():
        try:
            p = Path(atlas_dir_hint.strip())
            if p.exists():
                return p
        except Exception:
            pass
    for d in default_install_dirs():
        try:
            if d.exists():
                return d
        except Exception:
            continue
    return None


def _launch_atlas(*, atlas_dir: Path) -> None:
    """Launch (or activate) Atlas at the given install dir."""
    system = platform.system()
    if system == "Darwin":
        # LaunchServices is the most reliable way to start a .app bundle.
        if atlas_dir.suffix.lower() != ".app":
            # Some dev builds may return the binary dir; fall back to the binary
            # when the bundle root isn't provided.
            atlas_bin, _ = compute_paths_from_atlas_dir(atlas_dir)
            candidate = atlas_bin if atlas_bin.exists() else atlas_dir
            subprocess.Popen(
                [str(candidate)],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            return
        subprocess.Popen(
            ["open", "-a", str(atlas_dir)],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        return

    atlas_bin, _ = compute_paths_from_atlas_dir(atlas_dir)
    if not atlas_bin.exists():
        raise FileNotFoundError(f"Atlas binary not found at {atlas_bin}")
    subprocess.Popen(
        [str(atlas_bin)],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )


@dataclass(frozen=True)
class TraceVoxelBlock:
    """One raw XYZ region. NumPy is optional and uses ZYX array indexing."""

    origin: tuple[int, int, int]
    size: tuple[int, int, int]
    volume_size: tuple[int, int, int]
    spacing: tuple[float, float, float]
    dtype: str
    data: bytes = field(repr=False)
    # Session-local image ID, channel and time for crops read through TraceVoxels.
    source: tuple[int, int, int] | None = None

    def as_numpy(self):
        """Return a read-only ZYX view of the voxel data."""
        import numpy as np

        return np.frombuffer(self.data, dtype=self.dtype).reshape(self.size[::-1])


def _trace_position(xyz: tuple[float, float, float]) -> dict[str, float]:
    x, y, z = xyz
    return {"x": float(x), "y": float(y), "z": float(z)}


def _inspection_fields(image_id, channel, time, center, radius, slab_radius, window):
    if window is not None:
        low, high = window
        window = {"low": low, "high": high}
    return {
        "source": {"image_id": image_id, "channel": channel, "time": time},
        "center": _trace_position(center),
        "radius": _trace_position(radius),
        "slab_radius": _trace_position(slab_radius),
        "window": window,
    }


def _layer_requests(pb, header, nodes, trial):
    yield pb.TraceLayerRequest(header=header)
    # Even a fully populated node takes at most 42 bytes on the wire.
    # Keep each message below 1 MiB without limiting the complete graph.
    batch_size = 16_384
    for batch in batched(nodes, batch_size):
        yield pb.TraceLayerRequest(
            nodes=[
                {"position": _trace_position(xyz), "parent_index": parent}
                for xyz, parent in batch
            ]
        )
    for batch in batched(trial, batch_size):
        yield pb.TraceLayerRequest(trial=[_trace_position(xyz) for xyz in batch])


def _read_layers(chunk, request, stream, save_layer):
    first = next(stream, None)
    if (
        first is None
        or not first.HasField("header")
        or first != chunk(header=first.header)
    ):
        raise ValueError("Expected TraceInspectLayers header")
    views = first.header
    fields = ("source", "center", "slab_radius", "origin", "size", "spacing", "window")
    if (
        not all(views.HasField(k) for k in fields)
        or views.xy_png
        or views.xz_png
        or views.yz_png
        or views.source != request.source
        or views.center != request.center
        or views.slab_radius != request.slab_radius
        or not -math.inf < views.window.low < views.window.high < math.inf
        or (request.HasField("window") and views.window != request.window)
    ):
        raise ValueError("Invalid TraceInspectLayers metadata")

    for plane in (
        chunk.XY,
        chunk.XY_OVERLAY,
        chunk.XZ,
        chunk.XZ_OVERLAY,
        chunk.YZ,
        chunk.YZ_OVERLAY,
    ):
        png = bytearray()
        total = None
        for part in stream:
            if total is None:
                total = part.total_size
            data = part.data
            if (
                part.HasField("header")
                or part.plane != plane
                or part.offset != len(png)
                or part.total_size != total
                or not data
                or len(png) + len(data) > total
            ):
                raise ValueError("Invalid TraceInspectLayers chunk")
            png.extend(data)
            if len(png) == total:
                break
        else:
            raise ValueError("Incomplete TraceInspectLayers response")
        name = chunk.Plane.Name(plane).lower()
        check_capture_png(
            png, getattr(views.size, name[0]), getattr(views.size, name[1])
        )
        save_layer(name, png)
    # Force gRPC to report a late failure even after the sixth completed PNG.
    if next(stream, None) is not None:
        raise ValueError("Unexpected trailing TraceInspectLayers chunk")
    return views


def _trace_indices(indices: Iterable[int]) -> list[int]:
    values = list(indices)
    if not values or any(i is None or i < 0 for i in values):
        raise ValueError("Expected at least one nonnegative node index")
    if len(set(values)) != len(values):
        raise ValueError("Duplicate node index")
    return values


def export_trace_swc(tree: Any, path: Path | str) -> None:
    """Write a complete TraceGet snapshot to a new file, preserving voxel coordinates."""
    _validate_trace_snapshot(tree)
    with Path(path).open("x", encoding="ascii") as out:
        out.writelines(_trace_swc_lines(tree.nodes))


def trace_swc_text(tree: Any) -> str:
    """Serialize a complete trace in Atlas preorder with one-based SWC IDs."""
    _validate_trace_snapshot(tree)
    return "".join(_trace_swc_lines(tree.nodes))


def _validate_trace_snapshot(tree: Any) -> None:
    nodes = tree.nodes
    if not tree.state.version.revision or len(nodes) != tree.state.node_count:
        raise ValueError("SWC export requires a complete TraceGet snapshot")
    # Atlas traverses each root in preorder. Validate the whole page before
    # creating the file, including links to index zero (distinct from no parent).
    for index, node in enumerate(nodes):
        if node.index != index or not node.point.HasField("position"):
            raise ValueError(f"Missing or out-of-order trace node at index {index}")
        if node.HasField("parent_index") and node.parent_index >= index:
            raise ValueError(f"Invalid parent at trace node {index}")


def _trace_swc_lines(nodes: Any) -> Iterable[str]:
    yield "#id type x y z radius parentID\n"
    for node in nodes:
        parent_id = node.parent_index + 1 if node.HasField("parent_index") else -1
        point = node.point
        pos = point.position
        yield (
            f"{node.index + 1} {point.type} {pos.x} {pos.y} {pos.z} "
            f"{point.radius} {parent_id}\n"
        )


@dataclass
class SceneClient:
    address: str = "localhost:50051"
    atlas_dir: str | None = None
    # When true, validate user-supplied parameter values against the server's
    # JSON Schemas before sending them over RPC.
    strict_schema_validation: bool = True
    launch_if_missing: bool = field(default=True, kw_only=True)
    _tmpdir: Any = None
    _pb2: Any = None
    _pb2_grpc: Any = None
    _channel: Any = None
    _stub: Any = None
    _param_list_cache: dict[int, Any] | None = None
    _jsonschema_validator_cache: dict[str, Any] | None = None
    _camera_param_json_key: str | None = None

    def __post_init__(self):
        # Configure logger (default INFO to stdout) once
        self._logger = logging.getLogger("atlas_agent.rpc")
        if not self._logger.handlers:
            h = logging.StreamHandler()
            fmt = logging.Formatter(
                fmt="%(asctime)s [%(levelname)s] %(name)s: %(message)s",
                datefmt="%H:%M:%S",
            )
            h.setFormatter(fmt)
            self._logger.addHandler(h)
            # Default to WARNING to reduce noise (internal policy; not user-configurable).
            self._logger.setLevel(DEFAULT_RPC_LOG_LEVEL)
            self._logger.propagate = False

        self._channel = grpc.insecure_channel(self.address)

        # Bootstrap atlas_dir from the running app (authoritative).
        detected = _try_get_atlas_dir_from_rpc(
            self._channel, timeout_sec=DEFAULT_RPC_BOOTSTRAP_TIMEOUT_SEC
        )
        if not detected and not self.launch_if_missing:
            self._channel.close()
            raise RuntimeError(f"No running Atlas RPC server at {self.address}")
        if not detected:
            install = _resolve_install_dir_for_launch(atlas_dir_hint=self.atlas_dir)
            if install is None:
                raise RuntimeError(
                    "Atlas RPC server is not reachable and no installed Atlas app was found.\n"
                    f"- rpc_address: {self.address}\n"
                    "- expected install locations: "
                    + ", ".join(str(p) for p in default_install_dirs())
                    + "\n"
                    "Please install Atlas to the default location, or launch Atlas manually, then re-run atlas-agent."
                )
            self._logger.warning(
                "Atlas RPC not reachable at %s; launching Atlas from %s",
                self.address,
                str(install),
            )
            try:
                _launch_atlas(atlas_dir=install)
            except Exception as e:
                raise RuntimeError(
                    "Failed to launch Atlas from the detected install location.\n"
                    f"- install: {install}\n"
                    f"- error: {e}"
                ) from e

            detected = _wait_for_atlas_dir_from_rpc(
                self._channel,
                total_wait_sec=DEFAULT_RPC_BOOTSTRAP_TOTAL_WAIT_SEC,
            )

        if not detected:
            raise RuntimeError(
                "Atlas was launched (or is expected to be running), but the RPC server did not become ready.\n"
                f"- rpc_address: {self.address}\n"
                f"- waited_sec: {DEFAULT_RPC_BOOTSTRAP_TOTAL_WAIT_SEC}\n"
                "Make sure Atlas is running and that the local gRPC scene server is enabled."
            )

        self.atlas_dir = str(detected).strip()

        atlas_dir_path: Path | None = None
        if isinstance(self.atlas_dir, str) and self.atlas_dir.strip():
            try:
                atlas_dir_path = Path(self.atlas_dir.strip())
            except Exception:
                atlas_dir_path = None

        if atlas_dir_path is None:
            raise RuntimeError(
                "Atlas app location could not be resolved from RPC response."
            )

        self._tmpdir, self._pb2, self._pb2_grpc = _load_stubs(atlas_dir_path)
        self._stub = self._pb2_grpc.SceneStub(self._channel)
        self._param_list_cache = {}
        self._jsonschema_validator_cache = {}
        self._camera_param_json_key = None

    def engine_ready(self, *, timeout_sec: float | None = None) -> bool:
        req = self._pb2.Empty()
        kw = {}
        if timeout_sec is not None:
            kw["timeout"] = float(timeout_sec)
        resp = self._stub.EngineReady(req, **kw)
        self._log_rpc("EngineReady", req, resp)
        return bool(resp.ok)

    def get_status(
        self,
        *,
        ids: Iterable[int] | None = None,
        include_all_objects: bool = False,
        timeout_sec: float = 5.0,
    ) -> dict[str, Any]:
        """Return a readiness snapshot from the GUI RPC server.

        Requires Atlas >= the build that implements Scene.GetStatus.
        """

        if self._stub is None or not hasattr(self._stub, "GetStatus"):
            raise RuntimeError("RPC GetStatus is not available in this Atlas build.")
        if self._pb2 is None or not hasattr(self._pb2, "GetStatusRequest"):
            raise RuntimeError(
                "RPC GetStatusRequest is not available in this Atlas build."
            )

        ids_list: list[int] = []
        if ids is not None:
            for v in ids:
                try:
                    ids_list.append(int(v))
                except Exception:
                    continue
        req = self._pb2.GetStatusRequest(
            ids=ids_list,
            include_all_objects=bool(include_all_objects),
        )
        resp = self._stub.GetStatus(req, timeout=float(timeout_sec))
        self._log_rpc("GetStatus", req, resp)
        try:
            return MessageToDict(resp)
        except Exception:
            return {"ok": bool(getattr(resp, "ok", False))}

    def wait_for_objects_ready(
        self,
        ids: Iterable[int],
        *,
        timeout_sec: float = 30.0,
        poll_interval_sec: float = 0.2,
    ) -> dict[str, Any]:
        """Block until object ids are ready for engine-backed RPCs (or timeout).

        This waits for the 3D view/filter binding (not full progressive data load).
        Requires Atlas >= the build that implements Scene.WaitForObjectsReady.
        """

        if self._stub is None or not hasattr(self._stub, "WaitForObjectsReady"):
            raise RuntimeError(
                "RPC WaitForObjectsReady is not available in this Atlas build."
            )
        if self._pb2 is None or not hasattr(self._pb2, "WaitForObjectsReadyRequest"):
            raise RuntimeError(
                "RPC WaitForObjectsReadyRequest is not available in this Atlas build."
            )

        ids_list: list[int] = []
        for v in ids:
            try:
                ids_list.append(int(v))
            except Exception:
                continue
        if not ids_list:
            raise ValueError("ids must contain at least one integer id")

        timeout_ms = max(0, int(float(timeout_sec) * 1000.0))
        poll_ms = max(0, int(float(poll_interval_sec) * 1000.0))
        req = self._pb2.WaitForObjectsReadyRequest(
            ids=ids_list,
            timeout_ms=timeout_ms,
            poll_interval_ms=poll_ms,
        )
        # Client-side RPC timeout must exceed the server-side wait window.
        # Add a small margin so transport jitter doesn't cause false timeouts.
        rpc_timeout = None
        if timeout_sec is not None:
            rpc_timeout = float(timeout_sec) + 10.0
        resp = self._stub.WaitForObjectsReady(req, timeout=rpc_timeout)
        self._log_rpc("WaitForObjectsReady", req, resp)
        try:
            return MessageToDict(resp)
        except Exception:
            return {"ok": bool(getattr(resp, "ok", False))}

    # ---- Task/Job API (async) ----
    def _start_load_task_with_sources(
        self,
        src_list: list[str],
        *,
        network_timeout_sec: float | None = None,
        set_visible: bool = True,
        timeout_sec: float = 5.0,
    ) -> int:
        if self._stub is None or not hasattr(self._stub, "StartLoadTask"):
            raise RuntimeError(
                "RPC StartLoadTask is not available in this Atlas build."
            )
        if self._pb2 is None or not hasattr(self._pb2, "LoadTaskRequest"):
            raise RuntimeError(
                "RPC LoadTaskRequest is not available in this Atlas build."
            )

        if not src_list:
            raise ValueError("src_list must not be empty")

        net_timeout_ms = 0
        if network_timeout_sec is not None:
            net_timeout_ms = max(0, int(float(network_timeout_sec) * 1000.0))

        req = self._pb2.LoadTaskRequest(
            sources=src_list,
            network_timeout_ms=int(net_timeout_ms),
            set_visible=bool(set_visible),
        )
        resp = self._stub.StartLoadTask(req, timeout=float(timeout_sec))
        self._log_rpc("StartLoadTask", req, resp)

        task_id = int(getattr(resp, "task_id", 0) or 0)
        if task_id <= 0:
            err = str(getattr(resp, "error", "") or "").strip()
            raise RuntimeError(f"StartLoadTask failed: {err or 'no task id returned'}")
        return task_id

    def start_load_task(
        self,
        sources: Iterable[str],
        *,
        network_timeout_sec: float | None = None,
        set_visible: bool = True,
        timeout_sec: float = 5.0,
    ) -> int:
        """Start an async load task (supports Neuroglancer precomputed URLs).

        Returns a task id that can be waited on via wait_task().
        """

        if self._stub is None or not hasattr(self._stub, "StartLoadTask"):
            raise RuntimeError(
                "RPC StartLoadTask is not available in this Atlas build."
            )
        if self._pb2 is None or not hasattr(self._pb2, "LoadTaskRequest"):
            raise RuntimeError(
                "RPC LoadTaskRequest is not available in this Atlas build."
            )

        src_list, expand_info = _expand_sources_for_load(sources)
        if not src_list:
            skipped = (
                expand_info.get("skipped_dirs")
                if isinstance(expand_info, dict)
                else None
            )
            if skipped:
                raise ValueError(
                    "sources resolved to an empty set after folder expansion "
                    "(folder load is non-recursive; only regular files are loaded). "
                    f"skipped_dirs={skipped}"
                )
            raise ValueError("sources must contain at least one non-empty string")
        return self._start_load_task_with_sources(
            src_list,
            network_timeout_sec=network_timeout_sec,
            set_visible=set_visible,
            timeout_sec=timeout_sec,
        )

    def get_task_status(
        self, task_id: int, *, timeout_sec: float = 5.0
    ) -> dict[str, Any]:
        if self._stub is None or not hasattr(self._stub, "GetTaskStatus"):
            raise RuntimeError(
                "RPC GetTaskStatus is not available in this Atlas build."
            )
        if self._pb2 is None or not hasattr(self._pb2, "TaskId"):
            raise RuntimeError("RPC TaskId is not available in this Atlas build.")

        req = self._pb2.TaskId(id=int(task_id))
        resp = self._stub.GetTaskStatus(req, timeout=float(timeout_sec))
        self._log_rpc("GetTaskStatus", req, resp)
        try:
            return MessageToDict(resp)
        except Exception:
            return {
                "id": int(getattr(resp, "id", 0) or 0),
                "state": int(getattr(resp, "state", 0) or 0),
            }

    def wait_task(
        self,
        task_id: int,
        *,
        timeout_sec: float = 30.0,
        poll_interval_sec: float = 0.2,
    ) -> dict[str, Any]:
        """Wait for a task to complete (or until timeout).

        Returns a TaskStatus dict; task failures are represented via state=FAILED and an error field.
        """

        if self._stub is None or not hasattr(self._stub, "WaitTask"):
            raise RuntimeError("RPC WaitTask is not available in this Atlas build.")
        if self._pb2 is None or not hasattr(self._pb2, "WaitTaskRequest"):
            raise RuntimeError(
                "RPC WaitTaskRequest is not available in this Atlas build."
            )

        timeout_ms = max(0, int(float(timeout_sec) * 1000.0))
        poll_ms = max(0, int(float(poll_interval_sec) * 1000.0))
        req = self._pb2.WaitTaskRequest(
            task_id=int(task_id),
            timeout_ms=int(timeout_ms),
            poll_interval_ms=int(poll_ms),
        )

        # Client-side RPC timeout must exceed the server-side wait window.
        rpc_timeout = float(timeout_sec) + 10.0
        resp = self._stub.WaitTask(req, timeout=rpc_timeout)
        self._log_rpc("WaitTask", req, resp)
        try:
            return MessageToDict(resp)
        except Exception:
            return {
                "id": int(getattr(resp, "id", 0) or 0),
                "state": int(getattr(resp, "state", 0) or 0),
            }

    def cancel_task(self, task_id: int, *, timeout_sec: float = 5.0) -> bool:
        if self._stub is None or not hasattr(self._stub, "CancelTask"):
            raise RuntimeError("RPC CancelTask is not available in this Atlas build.")
        if self._pb2 is None or not hasattr(self._pb2, "TaskId"):
            raise RuntimeError("RPC TaskId is not available in this Atlas build.")
        req = self._pb2.TaskId(id=int(task_id))
        resp = self._stub.CancelTask(req, timeout=float(timeout_sec))
        self._log_rpc("CancelTask", req, resp)
        return bool(getattr(resp, "ok", False))

    def delete_task(self, task_id: int, *, timeout_sec: float = 5.0) -> bool:
        if self._stub is None or not hasattr(self._stub, "DeleteTask"):
            raise RuntimeError("RPC DeleteTask is not available in this Atlas build.")
        if self._pb2 is None or not hasattr(self._pb2, "TaskId"):
            raise RuntimeError("RPC TaskId is not available in this Atlas build.")
        req = self._pb2.TaskId(id=int(task_id))
        resp = self._stub.DeleteTask(req, timeout=float(timeout_sec))
        self._log_rpc("DeleteTask", req, resp)
        return bool(getattr(resp, "ok", False))

    def load_sources(
        self,
        sources: Iterable[str],
        *,
        network_timeout_sec: float | None = None,
        set_visible: bool = True,
        task_timeout_sec: float = 120.0,
        task_poll_interval_sec: float = 0.2,
        wait_ready: bool = True,
        ready_timeout_sec: float = 30.0,
        ready_poll_interval_sec: float = 0.2,
    ) -> dict[str, Any]:
        """Convenience: load local paths and/or network URLs and optionally wait for readiness.

        Intended orchestration for most agent flows:
          StartLoadTask -> WaitTask -> (optional) WaitForObjectsReady
        """

        expanded_sources, expand_info = _expand_sources_for_load(sources)
        if not expanded_sources:
            skipped = (
                expand_info.get("skipped_dirs")
                if isinstance(expand_info, dict)
                else None
            )
            if skipped:
                raise ValueError(
                    "sources resolved to an empty set after folder expansion "
                    "(folder load is non-recursive; only regular files are loaded). "
                    f"skipped_dirs={skipped}"
                )
            raise ValueError("sources must contain at least one non-empty string")

        task_id = self._start_load_task_with_sources(
            expanded_sources,
            network_timeout_sec=network_timeout_sec,
            set_visible=set_visible,
        )

        status = self.wait_task(
            task_id,
            timeout_sec=float(task_timeout_sec),
            poll_interval_sec=float(task_poll_interval_sec),
        )

        load = {}
        try:
            load = status.get("load") or {}
        except Exception:
            load = {}

        loaded_ids: list[int] = []
        try:
            raw_ids = load.get("loadedIds") or load.get("loaded_ids") or []
            for v in raw_ids:
                loaded_ids.append(int(v))
        except Exception:
            loaded_ids = []

        state = status.get("state")
        state_s = str(state or "")
        state_i: int | None = None
        try:
            state_i = int(state)  # type: ignore[arg-type]
        except Exception:
            state_i = None

        # Heuristic: treat RUNNING/QUEUED as in-progress when WaitTask returns early (timeout).
        in_progress = state_s in (
            "TASK_STATE_QUEUED",
            "TASK_STATE_RUNNING",
        ) or state_i in (1, 2)

        # Overall success policy:
        # - SUCCEEDED => ok
        # - FAILED => ok only if some ids loaded (partial success)
        # - CANCELLED => not ok
        ok = False
        partial = False
        if state_s == "TASK_STATE_SUCCEEDED" or state_i == 3:
            ok = True
        elif state_s == "TASK_STATE_FAILED" or state_i == 4:
            ok = bool(loaded_ids)
            partial = bool(loaded_ids)
        elif state_s == "TASK_STATE_CANCELLED" or state_i == 5:
            ok = False
        elif in_progress:
            ok = False
        else:
            # Unknown/new state: fall back to whether we have any usable ids.
            ok = bool(loaded_ids)
            partial = ok and bool(status.get("error"))

        out: dict[str, Any] = {
            "ok": bool(ok),
            "partial": bool(partial),
            "in_progress": bool(in_progress),
            "task_id": int(task_id),
            "task_status": status,
            "loaded_ids": loaded_ids,
            "source_expansion": expand_info,
        }

        # Readiness orchestration.
        #
        # Normally, server-side loaded_ids includes only the objects created by this load.
        # However, scene (.scene) loads can legitimately return loaded_ids=[]:
        # - A .scene may re-use existing objects already in the document (no "new" ids),
        # - The load task still applies view settings and may open the 3D window.
        #
        # In those cases, prefer the post-load objects snapshot (load.objects) as the
        # readiness target set so downstream bbox/camera/param tools are safe.
        ready_ids: list[int] = []
        if loaded_ids:
            ready_ids = list(loaded_ids)
        else:
            try:
                raw_objs = load.get("objects") or []
            except Exception:
                raw_objs = []
            if isinstance(raw_objs, list):
                seen: set[int] = set()
                for o in raw_objs:
                    if not isinstance(o, dict):
                        continue
                    try:
                        oid = int(o.get("id", 0) or 0)
                    except Exception:
                        continue
                    if oid <= 0 or oid in seen:
                        continue
                    ready_ids.append(oid)
                    seen.add(oid)

        has_scene_source = any(
            str(s or "").lower().endswith(".scene") for s in expanded_sources
        )

        if wait_ready and not in_progress and (ready_ids or has_scene_source):
            # Ensure a 3D view exists so engine-backed readiness checks are meaningful.
            self.ensure_view(require=True)
            out["engine_ready"] = True

            if ready_ids:
                ready = self.wait_for_objects_ready(
                    ready_ids,
                    timeout_sec=float(ready_timeout_sec),
                    poll_interval_sec=float(ready_poll_interval_sec),
                )
                out["ready_ids"] = ready_ids
                out["ready_status"] = ready
                # If the user asked to wait for readiness, fold that into ok.
                out["ok"] = bool(out["ok"]) and bool(ready.get("ok", False))

        return out

    def ensure_view(self, *, require: bool = True) -> bool:
        """Ensure a 3D view (and rendering engine) exists and is ready.

        Notes:
          - Ensure3DWindow is asynchronous on the UI side; EngineReady is the
            authoritative signal that engine-backed RPCs are safe to call.
          - When require=True (default), this raises on timeout so callers do not
            proceed into FAILED_PRECONDITION errors.
        """

        def _is_rpc_unavailable(err: Exception) -> bool:
            # gRPC server down/crashed typically surfaces as UNAVAILABLE + connection refused.
            try:
                if isinstance(err, grpc.RpcError):
                    return err.code() == grpc.StatusCode.UNAVAILABLE
            except Exception:
                pass
            msg = str(err or "").lower()
            return (
                "connection refused" in msg
                or "failed to connect to all addresses" in msg
            )

        def _raise_unavailable(err: Exception) -> None:
            msg = str(err or "").strip()
            raise RuntimeError(
                "Atlas RPC server is unavailable (cannot connect to localhost:50051).\n"
                "This usually means Atlas was closed or crashed.\n"
                f"- error: {msg}"
            )

        # Fast-path: already ready (avoid waking UI)
        try:
            if self.engine_ready(timeout_sec=DEFAULT_ENGINE_READY_RPC_TIMEOUT_SEC):
                return True
        except grpc.RpcError as e:
            if _is_rpc_unavailable(e):
                if require:
                    _raise_unavailable(e)
                return False
            # Fall through to requesting a window + polling readiness.
        except Exception:
            # Fall through to requesting a window + polling readiness.
            pass

        # Ask GUI to ensure a 3D window/canvas exists, then wait for readiness.
        req = self._pb2.Empty()
        try:
            resp = self._stub.Ensure3DWindow(req, timeout=1.0)
            self._log_rpc("Ensure3DWindow", req, resp)
        except grpc.RpcError as e:
            # If the server is down, fail fast rather than waiting for engine readiness.
            self._log_rpc("Ensure3DWindow", req, None, error=e)
            if _is_rpc_unavailable(e):
                if require:
                    _raise_unavailable(e)
                return False
        except Exception as e:
            self._log_rpc("Ensure3DWindow", req, None, error=e)

        deadline = time.time() + float(DEFAULT_ENGINE_READY_TOTAL_WAIT_SEC)
        while time.time() < deadline:
            try:
                if self.engine_ready(timeout_sec=DEFAULT_ENGINE_READY_RPC_TIMEOUT_SEC):
                    return True
            except grpc.RpcError as e:
                if _is_rpc_unavailable(e):
                    if require:
                        _raise_unavailable(e)
                    return False
                # Server may still be initializing, or may be restarting.
            except Exception:
                # Server may still be initializing, or may be restarting.
                pass
            time.sleep(DEFAULT_ENGINE_READY_POLL_INTERVAL_SEC)

        if require:
            raise RuntimeError(
                "3D engine not ready (timed out waiting after Ensure3DWindow).\n"
                f"- waited_sec: {DEFAULT_ENGINE_READY_TOTAL_WAIT_SEC}\n"
                "If Atlas is launching or loading a heavy scene, retry after it becomes responsive."
            )
        return False

    def _log_rpc(
        self,
        name: str,
        req: Any,
        resp: Any | None = None,
        error: Exception | None = None,
    ):
        def _safe(obj):
            try:
                return str(obj)
            except Exception:
                return f"<{type(obj).__name__}>"

        # Avoid spamming on frequent getters unless log level is DEBUG
        noisy = {
            "EngineReady",
            "Ensure3DWindow",
            "ListParams",
            "ListKeys",
            "GetTime",
            "Ping",
        }
        if error is not None:
            self._logger.error("%s req=%s error=%s", name, _safe(req), error)
        else:
            if name in noisy and self._logger.level > logging.DEBUG:
                self._logger.debug("%s ok", name)
            elif self._logger.isEnabledFor(logging.INFO):
                self._logger.info("%s req=%s resp=%s", name, _safe(req), _safe(resp))

    # Basic
    def ping(self) -> bool:
        req = self._pb2.PingRequest()
        resp = self._stub.Ping(req)
        self._log_rpc("Ping", req, resp)
        return bool(resp.ok)

    def get_app_version(self, *, timeout_sec: float = 1.0) -> str | None:
        """Best-effort: return the running Atlas build/version string.

        Returns None when the server does not implement GetAppVersion (older installs)
        or when RPC is unavailable.
        """
        try:
            if self._stub is not None and hasattr(self._stub, "GetAppVersion"):
                resp = self._stub.GetAppVersion(
                    empty_pb2.Empty(), timeout=float(timeout_sec)
                )
                val = str(getattr(resp, "value", "") or "").strip()
                return val if val else None
        except Exception:
            pass

        # Fallback: generic call (does not require compiled stubs).
        try:
            rpc = self._channel.unary_unary(
                "/atlas.rpc.Scene/GetAppVersion",
                request_serializer=empty_pb2.Empty.SerializeToString,
                response_deserializer=wrappers_pb2.StringValue.FromString,
            )
            resp = rpc(empty_pb2.Empty(), timeout=float(timeout_sec))
            val = str(getattr(resp, "value", "") or "").strip()
            return val if val else None
        except grpc.RpcError as e:
            try:
                if e.code() == grpc.StatusCode.UNIMPLEMENTED:
                    return None
            except Exception:
                pass
            return None
        except Exception:
            return None

    # Snapshot current timeline keys for facts/verification
    def timeline_snapshot(self) -> dict:
        """Deprecated in favor of scene_facts(). Left for backward compatibility."""
        return self.scene_facts().get("keys", {})

    def scene_facts(
        self,
        *,
        animation_id: int | None = None,
        include_values: bool = False,
        include_scene_values: bool = True,
    ) -> dict:
        """Return a structured snapshot of the scene for verification/description.

        Shape:
          {
            "objects_list": [{id, type, name, path, visible}, ...],
            "keys": {
              "camera": [times...],
              "objects": { id: { json_key: ([times...] | [ {time, value}? ]) } }
            },
            "scene_values?": { id: { json_key: value, ... }, ... }
          }
        """
        facts: dict[str, Any] = {
            "objects_list": [],
            "keys": {"camera": [], "objects": {}},
        }
        try:
            # Objects list
            objs = self.list_objects()
            for o in getattr(objs, "objects", []):
                facts["objects_list"].append(
                    {
                        "id": int(getattr(o, "id", 0)),
                        "type": getattr(o, "type", ""),
                        "name": getattr(o, "name", ""),
                        "path": getattr(o, "path", ""),
                        "visible": bool(getattr(o, "visible", False)),
                    }
                )
            # Camera keys (optional: only when an animation id is provided)
            if animation_id is not None:
                lr = self.list_keys(
                    animation_id=int(animation_id), target_id=0, include_values=False
                )
                cam_times = [k.time for k in getattr(lr, "keys", [])]
                if cam_times:
                    facts["keys"]["camera"] = sorted(cam_times)
        except Exception:
            pass
        # Objects and per-param keys
        try:
            for o in facts["objects_list"]:
                oid = int(o.get("id", 0))
                try:
                    pl = self.list_params(id=oid)
                except Exception:
                    continue
                obj_map: dict[str, list[float]] = {}
                for p in getattr(pl, "params", []):
                    jk = getattr(p, "json_key", "")
                    if not jk:
                        continue
                    if animation_id is None:
                        continue
                    try:
                        lr = self.list_keys(
                            animation_id=int(animation_id),
                            target_id=int(oid),
                            json_key=str(jk),
                            include_values=bool(include_values),
                        )
                        if include_values:
                            entries = []
                            for k in getattr(lr, "keys", []) or []:
                                try:
                                    vj = getattr(k, "value_json", "") or ""
                                    val = json.loads(vj) if vj else None
                                except Exception:
                                    val = None
                                entries.append(
                                    {
                                        "time": float(getattr(k, "time", 0.0)),
                                        **({"value": val} if val is not None else {}),
                                    }
                                )
                            if entries:
                                # Sort by time
                                obj_map[jk] = sorted(
                                    entries, key=lambda e: e.get("time", 0.0)
                                )
                        else:
                            times = [k.time for k in getattr(lr, "keys", [])]
                            if times:
                                obj_map[jk] = sorted(times)
                    except Exception:
                        continue
                if obj_map:
                    facts["keys"]["objects"][str(oid)] = obj_map
        except Exception:
            pass
        # Optional: include current scene values for key engine scopes and objects (all params)
        if include_scene_values:
            try:
                sv: dict[str, dict[str, Any]] = {}
                # Engine scopes (stateless): 0=camera, 1=background, 2=axis, 3=global
                for scope_id in (0, 1, 2, 3):
                    try:
                        vals = self.get_param_values(id=int(scope_id), json_keys=[])
                        sv[str(scope_id)] = vals
                    except Exception:
                        continue
                for o in facts.get("objects_list", []) or []:
                    oid = int(o.get("id", 0))
                    try:
                        # When json_keys omitted, GetParamValues returns all values for the id
                        vals = self.get_param_values(id=oid, json_keys=[])
                        sv[str(oid)] = vals
                    except Exception:
                        continue
                facts["scene_values"] = sv
            except Exception:
                pass
        return facts

    def scene_facts_compact(
        self,
        *,
        animation_id: int | None = None,
        key_targets: dict[int, list[str]] | None = None,
        include_key_values: bool = False,
        scene_value_targets: dict[int, list[str]] | None = None,
        include_objects: bool = True,
        include_camera_key_times: bool = True,
    ) -> dict:
        """Return a compact facts snapshot suitable for LLM grounding.

        Unlike scene_facts(), this does NOT enumerate every parameter of every
        object. Callers must provide explicit targets.

        Returns:
          {
            "objects_list": [{id,type,name,path,visible}, ...]  (optional)
            "keys": {
              "camera": [times...],
              "objects": { "<id>": { "<json_key>": ([times...] | [{time,value}...]) } }
            },
            "scene_values": { "<id>": { "<json_key>": value, ... }, ... } (optional)
          }
        """
        facts: dict[str, Any] = {
            "objects_list": [],
            "keys": {"camera": [], "objects": {}},
        }

        if include_objects:
            try:
                objs = self.list_objects()
                for o in getattr(objs, "objects", []):
                    facts["objects_list"].append(
                        {
                            "id": int(getattr(o, "id", 0)),
                            "type": getattr(o, "type", ""),
                            "name": getattr(o, "name", ""),
                            "path": getattr(o, "path", ""),
                            "visible": bool(getattr(o, "visible", False)),
                        }
                    )
            except Exception:
                pass

        if include_camera_key_times and animation_id is not None:
            try:
                lr = self.list_keys(
                    animation_id=int(animation_id), target_id=0, include_values=False
                )
                cam_times = [
                    float(getattr(k, "time", 0.0)) for k in getattr(lr, "keys", [])
                ]
                if cam_times:
                    facts["keys"]["camera"] = sorted(cam_times)
            except Exception:
                pass

        if key_targets:
            for oid, json_keys in key_targets.items():
                try:
                    oid_int = int(oid)
                except Exception:
                    continue
                if oid_int <= 0:
                    continue
                for jk in json_keys or []:
                    if not isinstance(jk, str) or not jk:
                        continue
                    if animation_id is None:
                        continue
                    try:
                        lr = self.list_keys(
                            animation_id=int(animation_id),
                            target_id=int(oid_int),
                            json_key=str(jk),
                            include_values=bool(include_key_values),
                        )
                        if include_key_values:
                            entries = []
                            for k in getattr(lr, "keys", []) or []:
                                try:
                                    vj = getattr(k, "value_json", "") or ""
                                    val = json.loads(vj) if vj else None
                                except Exception:
                                    val = None
                                ent: dict[str, Any] = {
                                    "time": float(getattr(k, "time", 0.0))
                                }
                                if val is not None:
                                    ent["value"] = val
                                entries.append(ent)
                            if entries:
                                facts["keys"]["objects"].setdefault(str(oid_int), {})[
                                    jk
                                ] = sorted(
                                    entries, key=lambda e: float(e.get("time", 0.0))
                                )
                        else:
                            times = [
                                float(getattr(k, "time", 0.0))
                                for k in getattr(lr, "keys", [])
                            ]
                            if times:
                                facts["keys"]["objects"].setdefault(str(oid_int), {})[
                                    jk
                                ] = sorted(times)
                    except Exception:
                        continue

        if scene_value_targets:
            sv: dict[str, dict[str, Any]] = {}
            for oid, json_keys in scene_value_targets.items():
                try:
                    oid_int = int(oid)
                except Exception:
                    continue
                keys = [k for k in (json_keys or []) if isinstance(k, str) and k]
                if not keys:
                    continue
                try:
                    sv[str(oid_int)] = self.get_param_values(id=oid_int, json_keys=keys)
                except Exception:
                    continue
            if sv:
                facts["scene_values"] = sv

        return facts

    def list_objects(self):
        req = self._pb2.Empty()
        resp = self._stub.ListObjects(req)
        self._log_rpc("ListObjects", req, resp)
        return resp

    # Live tracing uses raw protos to preserve optional index presence and
    # opaque revisions. Propagate gRPC errors without retrying edits.
    def _trace_rpc(self, name: str, timeout_sec: float, **fields: Any) -> Any:
        rpc = getattr(self._stub, name, None)
        if rpc is None:
            raise RuntimeError(f"{name} is not supported by this Atlas version")
        # Read-only evaluation and preview share a wire request, as do
        # detach and delete. Resolve the request from the running service.
        scene = self._pb2.DESCRIPTOR.services_by_name["Scene"]
        req = getattr(self._pb2, scene.methods_by_name[name].input_type.name)(**fields)
        for key in ("version", "donor_version"):
            if key in fields:
                version = getattr(req, key)
                if not version.tree_id or not version.revision:
                    raise ValueError(f"{name} requires a tree ID and revision")
        resp = rpc(req, timeout=timeout_sec)
        # Both requests and replies can contain image coordinates and branch geometry.
        self._logger.debug("%s ok", name)
        return resp

    def trace_capture(
        self,
        *,
        image_id: int,
        width: int,
        height: int,
        channel: int = 0,
        time: int = 0,
        path: Path | str | None = None,
        overwrite: bool = False,
        timeout_sec: float = DEFAULT_SCREENSHOT_RPC_TIMEOUT_SEC,
    ) -> Any:
        """Capture the 3D view and return a TraceFrame for picking on the saved image."""
        self.ensure_view()
        return self._trace_rpc(
            "TraceCapture",
            timeout_sec,
            source={"image_id": image_id, "channel": channel, "time": time},
            width=width,
            height=height,
            path=str(path) if path is not None else "",
            overwrite=overwrite,
        )

    def trace_pick(
        self,
        *,
        frame: Any,
        x: int,
        y: int,
        threshold: float = 0,
        timeout_sec: float = DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC,
    ) -> Any:
        """Probe a zero-based pixel from the top left of a TraceFrame.

        A ray missing the volume has neither start nor end in the returned TracePeaks.
        """
        if not frame.frame_id:
            raise ValueError("TracePick requires a captured frame ID")
        return self._trace_rpc(
            "TracePick",
            timeout_sec,
            source=frame.source,
            frame_id=frame.frame_id,
            x=x,
            y=y,
            threshold=threshold,
        )

    def trace_inspect(
        self,
        *,
        image_id: int,
        center: tuple[int, int, int],
        radius: tuple[int, int, int],
        slab_radius: tuple[int, int, int] = (0, 0, 0),
        window: tuple[float, float] | None = None,
        proposal: Any | None = None,
        channel: int = 0,
        time: int = 0,
        timeout_sec: float = DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC,
    ) -> Any:
        """Return aligned XY, XZ and YZ PNGs around one source voxel.

        Radii are in whole voxels along X, Y and Z. The default shows three
        single slices. A nonzero slab radius projects along the omitted axis.
        Supply (low, high) to fix the intensity range across inspections.
        Pass a pending proposal to draw its centerline within each slab.
        """
        overlay = {}
        if proposal is not None:
            if not proposal.proposal_id:
                raise ValueError("A tracing overlay requires a proposal ID")
            overlay["proposal_id"] = proposal.proposal_id
            if proposal.HasField("version"):
                overlay["preview_version"] = proposal.version
        return self._trace_rpc(
            "TraceInspect",
            timeout_sec,
            **_inspection_fields(
                image_id, channel, time, center, radius, slab_radius, window
            ),
            **overlay,
        )

    def trace_inspect_layers(
        self,
        *,
        image_id: int,
        center: tuple[int, int, int],
        radius: tuple[int, int, int],
        save_layer: Callable[[str, bytearray], Any],
        nodes: Iterable[tuple[tuple[float, float, float], int | None]] = (),
        trial: Iterable[tuple[float, float, float]] = (),
        slab_radius: tuple[int, int, int] = (0, 0, 0),
        window: tuple[float, float] | None = None,
        channel: int = 0,
        time: int = 0,
        timeout_sec: float | None = None,
    ) -> Any:
        """Project base-voxel geometry and return the native inspection metadata.

        Each node pairs XYZ with its earlier parent index or None. Stage the
        PNGs (xy, xy_overlay, xz, xz_overlay, yz, yz_overlay) in save_layer.
        Discard all staged data if the call fails, even after the last PNG.
        """
        rpc = getattr(self._stub, "TraceInspectLayers", None)
        unsupported = "TraceInspectLayers requires a newer Atlas scene server"
        if rpc is None:
            raise RuntimeError(unsupported)
        header = self._pb2.TraceInspectRequest(
            **_inspection_fields(
                image_id, channel, time, center, radius, slab_radius, window
            )
        )
        requests = _layer_requests(self._pb2, header, nodes, trial)
        try:
            stream = iter(rpc(requests, timeout=timeout_sec))
            views = _read_layers(self._pb2.TraceLayerChunk, header, stream, save_layer)
        except grpc.RpcError as exc:
            if exc.code() == grpc.StatusCode.UNIMPLEMENTED:
                raise RuntimeError(unsupported) from exc
            raise
        self._logger.debug("%s ok", "TraceInspectLayers")
        return views

    def trace_voxels(
        self,
        *,
        image_id: int,
        origin: tuple[int, int, int],
        size: tuple[int, int, int],
        channel: int = 0,
        time: int = 0,
        timeout_sec: float = DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC,
    ) -> TraceVoxelBlock:
        """Read one in-bounds, base-level box in XYZ, without a display window.

        The server streams chunks from a single source snapshot. The entire
        requested box must fit in the calling process.
        """
        rpc = getattr(self._stub, "TraceVoxels", None)
        if rpc is None:
            raise RuntimeError("TraceVoxels is not supported by this Atlas version")
        req = self._pb2.TraceVoxelsRequest(
            source={"image_id": image_id, "channel": channel, "time": time},
            origin=_trace_position(origin),
            size=_trace_position(size),
        )
        chunk = self._pb2.TraceVoxelChunk
        formats = {
            chunk.U8: ("u1", 1),
            chunk.U16: ("<u2", 2),
            chunk.F32: ("<f4", 4),
            chunk.F64: ("<f8", 8),
        }
        stream = iter(rpc(req, timeout=timeout_sec))
        first = next(stream, None)
        if first is None:
            raise ValueError("Incomplete TraceVoxels response")
        if first.scalar not in formats:
            raise ValueError("Unknown TraceVoxels scalar type")
        dtype, width = formats[first.scalar]
        expected = int(req.size.x) * int(req.size.y) * int(req.size.z) * width
        parts = []
        received = 0
        for part in chain((first,), stream):
            if (
                part.scalar != first.scalar
                or part.spacing != first.spacing
                or part.volume_size != first.volume_size
            ):
                raise ValueError("TraceVoxels metadata changed during the read")
            data = part.data
            received += len(data)
            if not data or len(data) % width or received > expected:
                raise ValueError("Invalid TraceVoxels chunk length")
            parts.append(data)
        if received != expected:
            raise ValueError("Incomplete TraceVoxels response")
        volume = first.volume_size
        spacing = first.spacing
        self._logger.debug("TraceVoxels ok (%d bytes, %s)", received, dtype)
        return TraceVoxelBlock(
            origin=(int(req.origin.x), int(req.origin.y), int(req.origin.z)),
            size=(int(req.size.x), int(req.size.y), int(req.size.z)),
            volume_size=(int(volume.x), int(volume.y), int(volume.z)),
            spacing=(spacing.x, spacing.y, spacing.z),
            dtype=dtype,
            data=b"".join(parts),
            source=(req.source.image_id, req.source.channel, req.source.time),
        )

    def trace_probe(
        self,
        *,
        image_id: int,
        start: tuple[float, float, float],
        end: tuple[float, float, float],
        threshold: float,
        channel: int = 0,
        time: int = 0,
        timeout_sec: float = DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC,
    ) -> Any:
        """Return TracePeaks along a segment in base voxels."""
        return self._trace_rpc(
            "TraceProbe",
            timeout_sec,
            source={"image_id": image_id, "channel": channel, "time": time},
            start=_trace_position(start),
            end=_trace_position(end),
            threshold=threshold,
        )

    def trace_create(
        self,
        *,
        image_id: int,
        soma: tuple[float, float, float],
        radius: float,
        channel: int = 0,
        time: int = 0,
        timeout_sec: float = DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC,
    ) -> Any:
        """Create an SWC at the soma in base voxels and return its TraceState."""
        return self._trace_rpc(
            "TraceCreate",
            timeout_sec,
            source={"image_id": image_id, "channel": channel, "time": time},
            soma=_trace_position(soma),
            radius=radius,
        )

    def trace_duplicate(
        self,
        *,
        version: Any,
        timeout_sec: float = DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC,
    ) -> Any:
        """Copy this tree revision to an independent unsaved SWC and return its state."""
        return self._trace_rpc("TraceDuplicate", timeout_sec, version=version)

    def trace_get(
        self,
        *,
        tree_id: int,
        expected_revision: str = "",
        offset: int = 0,
        limit: int = 0,
        timeout_sec: float = DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC,
    ) -> Any:
        """Return a TraceTree. Pin later pages to the first page's state.version.revision."""
        if offset and not expected_revision:
            raise ValueError("TraceGet requires expected_revision for a nonzero offset")
        return self._trace_rpc(
            "TraceGet",
            timeout_sec,
            tree_id=tree_id,
            expected_revision=expected_revision,
            offset=offset,
            limit=limit,
        )

    def trace_seed_preview(
        self,
        *,
        image_id: int,
        seed: tuple[float, float, float],
        version: Any | None = None,
        seed_radius: float | None = None,
        fit_scale: float | None = None,
        seed_relative: bool = False,
        z_to_xy_ratio: float | None = None,
        dense_output: bool = False,
        fit_only: bool = False,
        evaluate_only: bool = False,
        channel: int = 0,
        time: int = 0,
        timeout_sec: float = DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC,
    ) -> Any:
        """Preview one seed. See trace_seed_previews for both read-only modes."""
        return self.trace_seed_previews(
            image_id=image_id,
            seeds=[seed],
            version=version,
            seed_radius=seed_radius,
            fit_scale=fit_scale,
            seed_relative=seed_relative,
            z_to_xy_ratio=z_to_xy_ratio,
            dense_output=dense_output,
            fit_only=fit_only,
            evaluate_only=evaluate_only,
            channel=channel,
            time=time,
            timeout_sec=timeout_sec,
        )[0]

    def trace_seed_previews(
        self,
        *,
        image_id: int,
        seeds: Iterable[tuple[float, float, float]],
        version: Any | None = None,
        seed_radius: float | None = None,
        fit_scale: float | None = None,
        seed_relative: bool = False,
        z_to_xy_ratio: float | None = None,
        dense_output: bool = False,
        fit_only: bool = False,
        evaluate_only: bool = False,
        channel: int = 0,
        time: int = 0,
        timeout_sec: float = DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC,
    ) -> Sequence[Any]:
        """Return one independent TraceProposal per seed, in input order.

        Omit version for a new tree or supply the host's TraceVersion. The
        optional seed_radius is a shared starting radius in XY voxels. Use
        dense_output to keep native samples. Rejected candidates retain their
        diagnostics and have no proposal ID. For independent fits, fit_scale
        sets the number of native XY voxels per model unit. The server reports
        center and radius in the original voxel coordinates at every scale.
        Set seed_relative to fit a new branch near the seed's integer voxel
        anchor. This reduces sensitivity to the choice of crop origin.

        Use fit_only to compare seed fits without growing branches or replacing
        pending proposals. Use evaluate_only to grow full paths without
        replacing pending proposals. Neither mode issues a proposal ID.
        """
        if fit_only and (version is not None or dense_output or evaluate_only):
            raise ValueError(
                "fit_only cannot be combined with version, dense_output or evaluate_only"
            )
        positions = [_trace_position(seed) for seed in seeds]
        if not positions:
            raise ValueError("TraceSeedPreview requires at least one seed")
        options = {"version": version} if version is not None else {}
        if seed_relative:
            if version is not None:
                raise ValueError(
                    "seed_relative requires an independent seed without a host"
                )
            if (
                "seed_relative"
                not in self._pb2.TraceSeedPreviewRequest.DESCRIPTOR.fields_by_name
            ):
                raise RuntimeError("This Atlas version does not support seed_relative")
            options["seed_relative"] = True
        if fit_scale is not None:
            if version is not None and fit_scale != 1:
                raise ValueError(
                    "fit_scale requires an independent seed without a host"
                )
            if (
                "fit_scale"
                not in self._pb2.TraceSeedPreviewRequest.DESCRIPTOR.fields_by_name
            ):
                raise RuntimeError("This Atlas version does not support fit_scale")
            options["fit_scale"] = fit_scale
        if fit_only:
            options["fit_only"] = True
        method = "TraceEvaluateSeeds" if evaluate_only else "TraceSeedPreview"
        batch = self._trace_rpc(
            method,
            timeout_sec,
            source={"image_id": image_id, "channel": channel, "time": time},
            seeds=positions,
            seed_radius=seed_radius,
            z_to_xy_ratio=z_to_xy_ratio,
            dense_output=dense_output,
            **options,
        )
        if len(batch.candidates) != len(positions):
            raise RuntimeError(f"{method} expected one candidate per seed")
        if fit_scale is not None and any(
            trial.seed_fit.fit_scale != fit_scale for trial in batch.candidates
        ):
            raise RuntimeError(f"{method} did not confirm the requested fit_scale")
        if seed_relative and any(
            not trial.seed_fit.seed_relative for trial in batch.candidates
        ):
            raise RuntimeError(
                f"{method} did not confirm the requested seed_relative frame"
            )
        return batch.candidates

    def trace_preview(
        self,
        *,
        version: Any,
        image_id: int,
        parent_index: int,
        target: tuple[float, float, float],
        radius: float,
        method: str,
        via: Sequence[tuple[float, float, float]] = (),
        z_to_xy_ratio: float | None = None,
        evaluate_only: bool = False,
        channel: int = 0,
        time: int = 0,
        timeout_sec: float = DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC,
    ) -> Any:
        """Preview a plain, smart or smart_pinned extension at parent_index.

        smart_pinned preserves ordered via points and the final target XYZ
        through smoothing and resampling. The tracer still estimates radii.
        With evaluate_only, return the path without a proposal ID and leave
        pending proposals untouched.
        """
        if parent_index is None:
            raise ValueError("TracePreview requires a parent_index")
        method = method.upper()
        if method not in ("PLAIN", "SMART", "SMART_PINNED"):
            raise ValueError("TracePreview method must be plain, smart or smart_pinned")
        if method == "SMART_PINNED" and not hasattr(
            self._pb2.TracePreviewRequest, method
        ):
            raise RuntimeError("SMART_PINNED is not supported by this Atlas version")
        destination = _trace_position(target)
        if len(via):
            if method != "SMART_PINNED":
                raise ValueError("Intermediate landmarks require smart_pinned")
            if (
                "landmarks"
                not in self._pb2.TracePreviewRequest.DESCRIPTOR.fields_by_name
            ):
                raise RuntimeError("Multiple landmarks require a newer Atlas version")
            # Omit the legacy target so an old server cannot silently skip the route.
            route = {"landmarks": [*map(_trace_position, via), destination]}
        else:
            route = {"target": destination}
        return self._trace_rpc(
            "TraceEvaluate" if evaluate_only else "TracePreview",
            timeout_sec,
            version=version,
            source={"image_id": image_id, "channel": channel, "time": time},
            parent_index=parent_index,
            **route,
            radius=radius,
            method=method,
            z_to_xy_ratio=z_to_xy_ratio,
        )

    def trace_commit(
        self,
        *,
        proposal: Any,
        allow_disconnected: bool = False,
        timeout_sec: float = DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC,
    ) -> Any:
        """Commit a TraceProposal and return the resulting TraceState.

        Set allow_disconnected to accept a separate root on an existing host.
        """
        if not proposal.proposal_id:
            raise ValueError("TraceCommit requires a proposal ID")
        has_host = proposal.HasField("version")
        # Older Atlas builds expose only versioned extensions.
        is_seed = hasattr(proposal, "seed_source") and proposal.HasField("seed_source")
        if allow_disconnected and not (has_host and is_seed):
            raise ValueError("allow_disconnected requires a host seed proposal")
        if has_host:
            target = {"version": proposal.version}
            if allow_disconnected:
                target["allow_disconnected"] = True
        elif is_seed:
            target = {"new_tree_source": proposal.seed_source}
        else:
            raise ValueError("TraceCommit requires a version or seed source")
        return self._trace_rpc(
            "TraceCommit",
            timeout_sec,
            proposal_id=proposal.proposal_id,
            **target,
        )

    def trace_reroot(
        self,
        *,
        version: Any,
        node_index: int,
        timeout_sec: float = DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC,
    ) -> Any:
        """Make node_index the root of its component without moving any nodes."""
        if node_index is None:
            raise ValueError("TraceReroot requires a node_index")
        return self._trace_rpc(
            "TraceReroot", timeout_sec, version=version, node_index=node_index
        )

    def trace_connect(
        self,
        *,
        version: Any,
        parent_index: int,
        child_index: int,
        timeout_sec: float = DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC,
    ) -> Any:
        """Join two components of one SWC with a single edge.

        Reroot the child component at child_index and attach it to parent_index,
        preserving the parent component's root.
        """
        if parent_index is None or child_index is None:
            raise ValueError("TraceConnect requires parent_index and child_index")
        return self._trace_rpc(
            "TraceConnect",
            timeout_sec,
            version=version,
            parent_index=parent_index,
            child_index=child_index,
        )

    def trace_copy_branch(
        self,
        *,
        version: Any,
        parent_index: int,
        donor_version: Any,
        root_index: int,
        timeout_sec: float = DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC,
    ) -> Any:
        """Append the donor node and all its descendants to the destination parent.

        Confirm the coordinate frame and the direction of the donor branch first.
        The donor SWC is unchanged. The new revision belongs to the destination.
        """
        if root_index is None or parent_index is None or donor_version is None:
            raise ValueError("Specify donor_version, root_index and parent_index")
        return self._trace_rpc(
            "TraceCopyBranch",
            timeout_sec,
            version=version,
            parent_index=parent_index,
            donor_version=donor_version,
            root_index=root_index,
        )

    def trace_append_nodes(
        self,
        *,
        version: Any,
        nodes: Iterable[dict[str, Any]],
        timeout_sec: float = DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC,
    ) -> Any:
        """Attach reviewed points as one undoable edit, without refitting.

        Each node needs position (XYZ), radius, and either parent_index in
        the given revision or batch_parent_index in the preceding entries
        of this batch. Type defaults to 0. Read the tree again after editing.
        """
        batch = []
        for node in nodes:
            fields = dict(node)
            if ("parent_index" in fields) == ("batch_parent_index" in fields):
                raise ValueError("Specify exactly one existing or batch parent")
            if (
                "position" not in fields
                or "radius" not in fields
                or any(value is None for value in fields.values())
            ):
                raise ValueError("Each new node needs a parent, position and radius")
            fields["position"] = _trace_position(fields["position"])
            batch.append(fields)
        if not batch:
            raise ValueError("Specify at least one new node")
        return self._trace_rpc(
            "TraceAppendNodes", timeout_sec, version=version, nodes=batch
        )

    def trace_update_nodes(
        self,
        *,
        version: Any,
        updates: Iterable[dict[str, Any]],
        timeout_sec: float = DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC,
    ) -> Any:
        """Edit nodes together. Each update needs index and one or more of
        position (an XYZ triple), radius and type. Omitted fields stay unchanged.
        """
        batch = []
        for update in updates:
            fields = dict(update)
            if fields.get("index") is None:
                raise ValueError("Each node update requires an index")
            if len(fields) == 1 or any(value is None for value in fields.values()):
                raise ValueError("Specify position, radius or type for each node")
            if "position" in fields:
                fields["position"] = _trace_position(fields["position"])
            batch.append(fields)
        _trace_indices(item["index"] for item in batch)
        return self._trace_rpc(
            "TraceUpdateNodes", timeout_sec, version=version, updates=batch
        )

    def trace_detach(
        self,
        *,
        version: Any,
        indices: Iterable[int],
        timeout_sec: float = DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC,
    ) -> Any:
        """Cut the parent edge of each listed node, keeping its subtree intact."""
        return self._trace_rpc(
            "TraceDetach", timeout_sec, version=version, indices=_trace_indices(indices)
        )

    def trace_delete(
        self,
        *,
        version: Any,
        indices: Iterable[int],
        timeout_sec: float = DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC,
    ) -> Any:
        """Delete only the listed nodes in one undoable edit."""
        return self._trace_rpc(
            "TraceDelete", timeout_sec, version=version, indices=_trace_indices(indices)
        )

    def trace_history(
        self,
        *,
        version: Any,
        action: str,
        timeout_sec: float = DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC,
    ) -> Any:
        """Undo or redo one step at the given TraceVersion and return the new TraceState."""
        if action.upper() not in ("UNDO", "REDO"):
            raise ValueError("TraceHistory action must be undo or redo")
        return self._trace_rpc(
            "TraceHistory", timeout_sec, version=version, action=action.upper()
        )

    def bbox(
        self, *, ids: list[int] | None = None, after_clipping: bool = False
    ) -> dict[str, Any]:
        """Compute a world-space bounding box for the given ids.

        This requires the 3D rendering engine. The client will ensure the 3D view
        exists before calling the RPC.

        Returns:
          {
            "ok": bool,
            "min": [x,y,z],
            "max": [x,y,z],
            "center": [x,y,z],
            "size": [x,y,z],
            "error"?: str
          }
        """

        # BBox is implemented in the engine; ensure the 3D window/engine exists.
        if not self.ensure_view(require=False):
            return {"ok": False, "error": "engine not ready"}

        req = self._pb2.BBoxRequest(
            ids=[int(i) for i in (ids or [])], after_clipping=bool(after_clipping)
        )
        try:
            resp = self._stub.BBox(
                req, timeout=float(DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC)
            )
        except Exception as e:
            self._log_rpc("BBox", req, None, error=e)
            msg = str(e)
            try:
                msg = e.details()  # type: ignore[attr-defined]
            except Exception:
                pass
            return {"ok": False, "error": msg}
        self._log_rpc("BBox", req, resp)
        b = resp.bbox
        return {
            "ok": True,
            "min": [b.min.x, b.min.y, b.min.z],
            "max": [b.max.x, b.max.y, b.max.z],
            "center": [b.center.x, b.center.y, b.center.z],
            "size": [b.size.x, b.size.y, b.size.z],
        }

    # Animation/timeline
    def ensure_animation(self, *, create_new: bool = False, name: str | None = None):
        """Ensure an Animation3D exists and return its id.

        Returns the raw EnsureAnimationResponse proto:
          - ok (bool)
          - animation_id (uint64)
          - created (bool)
          - error (string)
        """
        # Ensure the rendering engine exists (open 3D view if necessary).
        self.ensure_view()
        req = self._pb2.EnsureAnimationRequest(
            create_new=bool(create_new), name=str(name or "")
        )
        resp = self._stub.EnsureAnimation(req)
        self._log_rpc("EnsureAnimation", req, resp)
        return resp

    def set_duration(self, *, animation_id: int, seconds: float) -> bool:
        req = self._pb2.SetDurationRequest(
            animation_id=int(animation_id), duration=float(seconds)
        )
        resp = self._stub.SetDuration(req)
        self._log_rpc("SetDuration", req, resp)
        return resp.ok

    def set_time(
        self, *, animation_id: int, seconds: float, cancel_rendering: bool = False
    ) -> bool:
        req = self._pb2.SetTimeRequest(
            animation_id=int(animation_id),
            seconds=float(seconds),
            cancel_rendering=cancel_rendering,
        )
        resp = self._stub.SetTime(req)
        self._log_rpc("SetTime", req, resp)
        return resp.ok

    def add_key_frame(
        self, *, animation_id: int, time: float, cancel_rendering: bool = True
    ) -> bool:
        """Capture a full-scene keyframe at the given time (UI 'Save Key Frame' parity).

        This snapshots the current scene state into the animation timeline for all
        parameters (including camera), so playback does not fall back to scene values.
        """
        self.ensure_view()
        if not hasattr(self._stub, "AddKeyFrame"):
            raise RuntimeError("AddKeyFrame is not supported by this Atlas version")
        req = self._pb2.AddKeyFrameRequest(
            animation_id=int(animation_id),
            time=float(time),
            cancel_rendering=bool(cancel_rendering),
        )
        resp = self._stub.AddKeyFrame(
            req, timeout=float(DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC)
        )
        self._log_rpc("AddKeyFrame", req, resp)
        return resp.ok

    def save_animation(self, *, animation_id: int, path: Path) -> bool:
        req = self._pb2.SaveAnimationRequest(
            animation_id=int(animation_id), path=str(path)
        )
        resp = self._stub.SaveAnimation(req)
        self._log_rpc("SaveAnimation", req, resp)
        return resp.ok

    # Camera helpers
    def camera_fit(
        self,
        ids: Optional[list[int]] = None,
        all: bool = False,
        after_clipping: bool = False,
        min_radius: float = 0.0,
    ) -> list[dict]:
        self.ensure_view()
        req = self._pb2.CameraFitRequest(
            ids=ids or [], all=all, after_clipping=after_clipping, min_radius=min_radius
        )
        resp = self._stub.CameraFit(
            req, timeout=float(DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC)
        )
        self._log_rpc("CameraFit", req, resp)
        return [MessageToDict(v) for v in resp.values]

    def camera_get(self) -> dict:
        """Return the current engine camera as a typed value (no key writes)."""
        self.ensure_view()
        if not hasattr(self._stub, "CameraGet"):
            raise RuntimeError("CameraGet is not supported by this Atlas version")
        req = empty_pb2.Empty()
        resp = self._stub.CameraGet(
            req, timeout=float(DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC)
        )
        self._log_rpc("CameraGet", req, resp)
        vals = [MessageToDict(v) for v in getattr(resp, "values", [])]
        return vals[0] if vals else {}

    def camera_orbit(
        self, ids: Optional[list[int]] = None, axis: str = "y", degrees: float = 360.0
    ) -> list[dict]:
        self.ensure_view()
        req = self._pb2.CameraOrbitSuggestRequest(
            ids=ids or [], axis=axis, degrees=float(degrees)
        )
        resp = self._stub.CameraOrbitSuggest(
            req, timeout=float(DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC)
        )
        self._log_rpc("CameraOrbitSuggest", req, resp)
        return [MessageToDict(v) for v in resp.values]

    def camera_dolly(
        self,
        ids: Optional[list[int]] = None,
        start_dist: float = 0.0,
        end_dist: float = 0.0,
    ) -> list[dict]:
        self.ensure_view()
        req = self._pb2.CameraDollySuggestRequest(
            ids=ids or [], start_dist=start_dist, end_dist=end_dist
        )
        resp = self._stub.CameraDollySuggest(
            req, timeout=float(DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC)
        )
        self._log_rpc("CameraDollySuggest", req, resp)
        return [MessageToDict(v) for v in resp.values]

    # Camera operators (UI parity)
    def camera_focus(
        self,
        ids: Optional[list[int]] = None,
        after_clipping: bool = True,
        min_radius: float = 0.0,
    ) -> dict:
        self.ensure_view()
        req = self._pb2.CameraFocusRequest(
            ids=ids or [],
            after_clipping=bool(after_clipping),
            min_radius=float(min_radius),
        )
        resp = self._stub.CameraFocus(
            req, timeout=float(DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC)
        )
        self._log_rpc("CameraFocus", req, resp)
        vals = [MessageToDict(v) for v in resp.values]
        return vals[0] if vals else {}

    def camera_point_to(
        self, ids: Optional[list[int]] = None, after_clipping: bool = True
    ) -> dict:
        self.ensure_view()
        req = self._pb2.CameraPointToRequest(
            ids=ids or [], after_clipping=bool(after_clipping)
        )
        resp = self._stub.CameraPointTo(
            req, timeout=float(DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC)
        )
        self._log_rpc("CameraPointTo", req, resp)
        vals = [MessageToDict(v) for v in resp.values]
        return vals[0] if vals else {}

    def camera_rotate(
        self, op: str, degrees: float = 90.0, *, base_value: dict
    ) -> dict:
        self.ensure_view()
        if not isinstance(base_value, dict) or not base_value:
            raise ValueError(
                "camera_rotate: base_value is required and must be a typed camera object"
            )
        bv = _to_proto_value(base_value)
        req = self._pb2.CameraRotateRequest(
            op=str(op),
            degrees=float(degrees),
            base_value=bv,
        )
        resp = self._stub.CameraRotate(
            req, timeout=float(DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC)
        )
        self._log_rpc("CameraRotate", req, resp)
        vals = [MessageToDict(v) for v in resp.values]
        return vals[0] if vals else {}

    def camera_reset_view(
        self,
        mode: str = "RESET",
        ids: Optional[list[int]] = None,
        after_clipping: bool = True,
        min_radius: float = 0.0,
    ) -> dict:
        self.ensure_view()
        req = self._pb2.CameraResetViewRequest(
            mode=str(mode),
            ids=ids or [],
            after_clipping=bool(after_clipping),
            min_radius=float(min_radius),
        )
        resp = self._stub.CameraResetView(
            req, timeout=float(DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC)
        )
        self._log_rpc("CameraResetView", req, resp)
        vals = [MessageToDict(v) for v in resp.values]
        return vals[0] if vals else {}

    def camera_move_local(
        self,
        *,
        op: str,
        distance: float,
        distance_is_fraction_of_bbox_radius: bool = False,
        ids: Optional[list[int]] = None,
        after_clipping: bool = True,
        move_center: bool = True,
        base_value: dict,
    ) -> dict:
        """Move camera in its local basis (first-person 'fly' building block)."""
        self.ensure_view()
        if not hasattr(self._stub, "CameraMoveLocal"):
            raise RuntimeError("CameraMoveLocal is not supported by this Atlas version")
        if not isinstance(base_value, dict) or not base_value:
            raise ValueError(
                "camera_move_local: base_value is required and must be a typed camera object"
            )
        kwargs: dict[str, Any] = {
            "op": str(op),
            "distance": float(distance),
            "distance_is_fraction_of_bbox_radius": bool(
                distance_is_fraction_of_bbox_radius
            ),
            "ids": [int(i) for i in (ids or [])],
            "after_clipping": bool(after_clipping),
            "move_center": bool(move_center),
            "base_value": _to_proto_value(base_value),
        }
        req = self._pb2.CameraMoveLocalRequest(**kwargs)
        resp = self._stub.CameraMoveLocal(
            req, timeout=float(DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC)
        )
        self._log_rpc("CameraMoveLocal", req, resp)
        vals = [MessageToDict(v) for v in getattr(resp, "values", [])]
        return vals[0] if vals else {}

    def camera_look_at(
        self,
        *,
        world_point: Optional[tuple[float, float, float]] = None,
        target_bbox_center: bool = False,
        bbox_fraction_point: Optional[tuple[float, float, float]] = None,
        ids: Optional[list[int]] = None,
        after_clipping: bool = True,
        base_value: dict,
    ) -> dict:
        """Aim camera at a world point or bbox-derived point (no key writes)."""
        self.ensure_view()
        if not hasattr(self._stub, "CameraLookAt"):
            raise RuntimeError("CameraLookAt is not supported by this Atlas version")
        if not isinstance(base_value, dict) or not base_value:
            raise ValueError(
                "camera_look_at: base_value is required and must be a typed camera object"
            )

        modes = 0
        if world_point is not None:
            modes += 1
        if bool(target_bbox_center):
            modes += 1
        if bbox_fraction_point is not None:
            modes += 1
        if modes != 1:
            raise ValueError(
                "Exactly one of: world_point, target_bbox_center, bbox_fraction_point must be set"
            )

        kwargs: dict[str, Any] = {
            "ids": [int(i) for i in (ids or [])],
            "after_clipping": bool(after_clipping),
            "base_value": _to_proto_value(base_value),
        }

        if world_point is not None:
            x, y, z = world_point
            kwargs["world_point"] = self._pb2.Vec3(x=float(x), y=float(y), z=float(z))
        elif bbox_fraction_point is not None:
            fx, fy, fz = bbox_fraction_point
            kwargs["bbox_fraction_point"] = self._pb2.Vec3(
                x=float(fx), y=float(fy), z=float(fz)
            )
        else:
            # Oneof presence matters; set to True explicitly.
            kwargs["target_bbox_center"] = True

        req = self._pb2.CameraLookAtRequest(**kwargs)
        resp = self._stub.CameraLookAt(
            req, timeout=float(DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC)
        )
        self._log_rpc("CameraLookAt", req, resp)
        vals = [MessageToDict(v) for v in getattr(resp, "values", [])]
        return vals[0] if vals else {}

    def camera_path_solve(
        self,
        *,
        ids: Optional[list[int]] = None,
        after_clipping: bool = True,
        base_value: dict,
        waypoints: list[dict],
    ) -> list[dict]:
        """Solve typed camera keys from waypoints (does not write keys)."""
        self.ensure_view()
        if not hasattr(self._stub, "CameraPathSolve"):
            raise RuntimeError("CameraPathSolve is not supported by this Atlas version")
        if not isinstance(base_value, dict) or not base_value:
            raise ValueError(
                "camera_path_solve: base_value is required and must be a typed camera object"
            )

        pb_wps = []
        for w in waypoints or []:
            if not isinstance(w, dict):
                raise ValueError("each waypoint must be an object")
            if w.get("time") is None:
                raise ValueError("waypoint.time is required")
            tm = float(w.get("time"))
            kw: dict[str, Any] = {"time": tm}

            eye = w.get("eye")
            if isinstance(eye, dict):
                world = eye.get("world")
                frac = eye.get("bbox_fraction")
                if world is not None:
                    x, y, z = world
                    kw["world_eye"] = self._pb2.Vec3(x=float(x), y=float(y), z=float(z))
                elif frac is not None:
                    x, y, z = frac
                    kw["bbox_fraction_eye"] = self._pb2.Vec3(
                        x=float(x), y=float(y), z=float(z)
                    )

            look = w.get("look_at")
            if isinstance(look, dict):
                world = look.get("world")
                frac = look.get("bbox_fraction")
                bbox_center = look.get("bbox_center") is True
                if world is not None:
                    x, y, z = world
                    kw["world_look_at"] = self._pb2.Vec3(
                        x=float(x), y=float(y), z=float(z)
                    )
                elif bbox_center:
                    kw["look_at_bbox_center"] = True
                elif frac is not None:
                    x, y, z = frac
                    kw["bbox_fraction_look_at"] = self._pb2.Vec3(
                        x=float(x), y=float(y), z=float(z)
                    )

            pb_wps.append(self._pb2.CameraWaypoint(**kw))

        req_kwargs: dict[str, Any] = {
            "ids": [int(i) for i in (ids or [])],
            "after_clipping": bool(after_clipping),
            "waypoints": pb_wps,
            "base_value": _to_proto_value(base_value),
        }
        req = self._pb2.CameraPathSolveRequest(**req_kwargs)
        resp = self._stub.CameraPathSolve(
            req, timeout=float(DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC)
        )
        self._log_rpc("CameraPathSolve", req, resp)
        out: list[dict] = []
        for k in getattr(resp, "keys", []):
            out.append(
                {
                    "time": float(getattr(k, "time", 0.0)),
                    "value": MessageToDict(getattr(k, "value")),
                }
            )
        return out

    def set_camera_interpolation_method(
        self, *, animation_id: int, method: str
    ) -> bool:
        """Set camera animation interpolation method for an Animation3D."""
        self.ensure_view()
        if not hasattr(self._stub, "SetCameraInterpolationMethod"):
            raise RuntimeError(
                "SetCameraInterpolationMethod is not supported by this Atlas version"
            )
        req = self._pb2.SetCameraInterpolationMethodRequest(
            animation_id=int(animation_id), method=str(method)
        )
        resp = self._stub.SetCameraInterpolationMethod(req)
        self._log_rpc("SetCameraInterpolationMethod", req, resp)
        return bool(getattr(resp, "ok", False))

    def get_camera_interpolation_method(self, *, animation_id: int) -> str | None:
        """Get camera animation interpolation method for an Animation3D."""
        self.ensure_view()
        if not hasattr(self._stub, "GetCameraInterpolationMethod"):
            return None
        req = self._pb2.GetCameraInterpolationMethodRequest(
            animation_id=int(animation_id)
        )
        resp = self._stub.GetCameraInterpolationMethod(req)
        self._log_rpc("GetCameraInterpolationMethod", req, resp)
        try:
            v = str(getattr(resp, "value", "") or "").strip()
            return v if v else None
        except Exception:
            return None

    # Typed camera planning and validation
    def fit_candidates(self) -> list[int]:
        self.ensure_view()
        resp = self._stub.FitCandidates(self._pb2.Empty())
        self._log_rpc("FitCandidates", self._pb2.Empty(), resp)
        return [int(v) for v in getattr(resp, "ids", [])]

    def camera_solve(
        self,
        *,
        mode: str,
        ids: Optional[list[int]] = None,
        t0: float = 0.0,
        t1: float = 0.0,
        constraints: Optional[dict] = None,
        params: Optional[dict] = None,
    ) -> list[dict]:
        self.ensure_view()
        # Build Structs for constraints/params
        cons = None
        if constraints:
            cons = self._pb2.CameraConstraints(
                keep_visible=bool(constraints.get("keep_visible", True)),
                margin=float(constraints.get("margin", 0.0)),
                min_frame_coverage=float(constraints.get("min_frame_coverage", 0.0)),
            )
        st = None
        if params:
            st = struct_pb2.Struct()
            for k, param_value in params.items():
                st.fields[k].CopyFrom(_to_proto_value(param_value))
        req = self._pb2.CameraSolveRequest(
            mode=str(mode),
            ids=ids or [],
            t0=float(t0),
            t1=float(t1),
            constraints=cons if cons is not None else None,
            params=st if st is not None else None,
        )
        resp = self._stub.CameraSolve(
            req, timeout=float(DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC)
        )
        self._log_rpc("CameraSolve", req, resp)
        out: list[dict] = []
        for k in getattr(resp, "keys", []):
            out.append(
                {
                    "time": float(getattr(k, "time", 0.0)),
                    "value": MessageToDict(getattr(k, "value")),
                }
            )
        return out

    def camera_validate(
        self,
        *,
        animation_id: int | None = None,
        ids: Optional[list[int]] = None,
        times: list[float],
        values: list[dict] | None = None,
        constraints: Optional[dict] = None,
        policies: Optional[dict] = None,
    ) -> dict:
        self.ensure_view()
        values = values or []
        if values:
            cam_key = self._camera_json_key()
            values = [
                self._validate_param_value(id=0, json_key=cam_key, value=v)  # type: ignore[arg-type]
                for v in values
            ]
        cons = None
        if constraints:
            cons = self._pb2.CameraConstraints(
                keep_visible=bool(constraints.get("keep_visible", True)),
                margin=float(constraints.get("margin", 0.0)),
                min_frame_coverage=float(constraints.get("min_frame_coverage", 0.0)),
            )
        pol = None
        if policies:
            pol = self._pb2.CameraPolicies(
                adjust_distance=bool(policies.get("adjust_distance", False)),
            )
        req_kwargs: dict[str, Any] = {
            "ids": ids or [],
            "times": [float(t) for t in times],
            "values": [_to_proto_value(camera_value) for camera_value in values],
            "constraints": cons if cons is not None else None,
            "policies": pol if pol is not None else None,
        }
        if animation_id is not None:
            req_kwargs["animation_id"] = int(animation_id)
        req = self._pb2.CameraValidateRequest(
            **req_kwargs,
        )
        resp = self._stub.CameraValidate(
            req, timeout=float(DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC)
        )
        self._log_rpc("CameraValidate", req, resp)
        results: list[dict] = []
        for r in getattr(resp, "results", []):
            row: dict[str, Any] = {
                "time": float(getattr(r, "time", 0.0)),
                "within_frame": bool(getattr(r, "within_frame", False)),
                "frame_coverage": float(getattr(r, "frame_coverage", 0.0)),
                "adjusted": bool(getattr(r, "adjusted", False)),
                "reason": str(getattr(r, "reason", "")),
            }
            try:
                if getattr(r, "adjusted", False):
                    row["adjusted_value"] = MessageToDict(getattr(r, "adjusted_value"))
            except Exception:
                pass
            results.append(row)
        return {"ok": bool(getattr(resp, "ok", False)), "results": results}

    def camera_sample(self, *, animation_id: int, times: list[float]) -> list[dict]:
        """Sample evaluated camera values from an Animation3D at specific times.

        This does not mutate the engine time or write any keys; it evaluates the
        animation camera track directly.
        """
        if not hasattr(self._stub, "CameraSample"):
            raise RuntimeError("CameraSample is not supported by this Atlas version")
        if int(animation_id) <= 0:
            raise ValueError("camera_sample: animation_id is required")
        if not isinstance(times, list) or not times:
            raise ValueError("camera_sample: times must be a non-empty list")
        req = self._pb2.CameraSampleRequest(
            animation_id=int(animation_id), times=[float(t) for t in times]
        )
        resp = self._stub.CameraSample(
            req, timeout=float(DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC)
        )
        self._log_rpc("CameraSample", req, resp)
        out: list[dict] = []
        for s in getattr(resp, "samples", []):
            out.append(
                {
                    "time": float(getattr(s, "time", 0.0)),
                    "value": MessageToDict(getattr(s, "value")),
                }
            )
        return out

    # Keys
    def set_key_camera(
        self, *, animation_id: int, time: float, easing: str, value: Any
    ) -> bool:
        # Ensure engine/view exists before setting camera keys
        self.ensure_view()
        cam_key = self._camera_json_key()
        value = self._validate_param_value(id=0, json_key=cam_key, value=value)
        v = _to_proto_value(value)
        req = self._pb2.SetKeyRequest(
            animation_id=int(animation_id),
            target_id=0,
            time=time,
            easing=easing,
            value=v,
        )
        resp = self._stub.SetKey(req)
        self._log_rpc("SetKey(camera)", req, resp)
        return resp.ok

    def list_params(self, *, id: int, refresh: bool = False):
        """Get this object's parameter schemas. Refresh after a change to its controls."""
        # Ensure engine is ready (and open a 3D window if necessary)
        self.ensure_view()
        bound_id = int(id)
        if self._param_list_cache is not None and not refresh:
            cached = self._param_list_cache.get(bound_id)
            if cached is not None:
                return cached
        req = self._pb2.ListParamsRequest(id=bound_id)
        resp = self._stub.ListParams(
            req, timeout=float(DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC)
        )
        self._log_rpc("ListParams", req, resp)
        if self._param_list_cache is not None:
            self._param_list_cache[bound_id] = resp
        return resp

    def _camera_json_key(self) -> str:
        if (
            isinstance(self._camera_param_json_key, str)
            and self._camera_param_json_key.strip()
        ):
            return self._camera_param_json_key
        pl = self.list_params(id=0)
        for p in getattr(pl, "params", []) or []:
            jk = str(getattr(p, "json_key", "") or "").strip()
            if jk:
                self._camera_param_json_key = jk
                return jk
        raise RuntimeError(
            "Camera parameter schema is unavailable (ListParams(id=0) returned empty)."
        )

    def _param_meta(self, *, id: int, json_key: str) -> Any | None:
        pl = self.list_params(id=int(id))
        for p in getattr(pl, "params", []) or []:
            if str(getattr(p, "json_key", "") or "") == json_key:
                return p
        return None

    def _param_value_schema(self, meta: Any) -> dict[str, Any] | bool:
        try:
            if hasattr(meta, "HasField") and meta.HasField("value_schema"):
                schema = MessageToDict(getattr(meta, "value_schema")) or {}
                return schema if isinstance(schema, dict) else {}
        except Exception:
            pass
        return {}

    def _normalize_value_for_param(self, *, param_type: str, value: Any) -> Any:
        """Normalize common user-friendly aliases to canonical schema keys."""
        if param_type != "3DTransform" or not isinstance(value, dict):
            return value

        # Patch-style: callers may provide any subset; omit unchanged fields.
        # Accept common aliases and map them to canonical jsonKey names.
        mapping = {
            "Scale": "Scale Vec3",
            "Scale Vec3": "Scale Vec3",
            "Translation": "Translation Vec3",
            "Translation Vec3": "Translation Vec3",
            "Rotation": "Rotation Vec4",
            "Rotation Vec4": "Rotation Vec4",
            "Rotation Center": "Rotation Center Vec3",
            "Rotation Center Vec3": "Rotation Center Vec3",
            "Center": "Rotation Center Vec3",
            "Center Vec3": "Rotation Center Vec3",
        }
        out: dict[str, Any] = {}
        for k, v in value.items():
            kk = mapping.get(str(k), str(k))
            out[kk] = v
        return out

    def _validate_param_value(self, *, id: int, json_key: str, value: Any) -> Any:
        if not self.strict_schema_validation:
            return value
        if JsonSchemaValidator is None:  # pragma: no cover
            raise RuntimeError(
                "jsonschema is not available (strict_schema_validation requires it)."
            )

        meta = self._param_meta(id=id, json_key=json_key)
        if meta is None:
            raise KeyError(f"json_key not found for id={id}: {json_key}")

        param_type = str(getattr(meta, "type", "") or "")
        normalized = self._normalize_value_for_param(param_type=param_type, value=value)
        schema = self._param_value_schema(meta)
        if not schema:
            return normalized
        if not isinstance(schema, dict):
            raise RuntimeError(
                f"invalid value_schema for id={id} json_key={json_key}: {type(schema).__name__}"
            )

        try:
            digest = hashlib.sha256(
                json.dumps(schema, sort_keys=True).encode("utf-8")
            ).hexdigest()
        except Exception:
            digest = ""
        cache_key = f"{id}:{json_key}:{digest}"
        validator = None
        if self._jsonschema_validator_cache is not None:
            validator = self._jsonschema_validator_cache.get(cache_key)
        if validator is None:
            try:
                validator = JsonSchemaValidator(schema)
            except JsonSchemaError as e:
                raise RuntimeError(
                    "invalid value_schema received from server; cannot validate client payload.\n"
                    f"- id: {id}\n"
                    f"- json_key: {json_key}\n"
                    f"- error: {e}"
                ) from e
            if self._jsonschema_validator_cache is not None:
                self._jsonschema_validator_cache[cache_key] = validator

        errors = list(validator.iter_errors(normalized))
        if errors:
            e = errors[0]
            loc = "".join(
                [f"[{repr(p)}]" if isinstance(p, int) else f".{p}" for p in e.path]
            )
            msg = f"{loc}: {e.message}" if loc else e.message
            raise ValueError(
                f"value does not match schema for id={id} json_key={json_key}: {msg}"
            )
        return normalized

    def clear_keys(
        self, *, animation_id: int, target_id: int, json_key: Optional[str] = None
    ) -> bool:
        self.ensure_view()
        req = self._pb2.ClearKeysRequest(
            animation_id=int(animation_id),
            target_id=int(target_id),
            json_key=json_key or "",
        )
        resp = self._stub.ClearKeys(req)
        self._log_rpc("ClearKeys", req, resp)
        return resp.ok

    # Non-camera parameter key operations (id-based)
    def set_key_param(
        self,
        *,
        animation_id: int,
        target_id: int,
        json_key: str,
        time: float,
        easing: str = "Linear",
        value: Any,
    ) -> bool:
        # Key writes require engine+doc on the server side; ensure the engine exists.
        self.ensure_view()
        value = self._validate_param_value(
            id=int(target_id), json_key=str(json_key), value=value
        )
        v = _to_proto_value(value)
        req = self._pb2.SetKeyRequest(
            animation_id=int(animation_id),
            target_id=int(target_id),
            json_key=json_key,
            time=float(time),
            easing=easing,
            value=v,
        )
        resp = self._stub.SetKey(req)
        self._log_rpc("SetKey(param)", req, resp)
        return resp.ok

    def remove_key(
        self, *, animation_id: int, target_id: int, json_key: str, time: float
    ) -> bool:
        self.ensure_view()
        req = self._pb2.RemoveKeyRequest(
            animation_id=int(animation_id),
            target_id=int(target_id),
            json_key=json_key,
            time=float(time),
        )
        resp = self._stub.RemoveKey(req)
        self._log_rpc("RemoveKey", req, resp)
        return resp.ok

    def batch(
        self,
        *,
        animation_id: int,
        set_keys: list[dict] | None = None,
        remove_keys: list[dict] | None = None,
        commit: bool = True,
    ) -> bool:
        # Ensure engine/view exists before batch operations
        self.ensure_view()
        set_keys = set_keys or []
        remove_keys = remove_keys or []
        if not set_keys and not remove_keys:
            self._logger.error("Batch: refusing to execute with empty set/remove")
            return False
        # Construct protobuf requests (Animation3D-scoped ops)
        pb_set = []
        for s in set_keys:
            target_id = int(s.get("target_id", s.get("id", -1)))
            val = s.get("value")
            if target_id == 0:
                cam_key = self._camera_json_key()
                val = self._validate_param_value(id=0, json_key=cam_key, value=val)
                key = self._pb2.BatchSetKey(
                    target_id=target_id,
                    time=float(s["time"]),
                    easing=str(s.get("easing", "Linear")),
                    value=_to_proto_value(val),
                )
                if "camera_tcb" in s:
                    tcb = self._pb2.CameraKeyTcb(**s["camera_tcb"])
                    if any(not -1 <= value <= 1 for _, value in tcb.ListFields()):
                        raise ValueError("Camera TCB values must be in [-1, 1]")
                    key.camera_tcb.CopyFrom(tcb)
                pb_set.append(key)
            else:
                if "camera_tcb" in s:
                    raise ValueError("Only camera keys accept camera_tcb")
                jk = str(s.get("json_key") or "")
                if not jk:
                    raise ValueError(
                        "Batch set_keys requires json_key when target_id != 0"
                    )
                val = self._validate_param_value(id=target_id, json_key=jk, value=val)
                pb_set.append(
                    self._pb2.BatchSetKey(
                        target_id=target_id,
                        json_key=str(jk),
                        time=float(s["time"]),
                        easing=str(s.get("easing", "Linear")),
                        value=_to_proto_value(val),
                    )
                )
        pb_rem = []
        for r in remove_keys:
            target_id = int(r.get("target_id", r.get("id", -1)))
            pb_rem.append(
                self._pb2.BatchRemoveKey(
                    target_id=target_id,
                    json_key=str(r.get("json_key") or ""),
                    time=float(r["time"]),
                )
            )

        # Human-friendly payload log (sanitized)
        def _summarize_keys(keys: list[dict]):
            out: list[dict] = []
            for k in keys:
                target_id = int(k.get("target_id", k.get("id", -1)))
                jk = k.get("json_key")
                t = float(k.get("time", 0.0))
                ez = k.get("easing", "")
                val = k.get("value")
                if not isinstance(val, str):
                    try:
                        val = json.dumps(val)
                    except Exception:
                        val = str(val)
                # Log full payloads for transparency (no truncation)
                out.append(
                    {
                        "target_id": target_id,
                        "json_key": jk,
                        "time": t,
                        "easing": ez,
                        "value": val,
                    }
                )
            return out

        self._logger.info(
            "Batch(payload) %s",
            json.dumps(
                {
                    "animation_id": int(animation_id),
                    "commit": bool(commit),
                    "set_keys": _summarize_keys(set_keys),
                    "remove_keys": _summarize_keys(remove_keys),
                }
            ),
        )
        req = self._pb2.BatchRequest(
            animation_id=int(animation_id),
            set_keys=pb_set,
            remove_keys=pb_rem,
            commit=bool(commit),
        )
        resp = self._stub.Batch(req)
        self._log_rpc("Batch", req, resp)

        # Verify that keys now exist at requested times; log discrepancies.
        try:
            missing: list[dict] = []
            for s in set_keys:
                target_id = int(s.get("target_id", s.get("id", -1)))
                lr = self.list_keys(
                    animation_id=int(animation_id),
                    target_id=int(target_id),
                    json_key=str(s.get("json_key", "")),
                )
                target_times = [k.time for k in getattr(lr, "keys", [])]
                want_t = float(s.get("time", 0.0))
                if not any(abs(want_t - t) < 1e-6 for t in target_times):
                    missing.append(
                        {
                            "target_id": target_id,
                            "json_key": s.get("json_key"),
                            "time": want_t,
                        }
                    )
            if missing:
                self._logger.warning(
                    "Batch verify: missing keys at times: %s", json.dumps(missing)
                )
            else:
                self._logger.info("Batch verify: all keys present (%d)", len(set_keys))
        except Exception as e:
            self._log_rpc("BatchVerify", req, None, error=e)
        return bool(resp.ok)

    def list_keys(
        self,
        *,
        animation_id: int,
        target_id: int,
        json_key: Optional[str] = None,
        include_values: bool = False,
    ):
        # Ensure engine/view exists. Do not force-create animations here; callers
        # must supply an explicit Animation3D id for determinism.
        self.ensure_view()
        req = self._pb2.ListKeysRequest(
            animation_id=int(animation_id),
            target_id=int(target_id),
            json_key=json_key or "",
            include_values=bool(include_values),
        )
        resp = self._stub.ListKeys(req)
        self._log_rpc("ListKeys", req, resp)
        return resp

    def get_time(self, *, animation_id: int):
        req = self._pb2.GetTimeRequest(animation_id=int(animation_id))
        resp = self._stub.GetTime(req)
        self._log_rpc("GetTime", req, resp)
        return resp

    def set_visibility(self, ids: list[int], on: bool) -> bool:
        self.ensure_view()
        req = self._pb2.VisibilityRequest(ids=ids, on=bool(on))
        resp = self._stub.SetVisibility(req)
        self._log_rpc("SetVisibility", req, resp)
        return resp.ok

    def remove_objects(self, ids: list[int], *, allow_unsaved: bool = False) -> bool:
        """Remove objects from the document by id.

        Notes:
        - This is a destructive operation.
        - By default it refuses to remove objects with unsaved changes (no modal prompts).
        - Set allow_unsaved=true to discard unsaved changes without prompting.
        """

        if self._stub is None or not hasattr(self._stub, "RemoveObjects"):
            raise RuntimeError(
                "RPC RemoveObjects is not available in this Atlas build."
            )
        if self._pb2 is None or not hasattr(self._pb2, "RemoveObjectsRequest"):
            raise RuntimeError(
                "RPC RemoveObjectsRequest is not available in this Atlas build."
            )

        self.ensure_view()
        if not ids:
            raise ValueError("ids must be non-empty")
        req = self._pb2.RemoveObjectsRequest(
            ids=[int(i) for i in ids],
            allow_unsaved=bool(allow_unsaved),
        )
        resp = self._stub.RemoveObjects(req)
        self._log_rpc("RemoveObjects", req, resp)
        return bool(getattr(resp, "ok", False))

    def make_alias(self, ids: list[int]) -> dict:
        """Create alias objects for the given source ids.

        Returns: {"ok": bool, "aliases": [{"src_id", "alias_id"}], "error"?: str}
        """
        self.ensure_view()
        req = self._pb2.MakeAliasRequest(ids=[int(i) for i in ids or []])
        resp = self._stub.MakeAlias(req)
        self._log_rpc("MakeAlias", req, resp)
        aliases: list[dict[str, int]] = []
        for r in getattr(resp, "aliases", []):
            aliases.append(
                {
                    "src_id": int(getattr(r, "src_id", 0)),
                    "alias_id": int(getattr(r, "alias_id", 0)),
                }
            )
        error = ""
        try:
            error = str(getattr(resp, "error", "") or "")
        except Exception:
            error = ""
        ok = bool(getattr(resp, "ok", bool(aliases)))
        out: dict[str, Any] = {"ok": ok, "aliases": aliases}
        if not ok and error:
            out["error"] = error
        return out

    # Placement roles removed by design: prefer list_params/capabilities/schema

    # Scene (stateless) parameter ops
    def get_param_values(
        self, *, id: int, json_keys: Optional[list[str]] = None
    ) -> dict:
        # Parameter readback is implemented via the rendering engine parameter list.
        # Ensure the 3D view/engine exists so GetParamValues does not fail with
        # FAILED_PRECONDITION ("engine not ready").
        self.ensure_view()
        req = self._pb2.GetParamValuesRequest(id=int(id), json_keys=json_keys or [])
        resp = self._stub.GetParamValues(
            req, timeout=float(DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC)
        )
        self._log_rpc("GetParamValues", req, resp)
        # Convert Struct/Value map to native dict
        out: dict[str, Any] = {}
        for k, v in getattr(resp, "values", {}).items():
            # Use protobuf json MessageToDict to convert google.protobuf.Value → python
            out[k] = MessageToDict(v)
        return out

    def validate_apply(self, set_params: list[dict]) -> dict:
        """Validate a batch of scene parameter assignments.

        Each item: { id: int, json_key: str, value: any }
        Returns { ok: bool, results: [{json_key, ok, reason?, normalized_value?}] }
        """
        # Validation runs against the engine parameter schemas; ensure the engine exists.
        self.ensure_view()
        pb_items = []
        for it in set_params:
            id = int(it.get("id"))
            json_key = str(it["json_key"])
            value = it.get("value")
            value = self._validate_param_value(id=id, json_key=json_key, value=value)
            pb_items.append(
                self._pb2.SetParam(
                    id=id,
                    json_key=json_key,
                    value=_to_proto_value(value),
                )
            )
        req = self._pb2.ValidateSceneParamsRequest(set_params=pb_items)
        resp = self._stub.ValidateSceneParams(
            req, timeout=float(DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC)
        )
        self._log_rpc("ValidateSceneParams", req, resp)
        results: list[dict] = []
        for r in getattr(resp, "results", []):
            entry: dict[str, Any] = {
                "json_key": getattr(r, "json_key", ""),
                "ok": bool(getattr(r, "ok", False)),
            }
            reason = getattr(r, "reason", "")
            if reason:
                entry["reason"] = reason
            nv = getattr(r, "normalized_value", None)
            if nv is not None:
                entry["normalized_value"] = MessageToDict(nv)
            results.append(entry)
        return {"ok": bool(getattr(resp, "ok", False)), "results": results}

    def apply_params(self, set_params: list[dict]) -> bool:
        """Apply a batch of scene parameter assignments atomically (no time/easing)."""
        # ApplySceneParams runs via the engine parameter system; ensure the engine exists.
        self.ensure_view()
        pb_items = []
        for it in set_params:
            id = int(it.get("id"))
            json_key = str(it["json_key"])
            value = it.get("value")
            value = self._validate_param_value(id=id, json_key=json_key, value=value)
            pb_items.append(
                self._pb2.SetParam(
                    id=id,
                    json_key=json_key,
                    value=_to_proto_value(value),
                )
            )
        req = self._pb2.ApplySceneParamsRequest(set_params=pb_items)
        resp = self._stub.ApplySceneParams(
            req, timeout=float(DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC)
        )
        self._log_rpc("ApplySceneParams", req, resp)
        return bool(getattr(resp, "ok", False))

    def save_scene(self, path: Path) -> bool:
        req = self._pb2.SaveSceneRequest(path=str(path))
        resp = self._stub.SaveScene(req)
        self._log_rpc("SaveScene", req, resp)
        return bool(getattr(resp, "ok", False))

    def screenshot_3d(
        self,
        *,
        width: int,
        height: int,
        path: Path | None = None,
        overwrite: bool = True,
    ) -> dict[str, Any]:
        """Render a single screenshot of the current 3D scene (no animation export).

        Returns: {"ok": bool, "path": str, "error"?: str}
        """

        self.ensure_view()

        if self._stub is None or not hasattr(self._stub, "TakeScreenshot3D"):
            raise RuntimeError(
                "TakeScreenshot3D is not supported by this Atlas version"
            )

        out_path = str(path) if path is not None else ""
        req = self._pb2.ScreenshotRequest(
            width=int(width),
            height=int(height),
            path=out_path,
            overwrite=bool(overwrite),
        )
        resp = self._stub.TakeScreenshot3D(
            req, timeout=float(DEFAULT_SCREENSHOT_RPC_TIMEOUT_SEC)
        )
        self._log_rpc("TakeScreenshot3D", req, resp)

        ok = bool(getattr(resp, "ok", False))
        out: dict[str, Any] = {"ok": ok, "path": str(getattr(resp, "path", "") or "")}
        err = str(getattr(resp, "error", "") or "")
        if (not ok) and err:
            out["error"] = err
        return out

    def export_raw_mip_3d(
        self,
        *,
        id: int,
        path: Path | None = None,
        overwrite: bool = True,
    ) -> dict[str, Any]:
        """Export the scalar raw-MIP image for a single Image object.

        Returns: {"ok": bool, "path": str, "error"?: str}
        """

        self.ensure_view()

        if self._stub is None or not hasattr(self._stub, "ExportRawMIP3D"):
            raise RuntimeError("ExportRawMIP3D is not supported by this Atlas version")

        out_path = str(path) if path is not None else ""
        req = self._pb2.RawMIPRequest(
            id=int(id),
            path=out_path,
            overwrite=bool(overwrite),
        )
        resp = self._stub.ExportRawMIP3D(
            req, timeout=float(DEFAULT_RAW_MIP_RPC_TIMEOUT_SEC)
        )
        self._log_rpc("ExportRawMIP3D", req, resp)

        ok = bool(getattr(resp, "ok", False))
        out: dict[str, Any] = {"ok": ok, "path": str(getattr(resp, "path", "") or "")}
        err = str(getattr(resp, "error", "") or "")
        if (not ok) and err:
            out["error"] = err
        return out

    def export_screen_space_sufficiency_audit_3d(
        self,
        *,
        id: int,
    ) -> dict[str, Any]:
        """Export aggregate screen-space sufficiency counts for a single Image object.

        Returns:
          {
            "ok": bool,
            "audit"?: {
              "contributing_samples": int,
              "sufficient_samples": int,
              "contributing_pixels": int,
              "sufficient_pixels": int,
              "sufficient_sample_fraction": float,
              "sufficient_pixel_fraction": float,
              "level0_samples": int,
              "level0_limited_samples": int,
              "level0_pixels": int,
              "level0_limited_pixels": int,
              "level0_sample_fraction": float,
              "level0_limited_sample_fraction": float,
              "level0_pixel_fraction": float,
              "level0_limited_pixel_fraction": float,
            },
            "error"?: str,
          }
        """

        self.ensure_view()

        if self._stub is None or not hasattr(
            self._stub, "ExportScreenSpaceSufficiencyAudit3D"
        ):
            raise RuntimeError(
                "ExportScreenSpaceSufficiencyAudit3D is not supported by this Atlas version"
            )

        req = self._pb2.ScreenSpaceSufficiencyAuditRequest(id=int(id))
        resp = self._stub.ExportScreenSpaceSufficiencyAudit3D(
            req, timeout=float(DEFAULT_SCREEN_SPACE_AUDIT_RPC_TIMEOUT_SEC)
        )
        self._log_rpc("ExportScreenSpaceSufficiencyAudit3D", req, resp)

        ok = bool(getattr(resp, "ok", False))
        out: dict[str, Any] = {"ok": ok}
        if ok and getattr(resp, "audit", None) is not None:
            audit = resp.audit
            out["audit"] = {
                "contributing_samples": int(
                    getattr(audit, "contributing_samples", 0) or 0
                ),
                "sufficient_samples": int(getattr(audit, "sufficient_samples", 0) or 0),
                "contributing_pixels": int(
                    getattr(audit, "contributing_pixels", 0) or 0
                ),
                "sufficient_pixels": int(getattr(audit, "sufficient_pixels", 0) or 0),
                "sufficient_sample_fraction": float(
                    getattr(audit, "sufficient_sample_fraction", 1.0) or 0.0
                ),
                "sufficient_pixel_fraction": float(
                    getattr(audit, "sufficient_pixel_fraction", 1.0) or 0.0
                ),
                "level0_samples": int(getattr(audit, "level0_samples", 0) or 0),
                "level0_limited_samples": int(
                    getattr(audit, "level0_limited_samples", 0) or 0
                ),
                "level0_pixels": int(getattr(audit, "level0_pixels", 0) or 0),
                "level0_limited_pixels": int(
                    getattr(audit, "level0_limited_pixels", 0) or 0
                ),
                "level0_sample_fraction": float(
                    getattr(audit, "level0_sample_fraction", 0.0) or 0.0
                ),
                "level0_limited_sample_fraction": float(
                    getattr(audit, "level0_limited_sample_fraction", 0.0) or 0.0
                ),
                "level0_pixel_fraction": float(
                    getattr(audit, "level0_pixel_fraction", 0.0) or 0.0
                ),
                "level0_limited_pixel_fraction": float(
                    getattr(audit, "level0_limited_pixel_fraction", 0.0) or 0.0
                ),
            }
        err = str(getattr(resp, "error", "") or "")
        if (not ok) and err:
            out["error"] = err
        return out

    def set_3d_canvas_size(
        self,
        *,
        logical_width: int,
        logical_height: int,
    ) -> dict[str, Any]:
        """Resize the live 3D canvas in logical Qt pixels.

        Returns:
          {
            "ok": bool,
            "logical_width": int,
            "logical_height": int,
            "physical_width": int,
            "physical_height": int,
            "error"?: str,
          }
        """

        self.ensure_view()

        if self._stub is None or not hasattr(self._stub, "Set3DCanvasSize"):
            raise RuntimeError("Set3DCanvasSize is not supported by this Atlas version")

        req = self._pb2.Set3DCanvasSizeRequest(
            logical_width=int(logical_width),
            logical_height=int(logical_height),
        )
        resp = self._stub.Set3DCanvasSize(
            req, timeout=float(DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC)
        )
        self._log_rpc("Set3DCanvasSize", req, resp)

        ok = bool(getattr(resp, "ok", False))
        out: dict[str, Any] = {
            "ok": ok,
            "logical_width": int(getattr(resp, "logical_width", 0) or 0),
            "logical_height": int(getattr(resp, "logical_height", 0) or 0),
            "physical_width": int(getattr(resp, "physical_width", 0) or 0),
            "physical_height": int(getattr(resp, "physical_height", 0) or 0),
        }
        err = str(getattr(resp, "error", "") or "")
        if (not ok) and err:
            out["error"] = err
        return out

    # Cuts
    def cut_set_box(
        self,
        min_xyz: tuple[float, float, float],
        max_xyz: tuple[float, float, float],
        refit_camera: bool = False,
    ) -> bool:
        self.ensure_view()
        Vec3 = self._pb2.Vec3
        box = self._pb2.BBox(
            min=Vec3(x=min_xyz[0], y=min_xyz[1], z=min_xyz[2]),
            max=Vec3(x=max_xyz[0], y=max_xyz[1], z=max_xyz[2]),
        )
        req = self._pb2.CutSetRequest(box=box, refit_camera=refit_camera)
        return self._stub.CutSet(
            req, timeout=float(DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC)
        ).ok

    def cut_clear(self) -> bool:
        self.ensure_view()
        return self._stub.CutClear(
            self._pb2.Empty(), timeout=float(DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC)
        ).ok

    def cut_suggest_box(
        self,
        ids: Optional[list[int]] = None,
        margin: float = 0.0,
        after_clipping: bool = False,
    ):
        self.ensure_view()
        req = self._pb2.CutSuggestRequest(
            ids=ids or [], mode="box", margin=margin, after_clipping=after_clipping
        )
        resp = self._stub.CutSuggest(
            req, timeout=float(DEFAULT_ENGINE_OP_RPC_TIMEOUT_SEC)
        )
        self._log_rpc("CutSuggest", req, resp)
        return resp
