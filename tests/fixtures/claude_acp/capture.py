#!/usr/bin/env python3
"""Captures tests/fixtures/claude_acp/ with the pinned claude-agent-acp adapter.

Not part of CI. No `claude` is ever run: the transcripts are small synthetic
JSONL files in the format of Claude Code, and the adapter runs with
CLAUDE_CODE_EXECUTABLE on a path that does not exist (design.md section 7,
"Claude fixtures").

    python3 -I capture.py <adapter> <scratch> [<out>] [--sha256=<hex>]

<adapter> is the unpacked `claude-agent-acp` of ADAPTER_VERSION below, checked
against ADAPTER_SHA256 before it runs; <scratch> an empty directory for
CLAUDE_CONFIG_DIR and HOME, <out> this directory by default. ADAPTER_SHA256
only has the darwin-arm64 binary pinned; on another platform pass
--sha256=<hex> of the unpacked binary explicitly.

For every case the script writes <case>.jsonl (the transcript as it was before
the last read, then the whole of it) and <case>.updates.ndjson: the stdout
lines of the adapter for each `_session/read`, as they came, the response of
the read being the last line of its group. A case with a tail appends the rest
of the transcript and reads again by the cursor of the first answer.
"""

import hashlib
import json
import os
import platform
import queue
import subprocess
import sys
import threading

SESSION = "00000000-0000-4000-8000-000000000001"
TIMEOUT = 30
CWD = "/work/project"

# TODO(4.4): once plugins/claude/backend/claude-acp.json exists, take the
# version and sha256 below from it instead of pinning them here.
ADAPTER_VERSION = "0.117.1"
# sha256 of the `claude-agent-acp` binary itself (not the release archive).
# Pinned for darwin-arm64 only; another platform must pass --sha256 <hex>.
ADAPTER_SHA256 = {
    "darwin-arm64":
        "fa9ee278a057a31e21c892afacad7fa210221ba2b3e6d9bafd345801ff02d7f0",
}


def adapter_platform():
    system = {"Darwin": "darwin", "Linux": "linux"}.get(platform.system())
    machine = {"arm64": "arm64", "aarch64": "arm64"}.get(platform.machine())
    return "%s-%s" % (system, machine) if system and machine else None


def check_adapter_sha256(path, expected):
    got = hashlib.sha256(open(path, "rb").read()).hexdigest()
    if got != expected:
        sys.exit("claude-agent-acp sha256 mismatch: got %s, want %s" % (got, expected))


class Transcript:
    """A chain of entries joined by parentUuid, numbered uuid-N."""

    def __init__(self):
        self.entries = []
        self.n = 0
        self.parent = None
        self.msg = 0

    def _uuid(self):
        self.n += 1
        return "uuid-%d" % self.n

    def add(self, kind, message, **extra):
        uuid = self._uuid()
        entry = {
            "parentUuid": self.parent,
            "isSidechain": False,
            "userType": "external",
            "cwd": CWD,
            "sessionId": SESSION,
            "version": "2.1.325",
            "gitBranch": "main",
            "type": kind,
            "message": message,
            "uuid": uuid,
            "timestamp": "2026-01-01T00:00:%02d.000Z" % self.n,
        }
        entry.update(extra)
        self.entries.append(entry)
        self.parent = uuid
        return entry

    def user(self, content, **extra):
        return self.add("user", {"role": "user", "content": content}, **extra)

    def result(self, tool_id, content, error=False, **extra):
        block = {"type": "tool_result", "tool_use_id": tool_id, "content": content, "is_error": error}
        return self.user([block], **extra)

    def assistant(self, blocks, stop="end_turn"):
        self.msg += 1
        message = {
            "model": "claude-sonnet-5-5",
            "id": "msg-%d" % self.msg,
            "type": "message",
            "role": "assistant",
            "content": blocks,
            "stop_reason": stop,
            "stop_sequence": None,
            "usage": {"input_tokens": 1, "output_tokens": 1},
        }
        return self.add("assistant", message)

    def text(self, text):
        return self.assistant([{"type": "text", "text": text}])

    def thinking(self):
        return self.assistant([{"type": "thinking", "thinking": "", "signature": "SIGNATURE"}], stop=None)

    def tool(self, tool_id, name, tool_input):
        return self.assistant([{"type": "tool_use", "id": tool_id, "name": name, "input": tool_input}], stop="tool_use")


