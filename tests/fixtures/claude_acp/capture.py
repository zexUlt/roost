#!/usr/bin/env python3
"""Captures tests/fixtures/claude_acp/ with the pinned claude-agent-acp adapter.

Not part of CI. No `claude` is ever run: the transcripts are small synthetic
JSONL files in the format of Claude Code, and the adapter runs with
CLAUDE_CODE_EXECUTABLE on a path that does not exist (design.md section 7,
"Claude fixtures").

    python3 -I capture.py <adapter> <scratch> [<out>]

<adapter> is the unpacked `claude-agent-acp` of the version pinned in
plugins/claude/backend/claude-acp.json, <scratch> an empty directory for
CLAUDE_CONFIG_DIR and HOME, <out> this directory by default.

For every case the script writes <case>.jsonl (the transcript as it was before
the last read, then the whole of it) and <case>.updates.ndjson: the stdout
lines of the adapter for each `_session/read`, as they came, the response of
the read being the last line of its group. A case with a tail appends the rest
of the transcript and reads again by the cursor of the first answer.
"""

import json
import os
import queue
import subprocess
import sys
import threading

SESSION = "00000000-0000-4000-8000-000000000001"
TIMEOUT = 30
CWD = "/work/project"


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
# them; `subagents` maps agent id to the entries of agents/agent-<id>.jsonl.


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
         agent_call, tail]


class Adapter:
    def __init__(self, path, home, config):
        env = {
            "PATH": "/usr/bin:/bin",
            "HOME": home,
            "CLAUDE_CONFIG_DIR": config,
            "CLAUDE_AGENT_ACP_PROTOCOL": "v1",
            "CLAUDE_CODE_EXECUTABLE": os.path.join(home, "claude-not-installed"),
        }
        self.proc = subprocess.Popen([path], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.DEVNULL, env=env, cwd=home)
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
                raise RuntimeError("adapter exited during %s" % method)
            got.append(line)
            try:
                message = json.loads(line)
            except ValueError:
                continue
            if message.get("id") == self.next_id and "method" not in message:
                return got

    def close(self):
        self.proc.stdin.close()
        try:
            self.proc.wait(timeout=TIMEOUT)
        except subprocess.TimeoutExpired:
            self.proc.kill()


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
    if len(sys.argv) not in (3, 4):
        sys.exit(__doc__)
    adapter, scratch = sys.argv[1], sys.argv[2]
    out = sys.argv[3] if len(sys.argv) == 4 else os.path.dirname(os.path.abspath(__file__))
    if os.listdir(scratch):
        sys.exit("scratch must be an empty directory")
    for case in CASES:
        capture(case, adapter, scratch, out)


main()
