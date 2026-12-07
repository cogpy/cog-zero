"""
Zero-dependency Python bridge connecting Cog0Agent (libcog0_capi) with:
  1. Local OpenAI / llama-server / llama.cog HTTP endpoints
  2. Local scratch-chatbot-local checkpoints (via chat.py CLI)
  3. Custom deterministic/in-process callbacks

Enforces dynamic scoped role envelopes (role, kind, scope[]) and exports
[world]-verified conversations as canonical JSONL compatible with
scratch-chatbot-local/prepare.py.
"""

from dataclasses import dataclass, field
import json
import subprocess
import urllib.request
from typing import Callable, Dict, List, Optional, Tuple

from agentzero.cog0_client import Cog0Agent

_BUILTIN_KINDS = {
    "system": "system",
    "sys": "system",
    "user": "user",
    "usr": "user",
    "assistant": "assistant",
    "ast": "assistant",
}


@dataclass
class ScopedMessage:
    role: str
    content: str
    scope: List[str] = field(default_factory=list)
    kind: Optional[str] = None

    def normalized(self, aliases: Optional[Dict[str, str]] = None) -> Dict[str, object]:
        kind = validate_scoped_role(self.role, self.scope, aliases=aliases)
        return {
            "role": self.role,
            "kind": kind,
            "scope": list(self.scope),
            "content": self.content,
        }


def validate_scoped_role(
    role: str,
    scope: List[str],
    aliases: Optional[Dict[str, str]] = None,
) -> str:
    """Validate a scoped role label against its exact scope path and return canonical kind."""
    if not role:
        raise ValueError("Role cannot be empty")
    if len(scope) > 64:
        raise ValueError("Scope depth exceeds maximum of 64")

    base = role
    if "[" in role:
        if not role.endswith("]"):
            raise ValueError(f"Malformed bracketed role: {role}")
        lb = role.index("[")
        base = role[:lb]
        bracket_scope = role[lb + 1 : -1]
        if not bracket_scope or not scope or scope[-1] != bracket_scope:
            raise ValueError(
                f"Bracketed role '{role}' does not match innermost scope {scope}"
            )

    if base in _BUILTIN_KINDS:
        return _BUILTIN_KINDS[base]
    if aliases and base in aliases:
        target = aliases[base]
        if target in ("system", "user", "assistant"):
            return target
    raise ValueError(f"Unknown leaf role base: '{base}'")


def export_scoped_session_jsonl(
    session_id: str,
    messages: List[ScopedMessage],
    group_id: Optional[str] = None,
    aliases: Optional[Dict[str, str]] = None,
) -> str:
    """Export canonical JSONL compatible with scratch-chatbot-local/prepare.py."""
    record = {
        "session_id": session_id,
        "group_id": group_id or session_id,
        "messages": [m.normalized(aliases=aliases) for m in messages],
    }
    return json.dumps(record, ensure_ascii=False, separators=(",", ":"))


def parse_cortex_directives(raw_text: str) -> Dict[str, List]:
    """Parse FACT / INHERITS / CONTRADICTS / BEAT directives proposed by a cortex."""
    facts: List[str] = []
    inherits: List[Tuple[str, str]] = []
    contradictions: List[Tuple[str, str]] = []
    beats: List[str] = []
    for line in raw_text.splitlines():
        parts = line.strip().split()
        if not parts:
            continue
        kw = parts[0]
        if kw == "FACT" and len(parts) >= 2:
            facts.append(parts[1])
        elif kw == "INHERITS" and len(parts) >= 3:
            inherits.append((parts[1], parts[2]))
        elif kw == "CONTRADICTS" and len(parts) >= 3:
            contradictions.append((parts[1], parts[2]))
        elif kw == "BEAT" and len(parts) >= 2:
            beats.append(parts[1])
    return {
        "facts": facts,
        "inherits": inherits,
        "contradictions": contradictions,
        "beats": beats,
    }


