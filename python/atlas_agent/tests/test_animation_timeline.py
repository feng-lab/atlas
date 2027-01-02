"""Timeline planning and the legacy tool boundary, without a running Atlas."""

import json
from copy import deepcopy
from types import SimpleNamespace
from unittest.mock import Mock

import pytest
from atlas_agent.animation_timeline import KeyRange


def _camera(*times):
    return {
        "Camera 3DCamera": {
            "keys": [
                {"time": t, "type": "Switch", "value": {"position": [t, 2, 3]}}
                for t in times
            ],
        },
    }


def _listed(rows):
    return SimpleNamespace(
        keys=[
            SimpleNamespace(time=k["time"], type="3DCamera", value_json=json.dumps(k))
            for k in rows
        ]
    )


def test_shift_reversed_range_preserves_easing_and_values_without_mutation():
    animation = _camera(4, 1.9999, 1, 7)
    before = deepcopy(animation)
    keys = KeyRange(target_id=0, t0=4, t1=2, include_times=True)
    plan = keys.plan_shift(animation, delta=1)
    assert animation == before
    assert plan.result == {
        "ok": True,
        "id": 0,
        "json_key": "",
        "moved": 2,
        "skipped": 0,
        "overwritten": 0,
        "delta": 1,
        "moved_mappings": [{"from": 1.9999, "to": 1.9999 + 1}, {"from": 4, "to": 5}],
        "skipped_times": [],
        "overwritten_times": [],
    }
    assert [key["time"] for key in plan.remove_keys] == [1.9999, 4]
    assert plan.set_keys[-1] == {
        "id": 0,
        "json_key": "",
        "time": 5,
        "easing": "Switch",
        "value": {"position": [4, 2, 3]},
    }


@pytest.mark.parametrize(("delta", "skipped"), [(1, [3, 2, 1]), (-1, [1, 2, 3])])
def test_shift_skip_reserves_each_skipped_source(delta, skipped):
    keys = KeyRange(target_id=0, t0=1, t1=3, on_conflict="skip", include_times=True)
    plan = keys.plan_shift(_camera(0, 1, 2, 3, 4), delta=delta)
    assert plan.result["skipped_times"] == skipped
    assert plan.result["moved"] == 0
    assert plan.set_keys == plan.remove_keys == []


def test_scale_around_center_keeps_skipped_sources_on_both_sides():
    keys = KeyRange(target_id=0, t0=4, t1=2, on_conflict="skip", include_times=True)
    plan = keys.plan_scale(_camera(1, 2, 2.5, 3, 3.5, 4, 5), scale=2, anchor="center")
    assert plan.result["anchor_time"] == 3
    assert plan.result["skipped_times"] == [4, 3.5, 2, 2.5]
    assert plan.result["moved_mappings"] == [{"from": 3, "to": 3}]


def test_overwrite_cannot_merge_two_scaled_sources():
    keys = KeyRange(target_id=0, t0=1, t1=2, on_conflict="overwrite", tolerance=0.25)
    plan = keys.plan_scale(_camera(1, 2), scale=0.25)
    assert not plan.result["ok"]
    assert plan.result["times"] == [1, 1.25]
    assert plan.set_keys == plan.remove_keys == []


@pytest.mark.parametrize(
    ("target_id", "group"),
    [(1, "Background"), (2, "Axis"), (3, "Lighting"), (3, "Global"), (45, "45")],
)
def test_duplicate_preserves_offsets_from_range_start_and_overwrites_only_conflicts(
    target_id, group
):
    animation = {
        group: {
            "opacity": {
                "keys": [
                    {"time": 2, "value": 0.25},
                    {"time": 3, "value": 1.0},
                    {"time": 6, "value": 0.5},
                ]
            }
        }
    }
    keys = KeyRange(
        target_id=target_id,
        json_key="opacity",
        t0=3,
        t1=1,
        on_conflict="overwrite",
        include_times=True,
    )
    plan = keys.plan_duplicate(animation, dest_t0=4)
    assert plan.result["overwritten_times"] == [6]
    assert plan.remove_keys == [{"id": target_id, "json_key": "opacity", "time": 6}]
    assert [(k["time"], k["value"], k["easing"]) for k in plan.set_keys] == [
        (5, 0.25, "Linear"),
        (6, 1.0, "Linear"),
    ]


def test_duplicate_checks_source_times_and_reports_every_conflict():
    keys = KeyRange(target_id=0, t0=1, t1=2)
    plan = keys.plan_duplicate(_camera(1, 2, 2.0005, 3), dest_t0=2)
    assert not plan.result["ok"]
    assert plan.result["conflicts"] == [
        {"new_time": 2, "existing_times": [2, 2.0005]},
        {"new_time": 3, "existing_times": [3]},
        {"new_time": 3.0005, "existing_times": [3]},
    ]
    assert plan.set_keys == plan.remove_keys == []


