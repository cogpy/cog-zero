"""
Native ctypes Python bindings for cog0 (libcog0_capi) and cog0-bridge (libcog0-bridge).

Provides zero-dependency Python access to the standalone C++17 cog0 cognitive
architecture and its NL<->Atomese + CogServer bridge.
"""

import ctypes
import json
import os
from pathlib import Path
from typing import Dict, Optional

_REPO_ROOT = Path(__file__).resolve().parent.parent


def _find_library(names, extra_dirs=()):
    search_dirs = list(extra_dirs) + [
        _REPO_ROOT / "standalone" / "build-release",
        _REPO_ROOT / "standalone" / "build",
        _REPO_ROOT / "bridge" / "build",
        _REPO_ROOT / "build" / "standalone",
        _REPO_ROOT / "build_full" / "standalone",
        Path("/usr/local/lib"),
        Path("/usr/local/lib/opencog"),
    ]
    for d in search_dirs:
        for name in names:
            p = Path(d) / name
            if p.is_file():
                return str(p)
    for name in names:
        try:
            ctypes.CDLL(name)
            return name
        except OSError:
            pass
    return None


class Cog0Agent:
    """Python wrapper around the standalone C++ cog0 Agent via libcog0_capi."""

    def __init__(
        self,
        name: str = "cog0-py",
        cycle_interval_ms: int = 100,
        max_tasks_per_cycle: int = 3,
        lib_path: Optional[str] = None,
    ):
        path = lib_path or _find_library(
            ["libcog0_capi.so", "libcog0_capi.dylib", "cog0_capi.dll"]
        )
        if not path:
            raise RuntimeError(
                "libcog0_capi shared library not found; build standalone/ first."
            )
        self._lib = ctypes.CDLL(path)
        self._libc = ctypes.CDLL(None)
        self._libc.free.argtypes = [ctypes.c_void_p]
        self._configure_signatures()

        self._handle = self._lib.cog0_agent_create(
            name.encode("utf-8"),
            ctypes.c_int(cycle_interval_ms),
            ctypes.c_size_t(max_tasks_per_cycle),
        )
        if not self._handle:
            raise RuntimeError("cog0_agent_create returned NULL")

    def _configure_signatures(self):
        L = self._lib
        L.cog0_agent_create.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.c_size_t]
        L.cog0_agent_create.restype = ctypes.c_void_p
        L.cog0_agent_free.argtypes = [ctypes.c_void_p]
        L.cog0_agent_free.restype = None
        L.cog0_agent_set_goal.argtypes = [
            ctypes.c_void_p,
            ctypes.c_char_p,
            ctypes.c_char_p,
            ctypes.c_double,
        ]
        L.cog0_agent_set_goal.restype = ctypes.c_int
        L.cog0_agent_add_percept.argtypes = [
            ctypes.c_void_p,
            ctypes.c_char_p,
            ctypes.c_char_p,
            ctypes.c_double,
        ]
        L.cog0_agent_add_percept.restype = None
        L.cog0_agent_run_cycles.argtypes = [ctypes.c_void_p, ctypes.c_size_t]
        L.cog0_agent_run_cycles.restype = None
        L.cog0_agent_start.argtypes = [ctypes.c_void_p]
        L.cog0_agent_start.restype = None
        L.cog0_agent_stop.argtypes = [ctypes.c_void_p]
        L.cog0_agent_stop.restype = None
        L.cog0_agent_is_running.argtypes = [ctypes.c_void_p]
        L.cog0_agent_is_running.restype = ctypes.c_int
        L.cog0_agent_cycle_count.argtypes = [ctypes.c_void_p]
        L.cog0_agent_cycle_count.restype = ctypes.c_size_t
        L.cog0_agent_atom_count.argtypes = [ctypes.c_void_p]
        L.cog0_agent_atom_count.restype = ctypes.c_size_t
        L.cog0_agent_status_report.argtypes = [ctypes.c_void_p]
        L.cog0_agent_status_report.restype = ctypes.c_void_p
        L.cog0_agent_has_concept.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
        L.cog0_agent_has_concept.restype = ctypes.c_int
        L.cog0_agent_add_concept.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
        L.cog0_agent_add_concept.restype = None
        L.cog0_agent_step_physics.argtypes = [ctypes.c_void_p, ctypes.c_double]
        L.cog0_agent_step_physics.restype = ctypes.c_double
        L.cog0_agent_assert_contradiction.argtypes = [
            ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_double
        ]
        L.cog0_agent_assert_contradiction.restype = ctypes.c_int
        L.cog0_agent_step_story.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
        L.cog0_agent_step_story.restype = ctypes.c_double
        L.cog0_agent_push_story_beat.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
        L.cog0_agent_push_story_beat.restype = None
        L.cog0_agent_flush_story.argtypes = [ctypes.c_void_p]
        L.cog0_agent_flush_story.restype = None
        L.cog0_agent_predict_next.argtypes = [ctypes.c_void_p]
        L.cog0_agent_predict_next.restype = ctypes.c_void_p
        L.cog0_agent_step_ecan.argtypes = [ctypes.c_void_p]
        L.cog0_agent_step_ecan.restype = None
        L.cog0_agent_metrics_json.argtypes = [ctypes.c_void_p]
        L.cog0_agent_metrics_json.restype = ctypes.c_void_p
        L.cog0_agent_add_inheritance.argtypes = [
            ctypes.c_void_p,
            ctypes.c_char_p,
            ctypes.c_char_p,
            ctypes.c_double,
            ctypes.c_double,
        ]
        L.cog0_agent_add_inheritance.restype = ctypes.c_int
        L.cog0_agent_prove_inherits.argtypes = [
            ctypes.c_void_p,
            ctypes.c_char_p,
            ctypes.c_char_p,
            ctypes.c_size_t,
        ]
        L.cog0_agent_prove_inherits.restype = ctypes.c_void_p
        L.cog0_agent_export_state.argtypes = [ctypes.c_void_p]
        L.cog0_agent_export_state.restype = ctypes.c_void_p
        L.cog0_agent_import_state.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
        L.cog0_agent_import_state.restype = ctypes.c_int
        L.cog0_version.argtypes = []
        L.cog0_version.restype = ctypes.c_char_p

    @property
    def version(self) -> str:
        return self._lib.cog0_version().decode("utf-8")

    def set_goal(self, name: str, description: str = "", priority: float = 1.0) -> bool:
        return bool(
            self._lib.cog0_agent_set_goal(
                self._handle,
                name.encode("utf-8"),
                description.encode("utf-8"),
                ctypes.c_double(priority),
            )
        )

    def add_percept(self, source: str, content: str, salience: float = 0.5) -> None:
        self._lib.cog0_agent_add_percept(
            self._handle,
            source.encode("utf-8"),
            content.encode("utf-8"),
            ctypes.c_double(salience),
        )

    def add_concept(self, name: str) -> None:
        self._lib.cog0_agent_add_concept(self._handle, name.encode("utf-8"))

    def has_concept(self, name: str) -> bool:
        return bool(
            self._lib.cog0_agent_has_concept(self._handle, name.encode("utf-8"))
        )

    def run_cycles(self, n: int = 1) -> None:
        self._lib.cog0_agent_run_cycles(self._handle, ctypes.c_size_t(n))

    def start(self) -> None:
        self._lib.cog0_agent_start(self._handle)

    def stop(self) -> None:
        self._lib.cog0_agent_stop(self._handle)

    @property
    def is_running(self) -> bool:
        return bool(self._lib.cog0_agent_is_running(self._handle))

    @property
    def cycle_count(self) -> int:
        return int(self._lib.cog0_agent_cycle_count(self._handle))

    @property
    def atom_count(self) -> int:
        return int(self._lib.cog0_agent_atom_count(self._handle))

    def status_report(self) -> str:
        ptr = self._lib.cog0_agent_status_report(self._handle)
        if not ptr:
            return ""
        try:
            return ctypes.string_at(ptr).decode("utf-8")
        finally:
            self._libc.free(ptr)

    def step_physics(self, dt: float = 0.15) -> float:
        return float(self._lib.cog0_agent_step_physics(self._handle, ctypes.c_double(dt)))

    def assert_contradiction(self, a: str, b: str, strength: float = 0.95) -> bool:
        return bool(
            self._lib.cog0_agent_assert_contradiction(
                self._handle, a.encode("utf-8"), b.encode("utf-8"), ctypes.c_double(strength)
            )
        )

    def step_story(self, focus_concept: str = "") -> float:
        return float(
            self._lib.cog0_agent_step_story(self._handle, focus_concept.encode("utf-8"))
        )

    def push_story_beat(self, focus_concept: str) -> None:
        self._lib.cog0_agent_push_story_beat(self._handle, focus_concept.encode("utf-8"))

    def flush_story(self) -> None:
        self._lib.cog0_agent_flush_story(self._handle)

    def predict_next(self) -> str:
        ptr = self._lib.cog0_agent_predict_next(self._handle)
        if not ptr:
            return ""
        try:
            return ctypes.string_at(ptr).decode("utf-8")
        finally:
            self._libc.free(ptr)

    def step_ecan(self) -> None:
        self._lib.cog0_agent_step_ecan(self._handle)

    def metrics_json(self) -> str:
        ptr = self._lib.cog0_agent_metrics_json(self._handle)
        if not ptr:
            return "{}"
        try:
            return ctypes.string_at(ptr).decode("utf-8")
        finally:
            self._libc.free(ptr)

    def add_inheritance(
        self, child: str, parent: str, strength: float = 0.95, confidence: float = 0.95
    ) -> bool:
        return bool(
            self._lib.cog0_agent_add_inheritance(
                self._handle,
                child.encode("utf-8"),
                parent.encode("utf-8"),
                ctypes.c_double(strength),
                ctypes.c_double(confidence),
            )
        )

    def prove_inherits(
        self, child: str, parent: str, max_depth: int = 16
    ) -> Dict[str, object]:
        ptr = self._lib.cog0_agent_prove_inherits(
            self._handle,
            child.encode("utf-8"),
            parent.encode("utf-8"),
            ctypes.c_size_t(max_depth),
        )
        if not ptr:
            return {"proved": False, "strength": 0.0, "confidence": 0.0, "steps": []}
        try:
            return json.loads(ctypes.string_at(ptr).decode("utf-8"))
        finally:
            self._libc.free(ptr)

    def export_state(self) -> str:
        ptr = self._lib.cog0_agent_export_state(self._handle)
        if not ptr:
            return ""
        try:
            return ctypes.string_at(ptr).decode("utf-8")
        finally:
            self._libc.free(ptr)

    def import_state(self, json_state: str) -> bool:
        return bool(
            self._lib.cog0_agent_import_state(self._handle, json_state.encode("utf-8"))
        )

    def close(self) -> None:
        if getattr(self, "_handle", None):
            self._lib.cog0_agent_free(self._handle)
            self._handle = None

    def __enter__(self):
        return self

    def __exit__(self, exc_type, exc_val, exc_tb):
        self.close()
        return False

    def __del__(self):
        self.close()