class LocalCortexOrchestrator:
    """Couples a Cog0Agent executive with an optional local LLM or scratch-chatbot cortex."""

    def __init__(
        self,
        agent: Cog0Agent,
        http_endpoint: Optional[str] = None,
        model: str = "local-model",
        callback: Optional[Callable[[List[Dict[str, object]]], str]] = None,
    ):
        self.agent = agent
        self.http_endpoint = http_endpoint
        self.model = model
        self.callback = callback
        self.transcript: List[ScopedMessage] = []

    def query_http(self, messages: List[ScopedMessage], timeout_s: float = 10.0) -> str:
        if not self.http_endpoint:
            raise RuntimeError("No HTTP endpoint configured")
        payload = {
            "model": self.model,
            "messages": [
                {"role": m.normalized()["kind"], "content": m.content} for m in messages
            ],
            "temperature": 0.2,
        }
        req = urllib.request.Request(
            self.http_endpoint,
            data=json.dumps(payload).encode("utf-8"),
            headers={"Content-Type": "application/json"},
            method="POST",
        )
        with urllib.request.urlopen(req, timeout=timeout_s) as resp:
            data = json.loads(resp.read().decode("utf-8"))
        return data["choices"][0]["message"]["content"]

    def query_scratch_chatbot(
        self,
        chat_py: str,
        checkpoint: str,
        tokenizer: str,
        prompt_json: str,
        reply_scope: List[str],
        reply_role: str,
        max_new_tokens: int = 32,
    ) -> Dict[str, object]:
        """Invoke scratch-chatbot-local/chat.py locally and return its structured JSON."""
        validate_scoped_role(reply_role, reply_scope)
        cmd = [
            "python3",
            chat_py,
            "--checkpoint",
            checkpoint,
            "--tokenizer",
            tokenizer,
            "--prompt",
            prompt_json,
            "--reply-scope",
            json.dumps(reply_scope),
            "--reply-role",
            reply_role,
            "--max-new-tokens",
            str(max_new_tokens),
            "--temperature",
            "0",
        ]
        out = subprocess.check_output(cmd, text=True)
        return json.loads(out)

    def orchestrate_turn(
        self,
        user_text: str,
        scope: Optional[List[str]] = None,
        user_role: Optional[str] = None,
        assistant_role: Optional[str] = None,
    ) -> Dict[str, object]:
        """Run one scoped turn: record user message -> query cortex -> admit proposals -> step cog0."""
        sc = list(scope or [])
        u_role = user_role or (f"usr[{sc[-1]}]" if sc else "user")
        a_role = assistant_role or (f"ast[{sc[-1]}]" if sc else "assistant")

        user_msg = ScopedMessage(role=u_role, content=user_text, scope=sc)
        user_msg.normalized()
        self.transcript.append(user_msg)

        if self.callback is not None:
            raw_reply = self.callback([m.normalized() for m in self.transcript])
        else:
            raw_reply = self.query_http(self.transcript)

        ast_msg = ScopedMessage(role=a_role, content=raw_reply, scope=sc)
        ast_msg.normalized()
        self.transcript.append(ast_msg)

        directives = parse_cortex_directives(raw_reply)
        for fact in directives["facts"]:
            self.agent.add_concept(fact)
        for child, parent in directives["inherits"]:
            self.agent.add_inheritance(child, parent, 0.95, 0.95)
        for a, b in directives["contradictions"]:
            self.agent.assert_contradiction(a, b, 0.90)
        for beat in directives["beats"]:
            self.agent.push_story_beat(beat)
        if directives["beats"]:
            self.agent.flush_story()

        coherence = self.agent.step_physics(0.15)
        self.agent.step_ecan()
        metrics = json.loads(self.agent.metrics_json())
        return {
            "reply": raw_reply,
            "directives": directives,
            "world_coherence": coherence,
            "prediction": self.agent.predict_next(),
            "metrics": metrics,
        }

    def export_transcript_jsonl(self, session_id: str, group_id: Optional[str] = None) -> str:
        return export_scoped_session_jsonl(session_id, self.transcript, group_id=group_id)
