"""Durable, branchable projects for agents working through Atlas Scene RPC."""

from __future__ import annotations

import hashlib
import json
import math
import sqlite3
from contextlib import closing, contextmanager
from copy import deepcopy
from dataclasses import dataclass
from itertools import batched, product
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import TYPE_CHECKING

if TYPE_CHECKING:
    from .scene_rpc import SceneClient

_SCHEMA = """
CREATE TABLE project (config TEXT NOT NULL);
CREATE TABLE snapshots (
    id INTEGER PRIMARY KEY, parent INTEGER REFERENCES snapshots, swc TEXT NOT NULL,
    note TEXT NOT NULL, created TEXT DEFAULT CURRENT_TIMESTAMP
);
CREATE TABLE branches (name TEXT PRIMARY KEY, head INTEGER NOT NULL REFERENCES snapshots);
CREATE TABLE trials (
    id INTEGER PRIMARY KEY, branch TEXT NOT NULL REFERENCES branches,
    snapshot_id INTEGER NOT NULL REFERENCES snapshots, params TEXT NOT NULL,
    result TEXT NOT NULL, created TEXT DEFAULT CURRENT_TIMESTAMP
);
CREATE TABLE decisions (
    id INTEGER PRIMARY KEY, trial_id INTEGER NOT NULL REFERENCES trials,
    decision TEXT NOT NULL, reason TEXT NOT NULL, evidence TEXT NOT NULL,
    result_id INTEGER REFERENCES snapshots, created TEXT DEFAULT CURRENT_TIMESTAMP
);
PRAGMA user_version = 1;
"""


def _json(data):
    return json.dumps(data, allow_nan=False, ensure_ascii=False)


def _require_text(text):
    if not isinstance(text, str) or not text.strip():
        raise ValueError("Expected nonempty text")
    return text


def _result(proposal):
    from google.protobuf.json_format import MessageToDict

    # Proposal IDs expire and object IDs are local to this running Atlas.
    data = MessageToDict(proposal, preserving_proto_field_name=True)
    for key in ("proposal_id", "version", "seed_source"):
        data.pop(key, None)
    return data


def _tree(client, version):
    if not version.revision:
        raise ValueError("A pinned Atlas revision is required")
    return client.trace_get(tree_id=version.tree_id, expected_revision=version.revision)


def _load(client, path):
    (object_id,) = client.load_sources([str(path)], set_visible=False)["loaded_ids"]
    return object_id


def _matches(client, object_id, kind, path):
    return any(
        obj.id == object_id
        and obj.type == kind
        and obj.path
        and Path(obj.path).resolve() == path
        for obj in client.list_objects().objects
    )


@contextmanager
def _temporary_tree(client, swc, *, verify):
    from .scene_rpc import trace_swc_text

    # Let Atlas parse the SWC. A preview needs only the temporary import.
    with TemporaryDirectory() as tmp:
        path = Path(tmp) / "snapshot.swc"
        path.write_bytes(swc)
        tree_id = _load(client, path)
        try:
            tree = client.trace_get(tree_id=tree_id)
            if not tree.nodes:
                raise ValueError("Cannot resume an empty SWC")
            if verify and trace_swc_text(tree).encode("ascii") != swc:
                raise ValueError("Atlas loaded a different SWC geometry or node order")
            yield tree.state.version
        finally:
            # Never discard unsaved changes, even to the temporary import.
            if _matches(client, tree_id, "Swc", path.resolve()):
                client.remove_objects([tree_id])


def _working_copy(client, swc, *, verify):
    with _temporary_tree(client, swc, verify=verify) as version:
        # Edits require a private tree detached from the temporary filename.
        return client.trace_duplicate(version=version).version


def _file_stamp(path):
    stat = path.stat()
    return stat.st_dev, stat.st_ino, stat.st_size, stat.st_mtime_ns


