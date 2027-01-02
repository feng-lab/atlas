"""Plan Atlas timeline edits from saved animation data or one live track."""

import itertools
import math
from collections.abc import Callable
from dataclasses import dataclass, field
from typing import Any


@dataclass
class KeyRangePlan:
    """A preflight result and the arguments for one SceneClient.batch call.

    An unsuccessful result or a no-op has empty operation lists. Planning never
    modifies the input or commits edits. Apply only to the reviewed snapshot.
    """

    result: dict[str, Any]
    set_keys: list[dict] = field(default_factory=list)
    remove_keys: list[dict] = field(default_factory=list)


def _failure(error: str, **details: Any) -> KeyRangePlan:
    return KeyRangePlan({"ok": False, "error": error, **details})


_GROUP_NAMES = {1: "Background", 2: "Axis", 3: "Lighting"}
_CAMERA_TCB = {
    "posTension": "pos_tension",
    "posContinuity": "pos_continuity",
    "posBias": "pos_bias",
    "rotTension": "rot_tension",
    "rotContinuity": "rot_continuity",
    "rotBias": "rot_bias",
}

# Z3DAnimationDoc::removeKey removes the first key strictly within this distance.
_REMOVE_EPSILON_SECONDS = 1e-6


@dataclass(frozen=True)
class _Key:
    time: float
    easing: str
    value: Any
    camera_tcb: dict[str, float]


def _saved_keys(animation: dict, target_id: int, json_key: str) -> list[dict]:
    animation = animation.get("Animation3D", animation)
    if target_id == 0:
        track = animation.get("Camera 3DCamera")
    else:
        name = _GROUP_NAMES.get(target_id, str(target_id))
        if target_id == 3 and name not in animation:
            name = "Global"
        group = animation.get(name)
        track = group.get(json_key) if isinstance(group, dict) else None
    return track.get("keys", []) if isinstance(track, dict) else []


def _read_keys(rows: list[dict], *, camera: bool) -> list[_Key]:
    keys = []
    times = set()
    for row in rows:
        if not isinstance(row, dict) or "time" not in row or "value" not in row:
            raise ValueError("expected a key with time and value")
        time = float(row["time"])
        if not math.isfinite(time) or time < 0:
            raise ValueError("source key times must be finite and nonnegative")
        if time in times:
            raise ValueError("source track contains duplicate key times")
        times.add(time)
        tcb = {}
        if camera:
            for field_name, field_key in _CAMERA_TCB.items():
                if field_name in row:
                    value = float(row[field_name])
                    if not -1 <= value <= 1:
                        raise ValueError(f"camera key {field_name} must be in [-1, 1]")
                    tcb[field_key] = value
        keys.append(_Key(time, str(row.get("type", "Linear")), row["value"], tcb))
    return keys


def _skip_conflicts(
    proposed: list[tuple[_Key, float]],
    occupied: list[float],
    tol: float,
    *,
    duplicate: bool,
    pivot: float | None,
    reverse: bool,
) -> tuple[list[tuple[_Key, float]], list[float | dict]]:
    skipped = []
    # Visit moving keys in the order that vacates destinations first.
    # A skipped key keeps its original time occupied for later moves.
    if pivot is not None:
        above = [p for p in proposed if p[0].time >= pivot]
        below = [p for p in proposed if p[0].time < pivot]
        above.sort(key=lambda p: p[0].time, reverse=reverse)
        below.sort(key=lambda p: p[0].time, reverse=not reverse)
        proposed = above + below
    elif not duplicate:
        proposed.sort(key=lambda p: p[0].time, reverse=reverse)

    accepted = []
    for key, target in proposed:
        if any(abs(target - t) <= tol for t in occupied):
            skipped.append({"from": key.time, "to": target} if duplicate else key.time)
            if not duplicate:
                occupied.append(key.time)
        else:
            accepted.append((key, target))
            if not duplicate:
                occupied.append(target)
    return accepted, skipped