def test_negative_target_fails_the_whole_plan():
    keys = KeyRange(target_id=0, t0=0, t1=4, on_conflict="skip")
    plan = keys.plan_scale(_camera(4, 0), scale=2, anchor="center")
    assert plan.result == {
        "ok": False,
        "error": "scale produces negative key time",
        "time": 0,
        "new_time": -2,
        "scale": 2,
        "anchor_time": 2,
    }
    assert plan.set_keys == plan.remove_keys == []


@pytest.mark.parametrize(
    ("operation", "params", "times"),
    [
        ("shift", {"delta": 1}, [2, 3]),
        ("scale", {"scale": 2}, [1, 3]),
        ("duplicate", {"dest_t0": 5}, [5, 6]),
    ],
)
def test_legacy_tool_reads_live_track_and_commits_exactly_one_batch(
    operation, params, times
):
    from atlas_agent.agent_team.tool_modules.animation_tools import handle

    ctx = Mock()
    ctx.resolve_json_key.return_value = "opacity"

    ctx.client.list_keys.return_value = _listed(
        [
            {"time": 1, "type": "InQuad", "value": 0},
            {"time": 2, "type": "Linear", "value": 1},
        ]
    )
    ctx.client.batch.return_value = False
    args = {"animation_id": 11, "id": 42, "name": "Opacity", "t0": 1, "t1": 2, **params}
    result = json.loads(handle(f"animation_{operation}_keys_range", args, ctx))
    assert result["ok"] is False
    ctx.client.save_animation.assert_not_called()
    ctx.client.list_keys.assert_called_once_with(
        animation_id=11, target_id=42, json_key="opacity", include_values=True
    )
    ctx.client.batch.assert_called_once()
    call = ctx.client.batch.call_args.kwargs
    assert call["animation_id"] == 11 and call["commit"] is True
    assert [k["time"] for k in call["set_keys"]] == times
    assert [k["easing"] for k in call["set_keys"]] == ["InQuad", "Linear"]
    assert all(k["json_key"] == "opacity" and k["id"] == 42 for k in call["set_keys"])
    assert [k["time"] for k in call["remove_keys"]] == (
        [] if operation == "duplicate" else [1, 2]
    )


@pytest.mark.parametrize(
    ("operation", "params", "ok", "read_track"),
    [
        ("scale", {"scale": 1}, True, False),
        ("shift", {"delta": 1, "tolerance": -1}, False, False),
        ("shift", {"delta": 3}, False, True),
        ("duplicate", {"dest_t0": 1, "on_conflict": "skip"}, True, True),
    ],
)
def test_legacy_tool_never_submits_an_error_or_no_op(operation, params, ok, read_track):
    from atlas_agent.agent_team.tool_modules.animation_tools import handle

    ctx = Mock()

    ctx.client.list_keys.return_value = _listed(
        _camera(1, 2, 4)["Camera 3DCamera"]["keys"]
    )
    args = {"animation_id": 11, "id": 0, "t0": 1, "t1": 2, **params}
    result = json.loads(handle(f"animation_{operation}_keys_range", args, ctx))
    assert result["ok"] is ok
    ctx.client.save_animation.assert_not_called()
    assert ctx.client.list_keys.called is read_track
    ctx.client.batch.assert_not_called()


def test_lighting_precedes_legacy_global():
    snapshot = {
        "Animation3D": {
            "Lighting": {"Depth Float": {"keys": [{"time": 0, "value": 0.5}]}},
            "Global": {"Depth Float": {"keys": [{"time": 0, "value": 0.8}]}},
        }
    }
    keys = KeyRange(target_id=3, json_key="Depth Float", t0=0, t1=0)
    assert keys.plan_shift(snapshot, delta=1).set_keys[0]["value"] == 0.5


def test_camera_shape_controls_survive_a_live_edit():
    from atlas_agent.agent_team.tool_modules.animation_tools import handle

    ctx = Mock()
    row = _camera(1)["Camera 3DCamera"]["keys"][0]
    row.update(
        posTension=0.1,
        posContinuity=-0.2,
        posBias=0.3,
        rotTension=0.4,
        rotContinuity=-0.5,
        rotBias=0.6,
    )
    ctx.client.list_keys.return_value = _listed([row])
    args = {"animation_id": 11, "id": 0, "t0": 1, "t1": 1, "delta": 3}
    result = json.loads(handle("animation_shift_keys_range", args, ctx))
    assert result["ok"] is True
    assert ctx.client.batch.call_args.kwargs["set_keys"][0]["camera_tcb"] == {
        "pos_tension": 0.1,
        "pos_continuity": -0.2,
        "pos_bias": 0.3,
        "rot_tension": 0.4,
        "rot_continuity": -0.5,
        "rot_bias": 0.6,
    }


def test_malformed_live_key_aborts_before_writing():
    from atlas_agent.agent_team.tool_modules.animation_tools import handle

    ctx = Mock()
    ctx.client.list_keys.return_value = _listed([{"time": 1, "value": 0.5}])
    args = {"animation_id": 11, "id": 0, "t0": 1, "t1": 1, "delta": 3}
    result = json.loads(handle("animation_shift_keys_range", args, ctx))
    assert result["ok"] is False
    ctx.client.batch.assert_not_called()