def lines(entries):
    return "".join(json.dumps(e, separators=(",", ":")) + "\n" for e in entries)


# A case is a function returning (transcript, split, subagents): `split` is the
# number of entries visible to the first read, or None for one read of all of
# them; `subagents` maps agent id to the entries of subagents/agent-<id>.jsonl.


def plain_turn():
    t = Transcript()
    t.user("Neutral sample prompt.")
    t.thinking()
    t.text("Neutral sample text.")
    return t, None, {}


def tool_call():
    # No prompt: the items are the ones of tests/fixtures/chat/, shared with
    # the model of the chat.
    t = Transcript()
    t.tool("toolu-2", "Bash", {"command": "echo hello"})
    t.result("toolu-2", "hello")
    return t, None, {}


def edit_call():
    t = Transcript()
    t.user("Neutral sample prompt.")
    old, new = "old line\nkept line", "new line\nkept line"
    t.tool("toolu-2", "Edit", {"file_path": "/work/project/a.txt", "old_string": old, "new_string": new})
    t.result("toolu-2", "The file /work/project/a.txt has been updated.",
             toolUseResult={"filePath": "/work/project/a.txt", "oldString": old, "newString": new,
                            "replaceAll": False})
    return t, None, {}


def write_call():
    t = Transcript()
    t.user("Neutral sample prompt.")
    t.tool("toolu-2", "Write", {"file_path": "/work/project/b.txt", "content": "first\nsecond\n"})
    t.result("toolu-2", "File created successfully at: /work/project/b.txt",
             toolUseResult={"type": "create", "filePath": "/work/project/b.txt", "content": "first\nsecond\n"})
    return t, None, {}


def tool_pending():
    t = Transcript()
    t.user("Neutral sample prompt.")
    t.tool("toolu-2", "Bash", {"command": "sleep 1"})
    return t, None, {}


def tool_error():
    t = Transcript()
    t.user("Neutral sample prompt.")
    t.tool("toolu-2", "Bash", {"command": "false"})
    t.result("toolu-2", "Exit code 1", error=True)
    return t, None, {}


def plan():
    t = Transcript()
    t.user("Neutral sample prompt.")
    t.tool("toolu-2", "TodoWrite", {"todos": [
        {"content": "First step", "status": "completed", "activeForm": "Doing the first step"},
        {"content": "Second step", "status": "in_progress", "activeForm": "Doing the second step"},
        {"content": "Third step", "status": "pending", "activeForm": "Doing the third step"}]})
    t.result("toolu-2", "Todos have been modified successfully")
    return t, None, {}


def compact():
    t = Transcript()
    t.user("Neutral sample prompt.")
    t.text("Neutral sample text.")
    before = t.parent
    boundary = t.add("system", None, subtype="compact_boundary", content="Conversation compacted",
                     isMeta=False, level="info", logicalParentUuid=before,
                     compactMetadata={"trigger": "manual", "preTokens": 100})
    boundary.pop("message")
    boundary["parentUuid"] = None
    t.user("This session is being continued from a previous conversation that ran out of context.",
           isCompactSummary=True, isVisibleInTranscriptOnly=True)
    t.text("Neutral text after the compaction.")
    return t, None, {}


def agent_call():
    t = Transcript()
    t.user("Neutral sample prompt.")
    t.tool("toolu-2", "Agent", {"description": "Neutral task", "prompt": "Neutral subagent prompt.",
                                "subagent_type": "general-purpose"})
    t.result("toolu-2", [{"type": "text", "text": "Neutral subagent answer."}],
             toolUseResult={"status": "completed", "agentId": "a0001", "prompt": "Neutral subagent prompt.",
                            "content": [{"type": "text", "text": "Neutral subagent answer."}]})
    t.text("Neutral sample text.")
    s = Transcript()
    s.user("Neutral subagent prompt.", agentId="a0001")
    s.tool("toolu-3", "Bash", {"command": "echo sub"})
    s.result("toolu-3", "sub")
    s.text("Neutral subagent answer.")
    for e in s.entries:
        e["isSidechain"] = True
        e["agentId"] = "a0001"
    return t, None, {"a0001": s.entries}


