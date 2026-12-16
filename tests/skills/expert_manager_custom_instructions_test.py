from __future__ import annotations

import json
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "assets/seed/skills/expert-management/expert-manager/scripts"))

from batch_create import create_one
from validate_expert import ValidationResult, validate_custom_instructions


def agent_item(name: str, **extra) -> dict:
    return {
        "name": name, "type": "agent", "displayName": "Writer",
        "profession": "Editor", "displayDescription": "Edits text",
        "instructions": "Edit carefully", "quickPrompts": ["Edit this"],
        **extra,
    }


class ExpertManagerCustomInstructionsTests(unittest.TestCase):
    # 触发场景:AI 引导新建专家时用户说了「回答先给结论」这类长期偏好,批量脚本带
    #          customInstructions 建专家。
    # 期望行为:写进 expert.json 顶层 customInstructions(去掉首尾空白),和专家编辑器
    #          「高级功能」页读写的是同一个字段;只有空白时不写这个键;类型不对时整个
    #          专家不落盘。
    # 回归:以前 batch_create 把 customInstructions 当未知键整条拒掉,AI 流程填不了。
    def test_batch_writes_custom_instructions_for_agents(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary) / "experts"
            ok, message = create_one(
                agent_item("with-custom", customInstructions="  Conclusion first.\n"), root)
            self.assertTrue(ok, message)
            manifest = json.loads((root / "with-custom" / "expert.json").read_text(encoding="utf-8"))
            self.assertEqual(manifest["customInstructions"], "Conclusion first.")

            ok, message = create_one(agent_item("blank-custom", customInstructions="  "), root)
            self.assertTrue(ok, message)
            manifest = json.loads((root / "blank-custom" / "expert.json").read_text(encoding="utf-8"))
            self.assertNotIn("customInstructions", manifest)

            ok, message = create_one(agent_item("bad-custom", customInstructions=["x"]), root)
            self.assertFalse(ok)
            self.assertIn("customInstructions", message)
            self.assertFalse((root / "bad-custom").exists())

    # 触发场景:批量定义里给专家团写了 customInstructions。
    # 期望行为:拒绝并说明原因(团队成员各用被引用专家自己的),不落盘。
    def test_batch_rejects_custom_instructions_on_teams(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary) / "experts"
            for name in ("lead-one", "member-one"):
                ok, message = create_one(agent_item(name), root)
                self.assertTrue(ok, message)
            team = {
                "name": "a-team", "type": "team", "displayName": "Team",
                "profession": "Team", "displayDescription": "Works together",
                "leadExpert": "lead-one", "memberExperts": ["member-one"],
                "quickPrompts": ["Go"], "customInstructions": "Team rule",
            }
            ok, message = create_one(team, root)
            self.assertFalse(ok)
            self.assertIn("customInstructions", message)
            self.assertFalse((root / "a-team").exists())

    # 触发场景:AI 直接改写已有专家的 expert.json 后跑 validate_expert.py。
    # 期望行为:单专家的字符串(含空串)通过;非字符串、超过 64 KiB(按 UTF-8 字节算,
    #          与 daemon 读取时的上限一致)、专家团里的非空值报错;专家团的空串放行。
    def test_validator_checks_type_size_and_team(self) -> None:
        for manifest, expert_type in [
            ({}, "agent"), ({"customInstructions": None}, "agent"),
            ({"customInstructions": ""}, "agent"),
            ({"customInstructions": "字" * 21845}, "agent"),
            ({"customInstructions": " "}, "team"),
        ]:
            result = ValidationResult()
            validate_custom_instructions(manifest, expert_type, result)
            self.assertTrue(result.is_valid, result.summary())
        for manifest, expert_type in [
            ({"customInstructions": 1}, "agent"),
            ({"customInstructions": "字" * 21846}, "agent"),
            ({"customInstructions": "Team rule"}, "team"),
        ]:
            result = ValidationResult()
            validate_custom_instructions(manifest, expert_type, result)
            self.assertFalse(result.is_valid, str(manifest)[:60])


if __name__ == "__main__":
    unittest.main()
