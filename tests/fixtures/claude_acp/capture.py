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
            "version": "2.1.346",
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

    def raw(self, kind, **fields):
        """A record that is not in the chain: it has no uuid and no parent."""
        entry = {"type": kind, "sessionId": SESSION}
        entry.update(fields)
        self.entries.append(entry)
        return entry

    def attach(self, attachment, **extra):
        """An `attachment` record, with the fields Claude Code puts around it."""
        entry = self.add("attachment", None, attachment=attachment, entrypoint="cli", **extra)
        entry.pop("message")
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


# The cases below have the shapes of records of Claude Code 2.1.346, seen in
# real transcripts and anonymized: the keys, the tags and the kinds of values
# are the real ones, every text, path and id is made up (see README).


def notice_text(task, status, summary, tool_use=None, children=(), event=None):
    """The text of a <task-notification>, with the children Claude Code writes."""
    text = "<task-notification>\n<task-id>%s</task-id>\n" % task
    if tool_use:
        text += "<tool-use-id>%s</tool-use-id>\n" % tool_use
    text += "<output-file>/work/sample/tasks/%s.output</output-file>\n" % task
    if status:
        text += "<status>%s</status>\n" % status
    text += "<summary>%s</summary>\n" % summary
    if event:
        text += "<event>%s</event>\n" % event
    for child in children:
        text += child + "\n"
    return text + "</task-notification>"


AGENT_CHILDREN = [
    "<note>Neutral note.</note>",
    "<result>Neutral subagent answer.</result>",
    "<usage><subagent_tokens>1000</subagent_tokens><tool_uses>3</tool_uses>"
    "<duration_ms>2000</duration_ms></usage>",
]
NOTICE_ORIGIN = {"kind": "task-notification", "producer": "session-task"}
PEER_WRAPPER = ("Another Claude session sent a message:\n<agent-message from=\"a0001\">%s</agent-message>\n\n"
                "Neutral explanation that the message is not from the person.")


def queued_real():
    # The queue as Claude Code 2.1.346 writes it: every `queued_command` has
    # source_uuid and delivery_id, the queue-operation records name the command
    # that they remove, and the origin tells a person from a peer, a
    # coordinator and a task notification.
    t = Transcript()
    t.user("Neutral sample prompt.")
    t.raw("queue-operation", operation="enqueue", timestamp="2026-01-01T00:00:01.000Z",
          content="Queued while working.")
    t.tool("toolu-2", "Bash", {"command": "echo hello"})
    t.raw("queue-operation", operation="dequeue", timestamp="2026-01-01T00:00:02.000Z")
    t.result("toolu-2", "hello")
    t.attach({"type": "queued_command", "prompt": "Queued while working.", "source_uuid": "src-1",
              "delivery_id": "delivery-1", "commandMode": "prompt", "origin": {"kind": "human"},
              "humanTurn": True, "timestamp": "2026-01-01T00:00:03.000Z"},
             renderedRole="user")
    t.raw("queue-operation", operation="remove", timestamp="2026-01-01T00:00:03.000Z",
          content="Queued while working.", reason="absorbed_mid_turn", commandUuid="src-1",
          deliveryId="delivery-1")
    t.attach({"type": "queued_command",
              "prompt": [{"type": "text", "text": "Queued with a picture [Image #1] and "
                          "<pasted_content id=\"paste-1\">Neutral pasted text.</pasted_content id=\"paste-1\">"},
                         {"type": "image", "source": {"type": "base64", "media_type": "image/png",
                                                      "data": "iVBORw0KGgo="}}],
              "source_uuid": "src-2", "delivery_id": "delivery-2", "commandMode": "prompt",
              "origin": {"kind": "human"}, "humanTurn": True, "imagePasteIds": [1],
              "timestamp": "2026-01-01T00:00:04.000Z"})
    t.raw("queue-operation", operation="remove", timestamp="2026-01-01T00:00:04.000Z",
          content="Queued with a picture", reason="absorbed_mid_turn", commandUuid="src-2",
          deliveryId="delivery-2")
    t.attach({"type": "queued_command", "prompt": PEER_WRAPPER % "Neutral peer message.",
              "source_uuid": "src-3", "delivery_id": "delivery-3", "commandMode": "prompt",
              "isMeta": True, "reminderId": "reminder-1", "origin": {"kind": "peer"},
              "timestamp": "2026-01-01T00:00:05.000Z"})
    t.attach({"type": "queued_command",
              "prompt": notice_text("task-1", "completed", "Neutral task completed", "toolu-9",
                                    AGENT_CHILDREN),
              "source_uuid": "src-4", "delivery_id": "delivery-4", "commandMode": "task-notification",
              "origin": NOTICE_ORIGIN, "rowSource": "row-1", "runId": "run-1",
              "timestamp": "2026-01-01T00:00:06.000Z",
              "usage": {"totalTokens": 1000, "toolUses": 3, "durationMs": 2000}})
    t.attach({"type": "queued_command", "prompt": "Neutral coordinator reminder.", "isMeta": True,
              "reminderId": "reminder-2", "origin": {"kind": "coordinator"}})
    t.raw("queue-operation", operation="remove", timestamp="2026-01-01T00:00:07.000Z",
          content="Neutral task notice", reason="delivered_to_agent")
    t.text("Neutral sample text.")
    return t, None, {}