class Cog0Bridge:
    """Python wrapper around libcog0-bridge (NL<->Atomese & CogServer sync)."""

    def __init__(self, lib_path: Optional[str] = None):
        path = lib_path or _find_library(
            ["libcog0-bridge.so", "libcog0-bridge.dylib", "cog0-bridge.dll"]
        )
        if not path:
            raise RuntimeError(
                "libcog0-bridge shared library not found; build bridge/ first."
            )
        self._lib = ctypes.CDLL(path)
        self._libc = ctypes.CDLL(None)
        self._libc.free.argtypes = [ctypes.c_void_p]
        self._configure_signatures()

        self._handle = self._lib.cog0_bridge_create()
        if not self._handle:
            raise RuntimeError("cog0_bridge_create returned NULL")

    def _configure_signatures(self):
        L = self._lib
        L.cog0_bridge_create.argtypes = []
        L.cog0_bridge_create.restype = ctypes.c_void_p
        L.cog0_bridge_destroy.argtypes = [ctypes.c_void_p]
        L.cog0_bridge_destroy.restype = None
        L.cog0_bridge_nl_to_atomese.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
        L.cog0_bridge_nl_to_atomese.restype = ctypes.c_void_p
        L.cog0_bridge_atomese_to_nl.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
        L.cog0_bridge_atomese_to_nl.restype = ctypes.c_void_p
        L.cog0_bridge_percept_and_run.argtypes = [
            ctypes.c_void_p,
            ctypes.c_char_p,
            ctypes.c_int,
        ]
        L.cog0_bridge_percept_and_run.restype = None
        L.cog0_bridge_sync_to_cogserver.argtypes = [
            ctypes.c_void_p,
            ctypes.c_char_p,
            ctypes.c_int,
        ]
        L.cog0_bridge_sync_to_cogserver.restype = ctypes.c_int
        L.cog0_bridge_atom_count.argtypes = [ctypes.c_void_p]
        L.cog0_bridge_atom_count.restype = ctypes.c_int
        L.cog0_bridge_status.argtypes = [ctypes.c_void_p]
        L.cog0_bridge_status.restype = ctypes.c_void_p
        L.cog0_bridge_version.argtypes = []
        L.cog0_bridge_version.restype = ctypes.c_char_p

    def _consume_str(self, ptr) -> str:
        if not ptr:
            return ""
        try:
            return ctypes.string_at(ptr).decode("utf-8")
        finally:
            self._libc.free(ptr)

    @property
    def version(self) -> str:
        return self._lib.cog0_bridge_version().decode("utf-8")

    def nl_to_atomese(self, text: str) -> str:
        ptr = self._lib.cog0_bridge_nl_to_atomese(self._handle, text.encode("utf-8"))
        return self._consume_str(ptr)

    def atomese_to_nl(self, atomese: str) -> str:
        ptr = self._lib.cog0_bridge_atomese_to_nl(
            self._handle, atomese.encode("utf-8")
        )
        return self._consume_str(ptr)

    def percept_and_run(self, text: str, cycles: int = 1) -> None:
        self._lib.cog0_bridge_percept_and_run(
            self._handle, text.encode("utf-8"), ctypes.c_int(cycles)
        )

    def sync_to_cogserver(self, host: str = "127.0.0.1", port: int = 17001) -> int:
        return int(
            self._lib.cog0_bridge_sync_to_cogserver(
                self._handle, host.encode("utf-8"), ctypes.c_int(port)
            )
        )

    @property
    def atom_count(self) -> int:
        return int(self._lib.cog0_bridge_atom_count(self._handle))

    def status(self) -> str:
        return self._consume_str(self._lib.cog0_bridge_status(self._handle))

    def close(self) -> None:
        if getattr(self, "_handle", None):
            self._lib.cog0_bridge_destroy(self._handle)
            self._handle = None

    def __enter__(self):
        return self

    def __exit__(self, exc_type, exc_val, exc_tb):
        self.close()
        return False

    def __del__(self):
        self.close()