def _identify(
    client, path, channel, time, *, expected=None, origin=(0, 0, 0), size=(1, 1, 1)
):
    stamp = _file_stamp(path)
    with path.open("rb") as stream:
        digest = hashlib.file_digest(stream, "sha256").hexdigest()
    if expected and digest != expected["sha256"]:
        raise ValueError("Project image checksum changed")
    matches = [
        obj.id
        for obj in client.list_objects().objects
        if obj.type == "Image" and obj.path and Path(obj.path).resolve() == path
    ]
    if len(matches) > 1:
        raise ValueError("Ambiguous image, expected a single image at this path")
    image_id = matches[0] if matches else _load(client, path)
    source = {"image_id": image_id, "channel": channel, "time": time}
    block = client.trace_voxels(**source, origin=origin, size=size)
    identity = {
        "sha256": digest,
        "channel": channel,
        "time": time,
        "volume_size": list(block.volume_size),
        "dtype": block.dtype,
        "spacing": list(block.spacing),
    }
    if _file_stamp(path) != stamp or (expected and identity != expected):
        raise ValueError("Project image or source metadata changed")
    return identity, source, stamp, block


def _insert_snapshot(db, parent, swc, note):
    return db.execute(
        "INSERT INTO snapshots(parent,swc,note) VALUES(?,?,?)", (parent, swc, note)
    ).lastrowid


def _position(point):
    # Protobuf JSON omits zero-valued scalars.
    return tuple(point["position"].get(k, 0.0) for k in "xyz")


def _trial(row):
    if row is None:
        raise KeyError("Unknown trial on this branch")
    return dict(row) | {
        "params": json.loads(row["params"]),
        "result": json.loads(row["result"]),
    }


@dataclass(frozen=True)
class TraceSnapshot:
    """A complete saved SWC. Indices are zero-based within this snapshot."""

    xyzr: tuple[tuple[float, float, float, float], ...]
    types: tuple[int, ...]
    parents: tuple[int | None, ...]

    @property
    def edges(self):
        return tuple((p, i) for i, p in enumerate(self.parents) if p is not None)

    def paths(self):
        """Yield index paths from roots and forks, including isolated roots."""
        children = [[] for _ in self.parents]
        for parent, child in self.edges:
            children[parent].append(child)
        for start, successors in enumerate(children):
            if self.parents[start] is None:
                if not successors:
                    yield (start,)
            elif len(successors) <= 1:
                continue
            # Each edge starts at a root or fork, or continues precisely one
            # earlier edge. Keep a shared junction at both adjoining ends.
            for node in successors:
                path = [start, node]
                while len(children[node]) == 1:
                    node = children[node][0]
                    path.append(node)
                yield tuple(path)