def queued_waiting():
    # A prompt sent while Claude Code works waits in its queue: the first read
    # has only the `enqueue` record (the adapter gives nothing for it), the read
    # by the cursor has the `remove` that takes it in mid-turn and the
    # `queued_command` attachment that the adapter gives as the message.
    t = Transcript()
    t.user("Neutral sample prompt.")
    t.tool("toolu-2", "Bash", {"command": "echo hello"})
    t.raw("queue-operation", operation="enqueue", timestamp="2026-01-01T00:00:02.000Z",
          content="Queued while working.")
    split = len(t.entries)
    t.result("toolu-2", "hello")
    t.raw("queue-operation", operation="remove", timestamp="2026-01-01T00:00:03.000Z",
          content="Queued while working.", reason="absorbed_mid_turn", commandUuid="src-1",
          deliveryId="delivery-1")
    t.attach({"type": "queued_command", "prompt": "Queued while working.", "source_uuid": "src-1",
              "delivery_id": "delivery-1", "commandMode": "prompt", "origin": {"kind": "human"},
              "humanTurn": True, "timestamp": "2026-01-01T00:00:03.000Z"},
             renderedRole="system")
    t.text("Neutral sample text.")
    return t, split, {}


def notice_real():
    # What the end of background work looks like in the main transcript:
    # notifications as user records with an origin, with every child tag Claude
    # Code writes; a failed shell, a finished subagent that handed back, a
    # monitor event with no status, a subagent that waits for its own work,
    # and the hand-back of a subagent as a message of a peer.
    t = Transcript()
    t.user("Neutral sample prompt.", origin={"kind": "human"}, promptId="prompt-1", permissionMode="auto")
    t.tool("toolu-2", "Bash", {"command": "sleep 100", "run_in_background": True})
    t.result("toolu-2", "Command running in background with ID: task-sh",
             toolUseResult={"backgroundTaskId": "task-sh", "interrupted": False, "isImage": False,
                            "noOutputExpected": False, "stderr": "", "stdout": ""})
    t.tool("toolu-3", "Agent", {"description": "Neutral task", "prompt": "Neutral subagent prompt.",
                                "subagent_type": "general-purpose", "run_in_background": True})
    t.result("toolu-3", [{"type": "text", "text": "Async agent launched successfully.\nagentId: a0001"}],
             toolUseResult={"isAsync": True, "status": "async_launched", "agentId": "a0001",
                            "description": "Neutral task", "prompt": "Neutral subagent prompt.",
                            "outputFile": "/work/sample/tasks/a0001.output", "canReadOutputFile": True})
    t.text("Neutral text while the work runs.")
    run = dict(NOTICE_ORIGIN, runId="run-1")
    t.user(notice_text("task-sh", "failed", 'Background command "Neutral command" failed with exit code 1',
                       "toolu-2"), origin=run)
    t.user(notice_text("a0001", "completed", 'Agent "Neutral task" is waiting on its own background work',
                       "toolu-3"), origin=run)
    t.user(notice_text("a0001", "completed", 'Agent "Neutral task" completed', "toolu-3",
                       AGENT_CHILDREN + ["<worktree>", "<worktreePath>/work/sample/wt</worktreePath>",
                                         "<worktreeBranch>sample-branch</worktreeBranch>", "</worktree>"]),
           origin=run)
    t.user(notice_text("task-mon", None, 'Monitor "Neutral" stream ended', event="Neutral event"),
           origin=NOTICE_ORIGIN)
    t.user(PEER_WRAPPER % "Neutral hand-back of a subagent.", isMeta=True,
           origin={"kind": "peer", "from": "a0001", "senderTaskId": "a0001", "body": "Neutral hand-back.",
                   "handback": True, "handbackReportText": "Neutral hand-back.", "name": "sample-agent",
                   "handbackToolUseId": "toolu-3"},
           promptSource="agent", turnOrigin="peer")
    t.text("Neutral text after the end of the work.")
    return t, None, {}


def pasted_text():
    # A prompt with a pasted block: Claude Code closes the tag with the id
    # again, which is no XML.
    t = Transcript()
    t.user("Neutral text before <pasted_content id=\"paste-1\">Neutral pasted text.\nSecond line.</pasted_content "
           "id=\"paste-1\"> and after.", origin={"kind": "human"}, promptId="prompt-1")
    t.text("Neutral sample text.")
    return t, None, {}


def big_usage():
    # Models and usage as they are in a long session: the context over 200k
    # tokens, two real model ids, a synthetic message of an error.
    t = Transcript()
    t.user("Neutral sample prompt.")
    for model, usage in [
            ("claude-opus-5-5", {"input_tokens": 4, "cache_creation_input_tokens": 324183,
                                 "cache_read_input_tokens": 366705, "output_tokens": 13405}),
            ("claude-sonnet-5", {"input_tokens": 4, "cache_creation_input_tokens": 100,
                                 "cache_read_input_tokens": 250000, "output_tokens": 50}),
            ("<synthetic>", {"input_tokens": 0, "output_tokens": 0})]:
        entry = t.text("Neutral sample text.")
        entry["message"]["model"] = model
        entry["message"]["usage"] = usage
    return t, None, {}