def thinking_turn():
    t = Transcript()
    t.user("Neutral sample prompt.")
    t.assistant([{"type": "thinking", "thinking": "Neutral thinking.", "signature": "SIGNATURE"}], stop=None)
    t.text("Neutral sample text.")
    return t, None, {}


def user_blocks():
    t = Transcript()
    t.user([{"type": "text", "text": "Neutral sample prompt."},
            {"type": "image", "source": {"type": "base64", "media_type": "image/png", "data": "iVBORw0KGgo="}}])
    t.text("Neutral sample text.")
    return t, None, {}


def interrupt():
    # The form of the entry is the one of the adapter's tests, not seen from a
    # live session: that capture is by hand (13-plan.md, M10 step 4.6).
    t = Transcript()
    t.user("Neutral sample prompt.")
    t.tool("toolu-2", "Bash", {"command": "sleep 100"})
    t.result("toolu-2", "[Request interrupted by user for tool use]", error=True)
    t.user([{"type": "text", "text": "[Request interrupted by user for tool use]"}])
    return t, None, {}


def question_rejected():
    # Esc on AskUserQuestion, as in the live run of #374: the call, a failed
    # result, then the entry of the interrupt. While the question is open
    # the transcript has none of them yet.
    refusal = ("The user doesn't want to proceed with this tool use. The tool use was rejected "
               "(eg. if it was a file edit, the new_string was NOT written to the file). "
               "STOP what you are doing and wait for the user to tell you how to proceed.")
    t = Transcript()
    t.user("Neutral sample prompt.")
    t.tool("toolu-2", "AskUserQuestion", {"questions": [{
        "question": "Neutral question?", "header": "Choice", "multiSelect": False,
        "options": [{"label": "First", "description": "Neutral first option"},
                    {"label": "Second", "description": "Neutral second option"}]}]})
    t.result("toolu-2", refusal, error=True, toolUseResult="User rejected tool use")
    t.user([{"type": "text", "text": "[Request interrupted by user for tool use]"}])
    return t, None, {}


def agent_async():
    # An Agent call that returns at once: the result is the launch note, the
    # subagent has no steps in the read; the main session gets the end of the
    # agent as a task-notification entry and answers after it.
    note = ("Async agent launched successfully.\nagentId: a0001\n"
            "The agent is working in the background.")
    t = Transcript()
    t.user("Neutral sample prompt.")
    t.tool("toolu-2", "Agent", {"description": "Neutral task", "prompt": "Neutral subagent prompt.",
                                "subagent_type": "general-purpose", "run_in_background": True})
    t.result("toolu-2", [{"type": "text", "text": note}],
             toolUseResult={"isAsync": True, "status": "async_launched", "agentId": "a0001",
                            "description": "Neutral task", "prompt": "Neutral subagent prompt."})
    t.text("Neutral text while the agent works.")
    t.user("<task-notification>\n<task-id>a0001</task-id>\n<status>completed</status>\n"
           "<summary>Neutral task completed</summary>\n<result>Neutral subagent answer.</result>\n"
           "</task-notification>", origin={"kind": "task-notification"})
    t.text("Neutral text after the end of the agent.")
    return t, None, {}


def tail():
    # The call is written first, its result and the answer later: the second
    # read goes by the cursor and brings the result of a call the first one had
    # without it (prior-art 6.10).
    t = Transcript()
    t.user("Neutral sample prompt.")
    t.tool("toolu-2", "Bash", {"command": "echo hello"})
    split = len(t.entries)
    t.result("toolu-2", "hello")
    t.text("Neutral sample text.")
    return t, split, {}


CASES = [plain_turn, thinking_turn, user_blocks, interrupt, tool_call, edit_call, write_call, tool_pending, tool_error, plan, compact,
         agent_call, tail, question_rejected, agent_async]


