import json
from unittest.mock import Mock

from atlas_agent import chat_rpc_team as chat
from atlas_agent.responses_tool_loop import ToolLoopResult


def test_only_executor_can_change_the_scene_timeline_or_tasks(monkeypatch, tmp_path):
    scene = Mock()
    scene.wait_task.return_value = {"state": "READY"}
    monkeypatch.setattr(chat, "SceneClient", Mock(return_value=scene))
    monkeypatch.setattr(chat, "LLMClient", Mock(return_value=object()))
    monkeypatch.setattr(chat, "IntentResolver", Mock())
    registry = Mock(wraps=chat.scene_tools_and_dispatcher)
    monkeypatch.setattr(chat, "scene_tools_and_dispatcher", registry)
    phases = []
    writes = {
        "scene_cancel_task": {"task_id": 3},
        "scene_delete_task": {"task_id": 3},
        "animation_save_keyframe": {"animation_id": 9, "time": 1.0},
    }
    restricted = set(writes) | {
        "animation_batch",
        "scene_screenshot",
        "artifact_write_text",
        "python_write_and_run",
    }

    def run_phase(*, tools, dispatch, input_items, **kwargs):
        runtime = registry.call_args.kwargs["runtime_state"]
        phase = runtime["phase"]
        phases.append(phase)
        advertised = {t["function"]["name"] for t in tools if t["type"] == "function"}
        assert {
            "scene_wait_task",
            "update_plan",
            "verification_set_requirements",
        } <= advertised
        assert json.loads(dispatch("scene_wait_task", '{"task_id": 3}'))["ok"]
        if phase == "Executor":
            assert restricted <= advertised
            for name, args in writes.items():
                assert json.loads(dispatch(name, json.dumps(args)))["ok"]
        else:
            assert restricted.isdisjoint(advertised)
            # Composite tools use the runtime proxy for their nested calls.
            for name in restricted:
                args = json.dumps(writes.get(name, {}))
                for result in (
                    dispatch(name, args),
                    runtime["dispatch_proxy"](f" {name} ", args),
                ):
                    error = json.loads(result)
                    assert not error["ok"] and f"phase={phase}" in error["error"]

        status = "completed" if phase == "Executor" else "in_progress"
        plan = {"plan": [{"step": "Check task", "status": status}]}
        assert json.loads(dispatch("update_plan", json.dumps(plan)))["ok"]
        policy = {"all_of": [{"any_of": ["tool"]}]}
        requirements = {"steps": [{"step": "Check task", "policy": policy}]}
        assert json.loads(
            dispatch("verification_set_requirements", json.dumps(requirements))
        )["ok"]
        calls = [{"name": "update_plan"}, {"name": "verification_set_requirements"}]
        return ToolLoopResult("Done", [], calls, input_items)

    monkeypatch.setattr(chat, "run_responses_tool_loop", run_phase)
    team = chat.ChatTeam(
        address="unused",
        api_key="",
        model="offline",
        atlas_dir=str(tmp_path),
        session_dir=str(tmp_path),
        enable_codegen=True,
        reasoning_effort=None,
        reasoning_summary=None,
        text_verbosity=None,
    )
    team.turn("Check task", emit_to_stdout=False)
    assert phases == ["Planner", "PlanRefiner", "Executor"]
    scene.cancel_task.assert_called_once_with(3)
    scene.delete_task.assert_called_once_with(3)
    scene.add_key_frame.assert_called_once()