@dataclass(frozen=True, kw_only=True)
class KeyRange:
    """An inclusive time range on one Atlas track, in seconds.

    Use target_id=0 for the camera. For a group or object, supply the resolved
    json_key. Pass a saved Animation3D dictionary (saved object IDs) or the
    list of complete key dictionaries for one live track (bound object ID).
    Saved IDs can differ from live IDs after reloading a document. Plan from
    the live track before submitting a batch to that document.

    Conflicts fail by default, with "skip" and "overwrite" available explicitly.
    Set include_times to review individual changes.
    """

    target_id: int
    t0: float
    t1: float
    json_key: str = ""
    tolerance: float = 1e-3
    on_conflict: str = "error"
    include_times: bool = False

    def plan_shift(self, animation: dict | list[dict], *, delta: float) -> KeyRangePlan:
        """Move all selected keys by a common signed offset."""
        if not math.isfinite(delta):
            return _failure("delta must be finite")
        return self._plan(
            animation,
            "shift",
            lambda t: t + delta,
            {"delta": delta},
            reverse=delta >= 0,
        )

    def plan_scale(
        self, animation: dict | list[dict], *, scale: float, anchor: str = "t0"
    ) -> KeyRangePlan:
        """Scale around the earlier endpoint or the center of the range."""
        if not math.isfinite(scale):
            return _failure("scale must be finite")
        if scale <= 0:
            return _failure("scale must be > 0")
        anchor = "center" if str(anchor).strip().lower() == "center" else "t0"
        pivot = (
            min(self.t0, self.t1) if anchor == "t0" else self.t0 * 0.5 + self.t1 * 0.5
        )
        return self._plan(
            animation,
            "scale",
            lambda t: pivot + (t - pivot) * scale,
            {"scale": scale, "anchor": anchor},
            pivot=pivot,
            reverse=scale > 1,
        )

    def plan_duplicate(
        self, animation: dict | list[dict], *, dest_t0: float
    ) -> KeyRangePlan:
        """Copy keys to a new range, preserving offsets from the earlier endpoint."""
        if not math.isfinite(dest_t0):
            return _failure("dest_t0 must be finite")
        start = min(self.t0, self.t1)
        return self._plan(
            animation,
            "duplicate",
            lambda t: dest_t0 + (t - start),
            {"dest_t0": dest_t0},
        )

    def _plan(
        self,
        animation: dict | list[dict],
        operation: str,
        transform: Callable[[float], float],
        parameters: dict[str, Any],
        *,
        pivot: float | None = None,
        reverse: bool = False,
    ) -> KeyRangePlan:
        tol = self.tolerance
        if not all(map(math.isfinite, (self.t0, self.t1, tol))):
            return _failure("range bounds and tolerance must be finite")
        if tol < 0:
            return _failure("tolerance must be >= 0")
        track = {
            "id": self.target_id,
            "json_key": self.json_key if self.target_id else "",
        }
        duplicate = operation == "duplicate"
        action = "created" if duplicate else "moved"
        result = {
            "ok": True,
            **track,
            action: 0,
            "skipped": 0,
            "overwritten": 0,
            **parameters,
        }
        if pivot is not None and abs(parameters["scale"] - 1.0) < 1e-12:
            return KeyRangePlan(result)
        if self.target_id and not self.json_key:
            return _failure("json_key or name required")

        rows = (
            _saved_keys(animation, self.target_id, self.json_key)
            if isinstance(animation, dict)
            else animation
        )
        try:
            keys = _read_keys(rows, camera=self.target_id == 0)
        except (TypeError, ValueError, OverflowError) as exc:
            return _failure(f"invalid timeline data: {exc}")
        start, end = sorted((self.t0, self.t1))
        proposed = []
        occupied = []
        for key in keys:
            selected = start - tol <= key.time <= end + tol
            if duplicate or not selected:
                occupied.append(key.time)
            if selected:
                target = transform(key.time)
                if not math.isfinite(target):
                    return _failure(
                        f"{operation} produces non-finite key time", time=key.time
                    )
                if target < 0:
                    details = (
                        parameters
                        if pivot is None
                        else {"scale": parameters["scale"], "anchor_time": pivot}
                    )
                    return _failure(
                        f"{operation} produces negative key time",
                        time=key.time,
                        new_time=target,
                        **details,
                    )
                proposed.append((key, target))
        if not proposed:
            return KeyRangePlan(result)

        policy = str(self.on_conflict).strip().lower()
        skipped = []
        overwritten = []
        if policy == "skip":
            proposed, skipped = _skip_conflicts(
                proposed,
                occupied,
                tol,
                duplicate=duplicate,
                pivot=pivot,
                reverse=reverse,
            )
        else:
            if not duplicate:
                proposed.sort(key=lambda p: p[1])
                for (_, previous), (_, target) in itertools.pairwise(proposed):
                    if abs(target - previous) <= tol:
                        return _failure(
                            f"{operation} would place multiple keys at the same time (within tolerance)",
                            tolerance=tol,
                            times=[previous, target],
                        )

            if policy == "overwrite":
                # Remove each existing key once and preserve snapshot order.
                overwritten = [
                    t
                    for t in occupied
                    if any(abs(t - target) <= tol for _, target in proposed)
                ]
            else:
                conflicts = []
                for _, target in proposed:
                    matches = [t for t in occupied if abs(t - target) <= tol]
                    if duplicate and matches:
                        conflicts.append(
                            {"new_time": target, "existing_times": matches}
                        )
                    else:
                        conflicts.extend(
                            {"new_time": target, "existing_time": t} for t in matches
                        )
                if conflicts:
                    return _failure(
                        f"{operation} conflicts with existing keys (use on_conflict=overwrite or skip)",
                        tolerance=tol,
                        conflicts=conflicts,
                    )

        remove_keys = [{**track, "time": t} for t in overwritten]
        if not duplicate:
            remove_keys.extend({**track, "time": key.time} for key, _ in proposed)
        # Distinct offsets can round to the same target at large absolute times.
        # Native insertion replaces an exact match, even if no overwrite was planned.
        targets = {target for _, target in proposed}
        if len(targets) != len(proposed):
            return _failure(f"{operation} would place multiple keys at the same time")
        removed = {row["time"] for row in remove_keys}
        times = {key.time for key in keys}
        if targets & (times - removed):
            return _failure(f"{operation} would overwrite a retained key")
        if removed:
            for earlier, later in itertools.pairwise(sorted(times)):
                if (
                    later - earlier < _REMOVE_EPSILON_SECONDS
                    and later in removed
                    and earlier not in removed
                ):
                    return _failure(
                        "removal could delete a neighboring key", times=[earlier, later]
                    )
            # The native first-match rule requires removing earlier neighbors first.
            remove_keys.sort(key=lambda row: row["time"])
        set_keys = [
            {
                **track,
                "time": target,
                "easing": key.easing,
                "value": key.value,
                **({"camera_tcb": key.camera_tcb} if key.camera_tcb else {}),
            }
            for key, target in proposed
        ]
        result[action] = len(set_keys)
        result["skipped"] = len(skipped)
        result["overwritten"] = len(overwritten)
        if proposed and pivot is not None:
            result["anchor_time"] = pivot
        if self.include_times:
            if proposed:
                result[f"{action}_mappings"] = [
                    {"from": key.time, "to": target} for key, target in proposed
                ]
            result["skipped_mappings" if duplicate else "skipped_times"] = skipped
            if proposed:
                result["overwritten_times"] = overwritten
        return KeyRangePlan(result, set_keys, remove_keys)