class TracingSession:
    """One writer's private Atlas tree and its last durable checkpoint.

    Open offline for inspection and export. Connect to materialize an editable
    tree. Use separate branches for concurrent work, even within one process.
    """

    def __init__(self, directory, branch):
        self._path = Path(directory).resolve() / "tracing.sqlite3"
        self._branch = _require_text(branch)
        self._client = None
        self._version = None

    @contextmanager
    def _db(self, *, write=False):
        with (
            closing(sqlite3.connect(self._path.as_uri() + "?mode=rw", uri=True)) as db,
            db,
        ):
            db.row_factory = sqlite3.Row
            db.execute("PRAGMA foreign_keys=ON")
            if write:
                db.execute("BEGIN IMMEDIATE")
                if self._head(db) != self.snapshot_id:
                    raise RuntimeError("Branch changed, reopen before writing")
            yield db

    def _head(self, db):
        row = db.execute(
            "SELECT head FROM branches WHERE name=?", (self.branch,)
        ).fetchone()
        if not row:
            raise KeyError(f"Unknown branch {self.branch!r}")
        return row[0]

    @classmethod
    def create(
        cls,
        directory,
        *,
        client: SceneClient,
        image,
        soma,
        radius,
        channel=0,
        time=0,
        spacing=None,
    ):
        """Start main at a known soma in native XYZ voxels on a single local image."""
        from .scene_rpc import trace_swc_text

        session = cls(directory, "main")
        path = Path(image).expanduser().resolve(strict=True)
        session._path.parent.mkdir(parents=True, exist_ok=True)
        session._path.touch(exist_ok=False)
        try:
            identity, source, stamp, _ = _identify(client, path, channel, time)
            soma = tuple(map(float, soma))
            xyz = list(identity["spacing"] if spacing is None else map(float, spacing))
            if len(xyz) != 3 or any(v <= 0 or not math.isfinite(v) for v in xyz):
                raise ValueError("Expected three finite positive spacings")
            config = _json(
                {
                    "image": str(path),
                    "source": identity,
                    "spacing": xyz,
                    "soma": list(soma),
                    "radius": radius,
                    "z_to_xy_ratio": xyz[2] / xyz[0]
                    if spacing is not None and xyz[0] == xyz[1]
                    else None,
                }
            )
            state = client.trace_create(**source, soma=soma, radius=radius)
            swc = trace_swc_text(_tree(client, state.version))
            with session._db() as db:
                db.executescript(_SCHEMA)
                db.execute("INSERT INTO project VALUES(?)", (config,))
                head = _insert_snapshot(db, None, swc, "Target soma")
                db.execute("INSERT INTO branches VALUES('main',?)", (head,))
        except BaseException:
            session._path.unlink()
            raise
        session._config = json.loads(config)
        session._snapshot_id = head
        session._bind(client, source, stamp, state.version)
        return session

    @classmethod
    def open(cls, directory, *, branch="main"):
        """Read a saved branch without starting Atlas or opening the source image."""
        session = cls(directory, branch)
        with session._db() as db:
            if db.execute("PRAGMA user_version").fetchone()[0] != 1:
                raise ValueError("Unsupported tracing project format")
            session._config = json.loads(
                db.execute("SELECT config FROM project").fetchone()[0]
            )
            session._snapshot_id = session._head(db)
        return session

    @property
    def config(self):
        return deepcopy(self._config)

    @property
    def branch(self):
        return self._branch

    @property
    def snapshot_id(self):
        return self._snapshot_id

    def _bind(self, client, source, stamp, version):
        self._client = client
        self._source = source
        self._stamp = stamp
        self._version = deepcopy(version)

    @property
    def client(self):
        if self._client is None:
            raise RuntimeError("Connect the tracing session to Atlas first")
        return self._client

    @property
    def version(self):
        if self._version is None:
            raise RuntimeError("Connect the tracing session to Atlas first")
        return deepcopy(self._version)

    @property
    def source(self):
        self._check_source()
        return self._source.copy()

    def _check_source(self):
        path = Path(self._config["image"])
        if not _matches(self.client, self._source["image_id"], "Image", path):
            raise RuntimeError("Atlas image changed, reconnect to verify the source")
        if _file_stamp(path) != self._stamp:
            raise RuntimeError("Image changed, reconnect to verify the source")

    def _locate(self, client, image, *, origin=(0, 0, 0), size=(1, 1, 1)):
        expected = self._config["source"]
        path = (
            Path(self._config["image"] if image is None else image)
            .expanduser()
            .resolve(strict=True)
        )
        _, source, stamp, block = _identify(
            client,
            path,
            expected["channel"],
            expected["time"],
            expected=expected,
            origin=origin,
            size=size,
        )
        return path, source, stamp, block

    def read_volume(self, client: SceneClient, *, image=None):
        """Read the verified full source without creating an editable tree.

        This can load the image in Atlas. The entire channel at the saved
        time point must fit in memory. For local probes use read_block.
        """
        size = tuple(self._config["source"]["volume_size"])
        return self.read_block(client, origin=(0, 0, 0), size=size, image=image)

    def read_block(self, client: SceneClient, *, origin, size, image=None):
        """Read a verified block in full image coordinates without creating an SWC."""
        path, source, _, block = self._locate(client, image, origin=origin, size=size)
        if not _matches(client, source["image_id"], "Image", path):
            raise RuntimeError("Image changed while reading the volume")
        return block

    def inspect_source(
        self,
        client: SceneClient,
        *,
        image=None,
        save_layer=None,
        trial_id=None,
        **options,
    ):
        """Request verified orthogonal views, optionally staging native saved-tree overlays."""
        trial = ()
        if trial_id is not None:
            if save_layer is None:
                raise ValueError("A saved trial requires a layer output")
            self._current_trial(trial_id)
            trial = self.trial_path(trial_id)
        path, source, stamp, block = self._locate(client, image)
        if save_layer is None:
            views = client.trace_inspect(**source, **options)
        else:
            graph = self.snapshot()
            views = client.trace_inspect_layers(
                **source,
                **options,
                nodes=zip(
                    (point[:3] for point in graph.xyzr), graph.parents, strict=True
                ),
                trial=(point[:3] for point in trial),
                save_layer=save_layer,
            )
        if (
            _file_stamp(path) != stamp
            or any(getattr(views.source, k) != value for k, value in source.items())
            or tuple(getattr(views.spacing, k) for k in "xyz") != tuple(block.spacing)
            or not _matches(client, source["image_id"], "Image", path)
        ):
            raise RuntimeError("Image changed while inspecting the source")
        return views

    def connect(self, client: SceneClient, *, image=None):
        """Restore a private tree. An optional relocated image must match exactly."""
        if self._client:
            raise RuntimeError("Already connected, open a new session to resume")
        path, source, stamp, _ = self._locate(client, image)
        version = _working_copy(client, self._swc().encode("ascii"), verify=True)
        # The location is specific to this machine. Keep the saved project portable.
        self._config = self._config | {"image": str(path)}
        self._bind(client, source, stamp, version)
        return self

    @contextmanager
    def _preview_session(self, client: SceneClient, *, image=None):
        """Evaluate candidates in a temporary session without leaving a new SWC.

        Use connect instead for edits. The working copy here is a read-only
        host for native previews. Trials remain in the original project.
        """
        path, source, stamp, _ = self._locate(client, image)
        with _temporary_tree(
            client, self._swc().encode("ascii"), verify=True
        ) as version:
            saved = self._child(self.branch, self.snapshot_id, None)
            saved._config = saved._config | {"image": str(path)}
            saved._bind(client, source, stamp, version)
            yield saved

    def tree(self):
        """Fetch the current SWC at its pinned Atlas revision."""
        return _tree(self._client, self.version)

    def branches(self):
        with self._db() as db:
            return dict(db.execute("SELECT name,head FROM branches ORDER BY name"))

    def history(self):
        """List this snapshot and its ancestors, newest first."""
        with self._db() as db:
            return [
                dict(row)
                for row in db.execute(
                    """
                WITH RECURSIVE lineage(id) AS (
                    SELECT ? UNION ALL
                    SELECT parent FROM snapshots JOIN lineage USING(id) WHERE parent IS NOT NULL
                )
                SELECT id,parent,note,created FROM snapshots JOIN lineage USING(id)
                ORDER BY id DESC""",
                    (self.snapshot_id,),
                )
            ]

    def _swc(self, snapshot_id=None):
        with self._db() as db:
            row = db.execute(
                "SELECT swc FROM snapshots WHERE id=?",
                (self.snapshot_id if snapshot_id is None else snapshot_id,),
            ).fetchone()
            if not row:
                raise KeyError("Unknown snapshot")
            return row[0]

    def snapshot_digest(self):
        """Distinguish trees with the same local branch and ID across projects."""
        return hashlib.sha256(self._swc().encode("ascii")).hexdigest()

    def snapshot(self, snapshot_id=None) -> TraceSnapshot:
        """Read the saved geometry for numerical review, even without Atlas."""
        xyzr, types, parents = [], [], []
        # Only read the canonical trace_swc_text format. Atlas handles external
        # SWC dialects and normalizes their IDs before storage.
        for line in self._swc(snapshot_id).splitlines()[1:]:
            index, kind, x, y, z, r, parent = line.split()
            if int(index) != len(xyzr) + 1 or not (
                parent == "-1" or 1 <= int(parent) <= len(xyzr)
            ):
                raise ValueError("Invalid snapshot node order or parent")
            xyzr.append((float(x), float(y), float(z), float(r)))
            types.append(int(kind))
            parents.append(None if parent == "-1" else int(parent) - 1)
        return TraceSnapshot(tuple(xyzr), tuple(types), tuple(parents))

    def trial_path(self, trial_id, *, include_parent=True):
        """Return XYZ and radius in native voxels, using the original attachment."""
        trial = self.trial(trial_id)
        result = trial["result"]
        if not result.get("chain"):
            raise ValueError("Trial has no fitted path")
        points = []
        if include_parent and "parent_index" in result:
            base = self.snapshot(trial["snapshot_id"])
            points.append(base.xyzr[int(result["parent_index"])])
        for point in result["chain"]:
            points.append((*_position(point), point.get("radius", 0.0)))
        return points

    def export(self, path, *, snapshot_id=None):
        """Export any saved snapshot without overwriting an existing file."""
        swc = self._swc(snapshot_id)
        with Path(path).open("x", encoding="ascii") as out:
            out.write(swc)

    def _add_branch(self, db, name, head):
        if db.execute(
            "SELECT 1 FROM branches WHERE name=?", (_require_text(name),)
        ).fetchone():
            raise ValueError(f"Branch {name!r} already exists")
        db.execute("INSERT INTO branches VALUES(?,?)", (name, head))

    def _child(self, name, head, version):
        # Pin the exact head published by this writer. Another process may
        # already be editing the new branch when our transaction returns.
        child = type(self)(self._path.parent, name)
        child._config = self._config
        child._snapshot_id = head
        if version is not None:
            child._bind(self.client, self._source, self._stamp, version)
        return child

    def fork(self, name, *, from_snapshot=None):
        """Branch at this checkpoint or one of its ancestors, keeping both histories."""
        head = self.snapshot_id if from_snapshot is None else from_snapshot
        if type(head) is not int or (
            head != self.snapshot_id
            and not any(row["id"] == head for row in self.history())
        ):
            raise ValueError("Choose a snapshot from this branch's history")
        with self._db(write=True) as db:
            self._add_branch(db, name, head)
            version = None
            if self._client is not None:
                if head == self.snapshot_id:
                    version = self.client.trace_duplicate(version=self.version).version
                else:
                    version = _working_copy(
                        self.client, self._swc(head).encode("ascii"), verify=True
                    )
        return self._child(name, head, version)

    def import_swc(self, path, *, name):
        """Read an external SWC in native image coordinates as a separate branch."""
        swc = Path(path).read_bytes()
        with self._db(write=True) as db:
            self._add_branch(db, name, self.snapshot_id)
            version = _working_copy(self.client, swc, verify=False)
            head = self._save(db, version, f"Imported {Path(path).name}", branch=name)
        return self._child(name, head, version)

    def _save(self, db, version, note, *, branch=None):
        from .scene_rpc import trace_swc_text

        tree = _tree(self.client, version)
        if not tree.nodes:
            raise ValueError("Cannot checkpoint an empty SWC")
        swc = trace_swc_text(tree)
        parent = self.snapshot_id if branch is None else None
        head = _insert_snapshot(db, parent, swc, note)
        db.execute(
            "UPDATE branches SET head=? WHERE name=?", (head, branch or self.branch)
        )
        return head

    def checkpoint(self, state, *, note):
        """Save a native edit explicitly, using the TraceState returned by Atlas."""
        if state.version.tree_id != self.version.tree_id:
            raise ValueError("Checkpoint belongs to a different working tree")
        with self._db(write=True) as db:
            head = self._save(db, state.version, _require_text(note))
        self._snapshot_id, self._version = head, deepcopy(state.version)

    def _record(self, params, proposals):
        rows = []
        with self._db(write=True) as db:
            for request, proposal in zip(params, proposals, strict=True):
                row = db.execute(
                    """INSERT INTO trials(branch,snapshot_id,params,result)
                                VALUES(?,?,?,?) RETURNING *""",
                    (
                        self.branch,
                        self.snapshot_id,
                        _json(request),
                        _json(_result(proposal)),
                    ),
                ).fetchone()
                rows.append(_trial(row))
        return rows

    def trace_seeds(
        self,
        seeds,
        *,
        independent=False,
        seed_radius=None,
        fit_scale=None,
        seed_relative=False,
        dense_output=False,
        z_to_xy_ratio=None,
    ):
        """Evaluate and retain every native candidate, including rejections."""
        seeds = [list(map(float, seed)) for seed in seeds]
        if z_to_xy_ratio is None:
            z_to_xy_ratio = self._config["z_to_xy_ratio"]
        options = {
            "seed_radius": seed_radius,
            "fit_scale": fit_scale,
            "seed_relative": seed_relative,
            "dense_output": dense_output,
            "z_to_xy_ratio": z_to_xy_ratio,
        }
        proposals = self.client.trace_seed_previews(
            **self.source,
            seeds=seeds,
            version=None if independent else self.version,
            evaluate_only=True,
            **options,
        )
        return self._record(
            [dict(seed=seed, independent=independent, **options) for seed in seeds],
            proposals,
        )

    def repeat_seed(self, trial_id, *, from_branch=None):
        """Refit an independent seed here. Return the new trial and exact agreement.

        The old fit may belong to an earlier checkpoint or another branch
        of this project. No placement, interval or decision carries over.
        """
        previous = (
            self
            if from_branch is None
            else type(self).open(self._path.parent, branch=from_branch)
        )
        trial = previous.trial(trial_id)
        params = trial["params"]
        if not params.get("independent"):
            raise ValueError(
                "Only independent seed trials can be repeated on a new host"
            )
        seed = params.pop("seed")
        (current,) = self.trace_seeds([seed], **params)
        return current, current["result"] == trial["result"]

    def explore_seeds(
        self,
        seeds,
        *,
        independent=False,
        fit_scales=None,
        seed_radii=None,
        seed_relative=False,
        dense_output=False,
        batch_size=1,
    ):
        """Yield saved native trials for every seed, scale and starting radius.

        The default makes one RPC per fit so even dense chains do not share
        a reply size limit. Completed batches survive an interrupted search.
        Omit either axis to use the native default for that parameter.
        """
        seeds = [tuple(map(float, seed)) for seed in seeds]
        if not seeds or any(
            len(s) != 3 or not all(map(math.isfinite, s)) for s in seeds
        ):
            raise ValueError("Expected one or more finite XYZ seeds")

        def settings(values):
            if values is None:
                return (None,)
            values = tuple(map(float, values))
            if not values or any(not math.isfinite(v) or v <= 0 for v in values):
                raise ValueError("Expected positive finite scales and radii")
            return values

        scales, radii = settings(fit_scales), settings(seed_radii)
        if not independent and (
            seed_relative or any(s not in (None, 1) for s in scales)
        ):
            raise ValueError("Wider or seed-relative fits require independent trials")
        initial = self.snapshot_id
        for batch in batched(seeds, batch_size):
            for scale, radius in product(scales, radii):
                # A Python caller may edit this session between yields.
                if self.snapshot_id != initial:
                    raise RuntimeError("Snapshot changed during seed exploration")
                yield from self.trace_seeds(
                    batch,
                    independent=independent,
                    fit_scale=scale,
                    seed_radius=radius,
                    seed_relative=seed_relative,
                    dense_output=dense_output,
                )

    def trace_to(
        self,
        *,
        parent_index,
        target,
        radius,
        method="smart",
        z_to_xy_ratio=None,
        via=(),
    ):
        """Save one native fit from a parent through any reviewed landmarks."""
        if z_to_xy_ratio is None and method.lower() != "plain":
            z_to_xy_ratio = self._config["z_to_xy_ratio"]
        params = {
            "parent_index": parent_index,
            "target": list(map(float, target)),
            "radius": radius,
            "method": method,
            "z_to_xy_ratio": z_to_xy_ratio,
        }
        if len(via):
            params["via"] = [list(map(float, point)) for point in via]
        proposal = self.client.trace_preview(
            **self.source, version=self.version, evaluate_only=True, **params
        )
        return self._record([params], [proposal])[0]

    def trial(self, trial_id):
        with self._db() as db:
            return _trial(
                db.execute(
                    "SELECT * FROM trials WHERE branch=? AND id=?",
                    (self.branch, trial_id),
                ).fetchone()
            )

    def trials(self):
        with self._db() as db:
            return [
                _trial(row)
                for row in db.execute(
                    "SELECT * FROM trials WHERE branch=? ORDER BY id", (self.branch,)
                )
            ]

    def decisions(self):
        with self._db() as db:
            rows = db.execute(
                """SELECT d.* FROM decisions d JOIN trials t ON t.id=d.trial_id
                                 WHERE t.branch=? ORDER BY d.id""",
                (self.branch,),
            )
            return [
                dict(row) | {"evidence": json.loads(row["evidence"])} for row in rows
            ]

    @staticmethod
    def _decide(db, trial_id, decision, reason, evidence, result_id=None):
        db.execute(
            """INSERT INTO decisions(trial_id,decision,reason,evidence,result_id)
                      VALUES(?,?,?,?,?)""",
            (trial_id, decision, reason, evidence, result_id),
        )

    def review(self, trial_id, *, decision, reason, evidence=None):
        """Keep the reviewer's evidence even when an alternative remains unresolved."""
        if decision not in ("deferred", "rejected"):
            raise ValueError("Use deferred or rejected, or accept a reviewed trial")
        trial = self.trial(trial_id)
        with self._db(write=True) as db:
            self._decide(
                db, trial["id"], decision, _require_text(reason), _json(evidence)
            )

    def _current_trial(self, trial_id):
        trial = self.trial(trial_id)
        if trial["snapshot_id"] != self.snapshot_id:
            raise ValueError("Trial belongs to an earlier snapshot")
        if trial["result"].get("rejection"):
            raise ValueError("Atlas rejected this trial")
        return trial

    def attach_trial(
        self, trial_id, *, parent_index, first, last, reason, evidence=None
    ):
        """Append a reviewed interval of an independent fit, in either direction.

        Indices are inclusive, starting at zero in the saved native chain.
        The reviewer chooses the connecting edge. Preserve the original fit,
        including radii, without refitting or joining other nearby fibers.
        """
        trial = self._current_trial(trial_id)
        if not trial["params"].get("independent"):
            raise ValueError("Select a saved independent seed trial")
        _require_text(reason)
        chain = trial["result"]["chain"]
        for index, count in (
            (first, len(chain)),
            (last, len(chain)),
            (parent_index, len(self.snapshot().parents)),
        ):
            if type(index) is not int or not 0 <= index < count:
                raise ValueError("Invalid parent or trial node index")
        evidence = _json(
            {
                "parent_index": parent_index,
                "first": first,
                "last": last,
                "review": evidence,
            }
        )
        direction = 1 if first <= last else -1
        nodes = []
        for index in range(first, last + direction, direction):
            point = chain[index]
            parent = (
                {"batch_parent_index": len(nodes) - 1}
                if nodes
                else {"parent_index": parent_index}
            )
            nodes.append(
                parent
                | {
                    "position": _position(point),
                    "radius": point["radius"],
                    "type": int(point.get("type", 0)),
                }
            )
        # Check the live image as well as the pinned host version before publishing.
        self._check_source()
        with self._db(write=True) as db:
            state = self.client.trace_append_nodes(version=self.version, nodes=nodes)
            head = self._save(db, state.version, reason)
            self._decide(db, trial["id"], "attached", reason, evidence, head)
        self._snapshot_id, self._version = head, deepcopy(state.version)

    def accept(
        self,
        trial_id,
        *,
        reason,
        evidence=None,
        as_branch=None,
        allow_disconnected=False,
    ):
        """Replay an exact trial, commit through Atlas and save the resulting SWC.

        Independent fits start their own named tree. A host edit advances only
        this branch. No saved token or old scene ID can authorize an edit.
        """
        trial = self._current_trial(trial_id)
        _require_text(reason)
        evidence = _json(evidence)
        params = trial["params"]
        independent = params.pop("independent", False)
        if independent != (as_branch is not None):
            raise ValueError("Only independent trials require a new branch name")
        version = None if independent else self.version
        preview = (
            self.client.trace_seed_preview
            if "seed" in params
            else self.client.trace_preview
        )
        proposal = preview(**self.source, version=version, **params)
        if _result(proposal) != trial["result"]:
            raise RuntimeError(
                "Atlas produced a different result, review a fresh trial"
            )
        # Serialize the head check, native edit and durable publication. A failed
        # write leaves the previous snapshot available even if Atlas already edited.
        with self._db(write=True) as db:
            if independent:
                self._add_branch(db, as_branch, self.snapshot_id)
            state = self.client.trace_commit(
                proposal=proposal, allow_disconnected=allow_disconnected
            )
            head = self._save(db, state.version, reason, branch=as_branch)
            self._decide(db, trial["id"], "accepted", reason, evidence, head)
        if independent:
            return self._child(as_branch, head, state.version)
        self._snapshot_id, self._version = head, deepcopy(state.version)
        return self
