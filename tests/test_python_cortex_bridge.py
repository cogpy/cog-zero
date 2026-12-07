"""End-to-end tests for agentzero.cortex_bridge + native Cog0Agent dual-hemisphere FFI."""

import json
import os
import unittest

from agentzero.cog0_client import Cog0Agent
from agentzero.cortex_bridge import (
    LocalCortexOrchestrator,
    ScopedMessage,
    export_scoped_session_jsonl,
    validate_scoped_role,
)


def _find_capi_lib():
    for rel in (
        "standalone/build-release/libcog0_capi.so",
        "standalone/build/libcog0_capi.so",
    ):
        if os.path.isfile(rel):
            return rel
    return None


class TestPythonCortexBridge(unittest.TestCase):
    def test_scoped_role_validation_and_jsonl(self):
        self.assertEqual(validate_scoped_role("ast[org]", ["org"]), "assistant")
        self.assertEqual(validate_scoped_role("usr[team]", ["org", "team"]), "user")
        self.assertEqual(validate_scoped_role("system", ["org", "team"]), "system")
        self.assertEqual(
            validate_scoped_role("critic[team]", ["org", "team"], aliases={"critic": "assistant"}),
            "assistant",
        )

        # Strict innermost-scope enforcement
        with self.assertRaises(ValueError):
            validate_scoped_role("usr[org]", ["org", "team"])
        with self.assertRaises(ValueError):
            validate_scoped_role("ast[org]", [])
        with self.assertRaises(ValueError):
            validate_scoped_role("unknown_role", ["org"])

        line = export_scoped_session_jsonl(
            "sess-42",
            [
                ScopedMessage("sys[org]", "Policy.", ["org"]),
                ScopedMessage("usr[org]", "Status?", ["org"]),
                ScopedMessage("ast[org]", "All green.", ["org"]),
            ],
            group_id="grp-org",
        )
        obj = json.loads(line)
        self.assertEqual(obj["session_id"], "sess-42")
        self.assertEqual(obj["group_id"], "grp-org")
        self.assertEqual(len(obj["messages"]), 3)
        self.assertEqual(obj["messages"][2]["kind"], "assistant")
        self.assertEqual(obj["messages"][2]["scope"], ["org"])

    def test_local_cortex_orchestrator_with_native_cog0(self):
        lib = _find_capi_lib()
        self.assertIsNotNone(lib, "libcog0_capi.so not built")

        def mock_cortex(_messages):
            return (
                "FACT SolarGrid\n"
                "INHERITS SolarGrid CleanEnergy\n"
                "INHERITS CleanEnergy CriticalInfra\n"
                "CONTRADICTS GridStable Blackout\n"
                "BEAT Dawn\n"
                "BEAT Hunt\n"
                "BEAT Feast\n"
                "BEAT Rest\n"
            )

        with Cog0Agent("py-cortex-test", lib_path=lib) as agent:
            orch = LocalCortexOrchestrator(agent, callback=mock_cortex)
            res = {}
            for _ in range(4):
                res = orch.orchestrate_turn("Check grid status", scope=["org", "energy"])

            self.assertTrue(agent.has_concept("SolarGrid"))
            proof = agent.prove_inherits("SolarGrid", "CriticalInfra")
            self.assertTrue(proof["proved"])
            self.assertEqual(len(proof["steps"]), 2)
            self.assertEqual(res["prediction"], "Dawn")
            self.assertEqual(res["metrics"]["neuro_symbolic"]["steps"], 16)

            exported = json.loads(orch.export_transcript_jsonl("energy-sess-1"))
            self.assertEqual(len(exported["messages"]), 8)
            self.assertEqual(exported["messages"][0]["role"], "usr[energy]")
            self.assertEqual(exported["messages"][1]["role"], "ast[energy]")
            self.assertEqual(exported["messages"][1]["kind"], "assistant")
            self.assertEqual(exported["messages"][1]["scope"], ["org", "energy"])


if __name__ == "__main__":
    unittest.main()