def record_zoo():
    # One record of every kind the census of a long session has, so that the
    # reader's list of the kinds it knows is checked against real names.
    t = Transcript()
    t.raw("ai-title", aiTitle="Neutral title")
    t.raw("agent-name", agentName="Neutral title")
    t.raw("mode", mode="normal")
    t.raw("atis-latch", atis="x")
    t.raw("api-request-route", provider="neutral", credential="neutral")
    t.raw("worktree-state", worktreeSession={})
    t.raw("relocated", relocatedCwd="/work/sample")
    t.raw("tools-used", tools=["Bash"])
    t.raw("pr-link", prNumber=1, prUrl="https://example.invalid/pr/1", prRepository="sample/sample",
          timestamp="2026-01-01T00:00:00.000Z")
    t.raw("file-history-snapshot", messageId="uuid-1", snapshot={}, isSnapshotUpdate=False)
    t.raw("file-history-delta", messageId="uuid-1", snapshotMessageId="uuid-1", backup={},
          trackingPath="/work/sample/a.txt", timestamp="2026-01-01T00:00:00.000Z")
    t.raw("api-request", id="req-1", params={}, timestamp="2026-01-01T00:00:00.000Z")
    t.raw("api-request-blob", hash="blob-1", message={"role": "user", "content": []})
    t.raw("api-request-shape", shape={}, shapeHash="shape-1", timestamp="2026-01-01T00:00:00.000Z")
    t.user("Neutral sample prompt.")
    for kind in ["hook_success", "hook_additional_context", "environment", "model", "deferred_tools_delta",
                 "agent_listing_delta", "mcp_instructions_delta", "skill_listing", "auto_mode", "instructions",
                 "session_context", "date", "remote_session_change", "prompt_snapshot", "task_reminder",
                 "nested_memory", "deferred_tools_record", "silent_turn_reminder", "edited_text_file",
                 "compact_file_reference", "task_status", "thinking_drop", "total_tokens_reminder",
                 "read_truncation_notice"]:
        t.attach({"type": kind})
    t.add("system", None, subtype="turn_duration", durationMs=1000, messageCount=2, isMeta=False).pop("message")
    t.add("system", None, subtype="stop_hook_summary", hookCount=0, hookInfos=[], hookErrors=[],
          preventedContinuation=False, level="suggestion").pop("message")
    t.text("Neutral sample text.")
    t.raw("last-prompt", lastPrompt="Neutral sample prompt.", leafUuid="uuid-1")
    return t, None, {}


def typed_image_real():
    # The record is a real one, kept as it is in typed_image_real.jsonl.
    t = Transcript()
    with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "typed_image_real.jsonl")) as f:
        t.entries = [json.loads(line) for line in f if line.strip()]
    return t, None, {}


CONTEXT_MARKDOWN = """## Context Usage

**Model:** claude-opus-5-5  
**Tokens:** 83.7k / 200k (42%)

### Estimated usage by category

| Category | Tokens | Percentage |
|----------|--------|------------|
| System prompt | 2.7k | 1.4% |
| System tools | 7k | 3.5% |
| MCP server instructions | 239 | 0.1% |
| MCP tools (deferred) | 289.3k | 144.6% |
| System tools (deferred) | 13.7k | 6.8% |
| Memory files | 14.4k | 7.2% |
| Skills | 6.7k | 3.4% |
| Messages | 52.7k | 26.3% |
| Free space | 83.3k | 41.6% |
| Autocompact buffer | 33k | 16.5% |

### Other MCP tools, by server

| Server | Tokens |
|--------|--------|
| sample | 1.2k |
"""


def context_real():
    # Written by hand, only the updates are the adapter's: repeats the real
    # records of `/context` of Claude Code 2.1.325, the command and the picture
    # of the screen as `system` records, then the Markdown of it as a meta
    # `user` record, which is no message of the person.
    t = Transcript()
    t.user("Neutral sample prompt.", origin={"kind": "human"}, promptId="prompt-1")
    t.text("Neutral sample text.")
    t.add("system", None, subtype="local_command",
          content="<command-name>/context</command-name>\n            <command-message>context</command-message>\n"
                  "            <command-args></command-args>").pop("message")
    t.add("system", None, subtype="local_command",
          content="<local-command-stdout> \u001b[1mContext Usage\u001b[22m</local-command-stdout>").pop("message")
    t.user(CONTEXT_MARKDOWN, isMeta=True, promptId="prompt-2")
    t.text("Neutral text after the command.")
    for entry in t.entries:
        entry["version"] = "2.1.325"
    return t, None, {}


CASES = [plain_turn, thinking_turn, user_blocks, interrupt, tool_call, edit_call, write_call, tool_pending, tool_error, plan, compact,
         agent_call, tail, question_rejected, agent_async, queued_real, queued_waiting, notice_real, pasted_text, big_usage, record_zoo, typed_image_real,
         context_real]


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
