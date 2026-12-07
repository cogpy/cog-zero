#!/usr/bin/env python3
"""
End-to-end Python test suite for cog0 native C API (libcog0_capi.so)
and cog0-bridge (libcog0-bridge.so).
"""

import os
import socket
import sys
import threading
import time
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from agentzero.cog0_client import Cog0Agent, Cog0Bridge


class TestCog0NativeAgent(unittest.TestCase):
    def test_lifecycle_goals_percepts_cycles(self):
        with Cog0Agent(name="py-agent", cycle_interval_ms=20) as agent:
            self.assertTrue(len(agent.version) > 0)
            self.assertTrue(agent.set_goal("explore", "Explore environment", 0.9))
            agent.add_concept("OpenCog")
            self.assertTrue(agent.has_concept("OpenCog"))
            self.assertFalse(agent.has_concept("NonExistent"))

            agent.add_percept("sensor", "sky is blue", 0.95)
            agent.run_cycles(3)

            self.assertEqual(agent.cycle_count, 3)
            self.assertGreater(agent.atom_count, 0)
            self.assertTrue(agent.has_concept("AgentProperty:goal-driven"))
            self.assertTrue(agent.has_concept("AttentionFlag:high-salience"))

            report = agent.status_report()
            self.assertIn("py-agent", report)
            self.assertIn("Cycles run: 3", report)

    def test_background_start_stop(self):
        with Cog0Agent(name="bg-agent", cycle_interval_ms=10) as agent:
            self.assertFalse(agent.is_running)
            agent.start()
            time.sleep(0.08)
            self.assertTrue(agent.is_running)
            agent.stop()
            self.assertFalse(agent.is_running)
            self.assertGreaterEqual(agent.cycle_count, 1)

    def test_backward_chaining_proof_and_state_migration(self):
        with Cog0Agent(name="py-proof-src", cycle_interval_ms=10) as src:
            self.assertTrue(src.add_inheritance("Poodle", "Dog", 0.95, 0.95))
            self.assertTrue(src.add_inheritance("Dog", "Mammal", 0.95, 0.95))
            self.assertTrue(src.add_inheritance("Mammal", "Animal", 0.95, 0.95))

            proof = src.prove_inherits("Poodle", "Animal")
            self.assertTrue(proof["proved"])
            self.assertEqual(len(proof["steps"]), 3)
            self.assertGreater(proof["strength"], 0.8)

            miss = src.prove_inherits("Poodle", "Mineral")
            self.assertFalse(miss["proved"])

            blob = src.export_state()
            self.assertIn("Poodle", blob)

        with Cog0Agent(name="py-proof-dst", cycle_interval_ms=10) as dst:
            self.assertTrue(dst.import_state(blob))
            migrated_proof = dst.prove_inherits("Poodle", "Animal")
            self.assertTrue(migrated_proof["proved"])
            self.assertEqual(len(migrated_proof["steps"]), 3)


class TestCog0Bridge(unittest.TestCase):
    def test_nl_and_atomese_roundtrip(self):
        with Cog0Bridge() as bridge:
            self.assertEqual(bridge.version, "0.1.0")

            atm = bridge.nl_to_atomese("Socrates is a human.")
            self.assertEqual(
                atm, '(InheritanceLink (ConceptNode "Socrates") (ConceptNode "human"))'
            )
            self.assertEqual(bridge.atomese_to_nl(atm), "Socrates is a human.")

            sim = bridge.nl_to_atomese("A cat is like a tiger!")
            self.assertEqual(
                sim, '(SimilarityLink (ConceptNode "cat") (ConceptNode "tiger"))'
            )
            self.assertEqual(bridge.atomese_to_nl(sim), "cat is similar to tiger.")

            has = bridge.nl_to_atomese("The bird has wings.")
            self.assertIn('(PredicateNode "has")', has)
            self.assertEqual(bridge.atomese_to_nl(has), "bird has wings.")

            mem = bridge.nl_to_atomese("Earth belongs to SolarSystem.")
            self.assertEqual(
                mem, '(MemberLink (ConceptNode "Earth") (ConceptNode "SolarSystem"))'
            )
            self.assertEqual(
                bridge.atomese_to_nl(mem), "Earth belongs to SolarSystem."
            )

    def test_percept_run_and_sync_to_mock_cogserver(self):
        received = []

        srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv.bind(("127.0.0.1", 0))
        port = srv.getsockname()[1]
        srv.listen(1)

        def accept_once():
            conn, _ = srv.accept()
            data = b""
            while True:
                chunk = conn.recv(4096)
                if not chunk:
                    break
                data += chunk
            conn.close()
            received.append(data.decode("utf-8"))

        t = threading.Thread(target=accept_once, daemon=True)
        t.start()

        with Cog0Bridge() as bridge:
            bridge.percept_and_run("AtomSpace is live", 2)
            self.assertGreater(bridge.atom_count, 0)
            status = bridge.status()
            self.assertIn("Cycles: 2", status)

            synced = bridge.sync_to_cogserver("localhost", port)
            self.assertEqual(synced, bridge.atom_count)

        t.join(timeout=3.0)
        srv.close()

        self.assertEqual(len(received), 1)
        payload = received[0]
        self.assertIn('(ConceptNode "Percept:AtomSpace is live")', payload)
        self.assertIn("(EvaluationLink", payload)


if __name__ == "__main__":
    unittest.main(verbosity=2)