class Adapter:
    def __init__(self, path, home, config):
        env = {
            "PATH": "/usr/bin:/bin",
            "HOME": home,
            "CLAUDE_CONFIG_DIR": config,
            "CLAUDE_AGENT_ACP_PROTOCOL": "v1",
            "CLAUDE_CODE_EXECUTABLE": os.path.join(home, "claude-not-installed"),
        }
        self.stderr_path = os.path.join(home, "adapter-stderr.log")
        self.stderr = open(self.stderr_path, "wb")
        self.proc = subprocess.Popen([path], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=self.stderr, env=env, cwd=home)
        self.out = queue.Queue()
        threading.Thread(target=self._pump, daemon=True).start()
        self.next_id = 0

    def _pump(self):
        for raw in self.proc.stdout:
            self.out.put(raw.decode("utf-8"))
        self.out.put(None)

    def call(self, method, params):
        """Sends a request, returns the stdout lines up to and with its response."""
        self.next_id += 1
        request = {"jsonrpc": "2.0", "id": self.next_id, "method": method, "params": params}
        self.proc.stdin.write((json.dumps(request) + "\n").encode())
        self.proc.stdin.flush()
        got = []
        while True:
            line = self.out.get(timeout=TIMEOUT)
            if line is None:
                raise RuntimeError(
                    "adapter exited during %s; stderr: %s" % (method, self._stderr_tail()))
            got.append(line)
            try:
                message = json.loads(line)
            except ValueError:
                continue
            if message.get("id") == self.next_id and "method" not in message:
                return got

    def _stderr_tail(self):
        self.stderr.flush()
        with open(self.stderr_path, "rb") as f:
            return f.read().decode("utf-8", "replace")

    def close(self):
        self.proc.stdin.close()
        try:
            self.proc.wait(timeout=TIMEOUT)
        except subprocess.TimeoutExpired:
            self.proc.kill()
        self.stderr.close()


def read(adapter, params):
    got = adapter.call("_session/read", params)
    response = json.loads(got[-1])
    if "error" in response:
        raise RuntimeError("_session/read failed: %s" % got[-1])
    return got, response


def capture(case, adapter_path, scratch, out):
    name = case.__name__
    transcript, split, subagents = case()
    home = os.path.join(scratch, name)
    config = os.path.join(home, "config")
    project = os.path.join(config, "projects", "fixture")
    os.makedirs(project)
    path = os.path.join(project, SESSION + ".jsonl")
    entries = transcript.entries
    first = entries if split is None else entries[:split]
    with open(path, "w") as f:
        f.write(lines(first))
    for agent, sub in subagents.items():
        directory = os.path.join(project, SESSION, "subagents")
        os.makedirs(directory, exist_ok=True)
        with open(os.path.join(directory, "agent-%s.jsonl" % agent), "w") as f:
            f.write(lines(sub))
        with open(os.path.join(out, "%s.subagent.jsonl" % name), "w") as f:
            f.write(lines(sub))

    adapter = Adapter(adapter_path, home, config)
    try:
        adapter.call("initialize", {"protocolVersion": 1,
                                    "clientCapabilities": {"session": {"cursors": {}}}})
        captured, response = read(adapter, {"sessionId": SESSION, "replayFrom": {"type": "start"}})
        if split is not None:
            with open(path, "a") as f:
                f.write(lines(entries[split:]))
            cursor = response["result"]["cursorId"]
            more, _ = read(adapter, {"sessionId": SESSION,
                                     "replayFrom": {"type": "cursor", "cursorId": cursor}})
            captured += more
    finally:
        adapter.close()

    with open(os.path.join(out, name + ".jsonl"), "w") as f:
        f.write(lines(entries))
    with open(os.path.join(out, name + ".updates.ndjson"), "w") as f:
        f.write("".join(captured))
    print("%s: %d lines" % (name, len(captured)))


def main():
    args = sys.argv[1:]
    sha256_override = None
    for arg in list(args):
        if arg.startswith("--sha256="):
            sha256_override = arg[len("--sha256="):]
            args.remove(arg)
    if len(args) not in (2, 3):
        sys.exit(__doc__)
    adapter, scratch = args[0], args[1]
    out = args[2] if len(args) == 3 else os.path.dirname(os.path.abspath(__file__))
    plat = adapter_platform()
    expected = sha256_override or ADAPTER_SHA256.get(plat)
    if expected is None:
        sys.exit("no pinned sha256 for platform %r; pass --sha256=<hex>" % plat)
    check_adapter_sha256(adapter, expected)
    if os.listdir(scratch):
        sys.exit("scratch must be an empty directory")
    for case in CASES:
        capture(case, adapter, scratch, out)


main()