@pytest.mark.parametrize("bad", [float("nan"), float("inf"), float("-inf")])
def test_nonfinite_input_never_produces_a_batch(bad):
    animation = _camera(0, 1, 2)
    keys = KeyRange(target_id=0, t0=0, t1=1)
    for plan in [
        keys.plan_shift(animation, delta=bad),
        keys.plan_scale(animation, scale=bad),
        keys.plan_duplicate(animation, dest_t0=bad),
        keys.plan_shift(_camera(0, bad), delta=1),
        KeyRange(target_id=0, t0=bad, t1=1).plan_shift(animation, delta=1),
        KeyRange(target_id=0, t0=0, t1=1, tolerance=bad).plan_shift(animation, delta=1),
    ]:
        assert not plan.result["ok"]
        assert plan.set_keys == plan.remove_keys == []
        json.dumps(plan.result, allow_nan=False)


def test_finite_inputs_that_overflow_are_rejected():
    keys = KeyRange(target_id=0, t0=0, t1=1e308)
    plan = keys.plan_scale(_camera(0, 1e308), scale=2)
    assert not plan.result["ok"]
    assert plan.set_keys == plan.remove_keys == []


@pytest.mark.parametrize("on_conflict", ["error", "skip", "overwrite"])
def test_duplicate_cannot_round_two_offsets_to_one_time(on_conflict):
    keys = KeyRange(target_id=0, t0=0, t1=1, on_conflict=on_conflict)
    plan = keys.plan_duplicate(_camera(0, 1), dest_t0=1e16)
    assert not plan.result["ok"]
    assert plan.set_keys == plan.remove_keys == []
    assert keys.plan_duplicate(_camera(0, 0.0001), dest_t0=2).result["created"] == 2


def test_submicrosecond_removal_cannot_delete_an_unselected_neighbor():
    keys = KeyRange(target_id=0, t0=1, t1=1, tolerance=0)
    plan = keys.plan_shift(_camera(0.9999995, 1), delta=1)
    assert not plan.result["ok"]
    assert plan.set_keys == plan.remove_keys == []
    both = KeyRange(target_id=0, t0=0, t1=1, tolerance=0, on_conflict="skip")
    assert [
        r["time"] for r in both.plan_shift(_camera(0.9999995, 1), delta=1).remove_keys
    ] == [0.9999995, 1]


def test_batch_preserves_camera_controls_on_the_wire(tmp_path):
    import runpy
    from pathlib import Path
    from types import SimpleNamespace
    from unittest.mock import patch

    from atlas_agent.scene_rpc import SceneClient, _compile_proto

    proto = Path(__file__).resolve().parents[3] / "src/protos/scene.proto"
    _compile_proto(proto, tmp_path)
    pb = SimpleNamespace(**runpy.run_path(str(tmp_path / "scene_pb2.py")))
    rpc = Mock()
    with patch.object(SceneClient, "__post_init__", return_value=None):
        client = SceneClient(_pb2=pb, _stub=rpc, strict_schema_validation=False)
    client.ensure_view = Mock()
    client._logger = Mock()
    client._camera_param_json_key = "Camera 3DCamera"
    rpc.ListKeys.return_value = pb.KeysResponse()
    tcb = {"pos_tension": 0.5, "rot_bias": -0.25}
    key = {"id": 0, "time": 1, "value": {}, "camera_tcb": tcb}
    assert client.batch(
        animation_id=11, set_keys=[key, {"id": 0, "time": 2, "value": {}}]
    )
    first, second = rpc.Batch.call_args.args[0].set_keys
    assert first.camera_tcb == pb.CameraKeyTcb(**tcb)
    assert not second.HasField("camera_tcb")
    with pytest.raises(ValueError):
        client.batch(animation_id=11, set_keys=[key | {"id": 3}])
    for value in (1.5, float("nan")):
        with pytest.raises(ValueError):
            client.batch(
                animation_id=11, set_keys=[key | {"camera_tcb": {"pos_bias": value}}]
            )
    rpc.Batch.assert_called_once()


def test_saved_animation_inspection_needs_no_chat_or_rpc(tmp_path):
    import subprocess
    import sys
    from pathlib import Path

    data = tmp_path / "scene.animation3d"
    lighting = {"Light Float": {"keys": [{"time": 1, "value": 1}]}}
    data.write_text(json.dumps({"Animation3D": {"Lighting": lighting}}))
    src = Path(__file__).resolve().parents[1] / "src"
    script = """
import sys
from pathlib import Path
sys.path.insert(0,sys.argv[1])
from atlas_agent.describe import load_animation, summarize_animation
from atlas_agent.animation_timeline import KeyRange
animation = load_animation(Path(sys.argv[2]))
assert 'Lighting' in summarize_animation(animation, {})
track = KeyRange(target_id=3, json_key='Light Float', t0=0, t1=2)
assert track.plan_shift(animation, delta=1).set_keys[0]['time'] == 2
assert not {'atlas_agent.agent_team','grpc','openai'}.intersection(sys.modules)
"""
    subprocess.run([sys.executable, "-B", "-S", "-c", script, src, data], check=True)
