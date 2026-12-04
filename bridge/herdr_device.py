#!/usr/bin/env python3
"""Device bridge. Run by sshd as a forced command; speaks JSON lines on stdio.

out: {"agents":[{id,title,status,mach}], "multi":bool, "view":{id,title,status,runs:[[[text,rgb]]],q,opts:[[key,label]]}|null,
      "usage":{h5,d7,h5_reset}|null}      (one line per second, doubles as heartbeat)
in:  {"id":"w1:p4","key":"1"}              (key: 1-9, esc, enter, left/right/up/down/tab)
     {"watch":"w1:p4"} | {"watch":null}     (which agent's screen to stream as "view")
"""
import glob
import json
import os
import re
import selectors
import shutil
import subprocess
import sys
import threading
import time
from datetime import datetime, timezone

# HERDR_BIN / HERDR_SOCKET_PATH come from the pairing code (v2 launcher); sshd PATH is minimal.
HERDR = (os.environ.get("HERDR_BIN")
         or ("/opt/homebrew/bin/herdr" if os.path.exists("/opt/homebrew/bin/herdr") else shutil.which("herdr")))
HOME = os.path.expanduser("~")
HEELER_CFG = f"{HOME}/.config/herdr/plugins/config/heeler"
HEELER_GLOB = f"{HOME}/.config/herdr/plugins/github-installations/heeler-*/*/checkout/src/usage-query.js"
TZ = "UTC"  # only affects daily buckets, which we ignore
TICK_S = 1
USAGE_EVERY_S = 300
TEXT_LINES = 18
KEYS = {*"123456789", "esc", "enter", "left", "right", "up", "down", "tab"}

ANSI = re.compile(r"\x1b\[[0-9;?]*[ -/]*[@-~]|\x1b\][^\x07]*\x07")
OPTION = re.compile(r"^\s*[❯>]?\s*(\d)\.\s+(.+?)\s*$")


def sanitize(s):
    """Strip ANSI and non-ASCII (device font has no box/arrow glyphs)."""
    s = ANSI.sub("", s)
    return "".join(c if c == "\n" or 32 <= ord(c) < 127 else " " for c in s)


RULE = re.compile(r"─{10,}")
SGR = re.compile(r"\x1b\[([0-9;:]*)m")
OTHER_ESC = re.compile(r"\x1b\[[0-9;?]*[ -/]*[@-ln-~]|\x1b\][^\x07\x1b]*(?:\x07|\x1b\\)")
# 16 basic colours, tuned for a dark background
BASIC = ["6e7681", "f85149", "3fb950", "d29922", "58a6ff", "bc8cff", "56d4dd", "e6edf3",
         "8b949e", "ff7b72", "56d364", "e3b341", "79c0ff", "d2a8ff", "76e3ea", "ffffff"]


def tail_idx(plain, n=TEXT_LINES):
    """Indexes of the lines worth showing: Claude's input box (rule, prompt, rule) and the status
    line below it are chrome, not content, so cut from the second-to-last rule when only a few
    lines follow it. Blank lines are dropped."""
    end = len(plain)
    rules = [i for i, l in enumerate(plain) if RULE.search(l)]
    if len(rules) >= 2 and len(plain) - rules[-2] <= 10:
        end = rules[-2]
    return [i for i in range(end) if plain[i].strip()][-n:]


def color_hex(params, cur):
    """Foreground colour after one SGR sequence ("" = default)."""
    p = [int(x) if x.isdigit() else 0 for x in params.replace(":", ";").split(";")] if params else [0]
    i = 0
    while i < len(p):
        c = p[i]
        if c in (0, 39):
            cur = ""
        elif 30 <= c <= 37:
            cur = BASIC[c - 30]
        elif 90 <= c <= 97:
            cur = BASIC[c - 90 + 8]
        elif c == 38 and i + 1 < len(p):
            if p[i + 1] == 2 and i + 4 < len(p):
                cur = "%02x%02x%02x" % tuple(min(255, v) for v in p[i + 2:i + 5])
                i += 4
            elif p[i + 1] == 5 and i + 2 < len(p):
                n = p[i + 2]
                if n < 16:
                    cur = BASIC[n]
                elif n < 232:
                    n -= 16
                    cur = "%02x%02x%02x" % tuple(0 if v == 0 else 55 + 40 * v for v in (n // 36, n // 6 % 6, n % 6))
                else:
                    g = 8 + 10 * (n - 232)
                    cur = "%02x%02x%02x" % (g, g, g)
                i += 2
        i += 1
    return cur


def tail_runs(raw, n=24, width=100):
    """The tail as colour runs: [[ [text, "rrggbb" or ""], ... ], ...] one list per line."""
    lines = raw.splitlines()
    plain = [ANSI.sub("", l).rstrip() for l in lines]
    out = []
    for i in tail_idx(plain, n):
        runs, cur, used = [], "", 0
        pos = 0
        line = lines[i]
        for m in re.finditer(SGR.pattern + "|" + OTHER_ESC.pattern, line):
            seg = line[pos:m.start()]
            pos = m.end()
            if seg and used < width:
                seg = sanitize(seg)[:width - used]
                used += len(seg)
                if runs and runs[-1][1] == cur:
                    runs[-1][0] += seg
                else:
                    runs.append([seg, cur])
            if m.group(1) is not None and line[m.start():m.end()].endswith("m"):
                cur = color_hex(m.group(1), cur)
        seg = sanitize(line[pos:])[:max(0, width - used)]
        if seg:
            if runs and runs[-1][1] == cur:
                runs[-1][0] += seg
            else:
                runs.append([seg, cur])
        if runs:
            runs[-1][0] = runs[-1][0].rstrip()
        out.append([r for r in runs if r[0]])
    return out


def parse_options(raw):
    """Numbered options from the raw (pre-sanitize) screen text; last block wins.
    Indented lines under an option are its description and are appended to the label."""
    opts = []
    in_opt = False
    for line in raw.splitlines():
        line = ANSI.sub("", line).strip("│ \t")  # Claude draws prompts inside a box
        m = OPTION.match(line)
        if m:
            if m.group(1) == "1":
                opts = []  # new list starts at 1
            opts.append([m.group(1), sanitize(m.group(2).replace("✔", "x").replace("✓", "x")).strip()])
            in_opt = True
        elif in_opt and line.strip() and not re.search(r"(?i)enter to|esc to|↑|↓", line) \
                and not re.fullmatch(r"[─━\-=\s]*", line) and line.strip() != "Submit":
            if len(opts[-1][1]) < 200:
                opts[-1][1] += "\n" + sanitize(line).strip()
        else:
            in_opt = False
    return opts


def parse_question(raw, n=3):
    """The (up to n) lines just above the last numbered-option block: the prompt's question."""
    pre, q, in_opt = [], [], False
    for line in raw.splitlines():
        line = ANSI.sub("", line).strip("│ \t")
        m = OPTION.match(line)
        if m:
            if m.group(1) == "1" and not in_opt:
                q = pre[-n:]
            in_opt = True
        elif in_opt and line.strip():
            continue  # option description
        elif line.strip() and not re.fullmatch(r"[─━\-=\s]*", line):
            in_opt = False
            pre.append(sanitize(line).strip())
        else:
            in_opt = False
    return " ".join(q)


def valid_command(cmd, agent_ids):
    return (isinstance(cmd, dict) and cmd.get("key") in KEYS and cmd.get("id") in agent_ids)


def valid_watch(cmd, agent_ids):
    """{"watch": "<pane id>"} opens an agent's screen, {"watch": null} goes back to the list."""
    return isinstance(cmd, dict) and "watch" in cmd and (cmd["watch"] is None or cmd["watch"] in agent_ids)


def herdr(*args, machine=None, timeout=4):
    """Run the herdr CLI, on a saved SSH machine if given. The main loop makes up to three calls per
    tick, so the default timeout keeps it under the device idle limit (15 s)."""
    cmd = [HERDR, "--machine", machine, *args] if machine else [HERDR, *args]
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
    if r.returncode:
        raise RuntimeError(r.stderr.strip())
    return r.stdout


def list_agents():
    return json.loads(herdr("agent", "list"))["result"]["agents"]


def machine_items(obj):
    """(label, ssh target or None) of the enabled saved SSH machines from `herdr machine list --json`:
    a list of {"id","label","target","session","enabled"}. Also accepts a dict holding that list (possibly
    under "result") and a name or id in place of the label."""
    if isinstance(obj, dict):
        obj = obj.get("result", obj)
    if isinstance(obj, dict):
        obj = next((v for v in obj.values() if isinstance(v, list)), [])
    items = []
    for m in obj if isinstance(obj, list) else []:
        if isinstance(m, dict) and m.get("enabled") is not False:
            name = m.get("label") or m.get("name") or m.get("id")
            if name:
                items.append((str(name), m.get("target") if isinstance(m.get("target"), str) else None))
    return items


def parse_machines(obj):
    return [n for n, _ in machine_items(obj)]


# Context size of a Claude session from its log, local or on a saved machine. The one source text runs here
# (exec) and, for remote agents, on the machine over ssh, so both read the log the same way.
CTX_SRC = '''import json
def last_tokens(path, size):
    with open(path, "rb") as f:  # the newest usage is near the end: read the tail only
        f.seek(max(0, size - 400000))
        lines = f.read().decode("utf-8", "replace").splitlines()
    for l in reversed(lines):
        if '"usage"' not in l:
            continue
        try:
            m = json.loads(l).get("message") or {}
        except ValueError:
            continue
        u = m.get("usage")
        if m.get("role") == "assistant" and u:
            return u.get("input_tokens", 0) + u.get("cache_creation_input_tokens", 0) + u.get("cache_read_input_tokens", 0)
'''
exec(CTX_SRC)
SESSION_ID = re.compile(r"[0-9a-f-]{36}")


def remote_script(sids):
    """Program for `python3 -` on a saved machine: {session id: tokens} for the given sessions."""
    assert all(SESSION_ID.fullmatch(x) for x in sids)
    return CTX_SRC + "import glob, os\nout = {}\nfor s in %s:\n    for p in glob.glob(os.path.expanduser('~/.claude/projects/*/%%s.jsonl' %% s)):\n        try:\n            out[s] = last_tokens(p, os.path.getsize(p))\n        except OSError:\n            pass\n        break\nprint(json.dumps(out))\n" % json.dumps(sorted(sids))


def remote_tokens(target, sids):
    """Tokens per session on the machine behind an ssh target; {} when it cannot be reached without a
    password prompt (BatchMode). One connection is kept open between polls."""
    if not sids or not target or target.startswith("-"):
        return {}
    key = f"{HOME}/.ssh/herdr_device"  # a key without passphrase made for this: the session has no ssh-agent
    cmd = ["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=5", "-o", "ControlMaster=auto",
           "-o", "ControlPath=/tmp/herdr-device-%C", "-o", "ControlPersist=120"]
    if os.path.exists(key):
        cmd += ["-i", key]
    cmd += ["--", target, "python3", "-"]
    try:
        r = subprocess.run(cmd, input=remote_script(sids), capture_output=True, text=True, timeout=10)
        return {k: v for k, v in json.loads(r.stdout).items() if isinstance(v, int)} if r.returncode == 0 else {}
    except Exception:
        return {}


class Remotes:
    """Agents on the saved SSH machines (herdr's `machine` feature), refreshed on background threads so
    a slow or unreachable machine never holds back the heartbeat. Their pane and tab ids are made unique
    with a per-machine tag ("r1:w1:p4"); targets maps such an id back to (machine, pane id)."""
    EVERY_S = 3

    def __init__(self):
        self.lock = threading.Lock()
        self.tags = {}     # machine label -> "r1", "r2", ... in order of first sight
        self.data = {}     # machine label -> (agents, tabs), last good fetch
        self.active = set()
        self.ssh = {}      # machine label -> ssh target
        self.tokens = {}   # machine label -> {session id: context tokens}

    def start(self):
        threading.Thread(target=self._discover, daemon=True).start()

    def _discover(self):
        while True:
            try:
                items = machine_items(json.loads(herdr("machine", "list", "--json", timeout=8)))
            except Exception:
                items = []
            with self.lock:
                self.active = {n for n, _ in items}
                for n, target in items:
                    self.ssh[n] = target
                    if n not in self.tags:
                        self.tags[n] = "r%d" % (len(self.tags) + 1)
                        threading.Thread(target=self._poll, args=(n,), daemon=True).start()
                        threading.Thread(target=self._poll_tokens, args=(n,), daemon=True).start()
            time.sleep(60)

    def _poll(self, name):
        while True:
            with self.lock:
                if name not in self.active:
                    self.data.pop(name, None)
            if name in self.active:
                try:
                    agents = json.loads(herdr("agent", "list", machine=name, timeout=8))["result"]["agents"]
                    tabs = json.loads(herdr("tab", "list", machine=name, timeout=8))["result"]["tabs"]
                    with self.lock:
                        self.data[name] = (agents, {t["tab_id"]: t["label"] for t in tabs})
                except Exception:
                    with self.lock:
                        self.data.pop(name, None)  # unreachable: its agents disappear
            time.sleep(self.EVERY_S)

    TOKENS_EVERY_S = 10

    def _poll_tokens(self, name):
        """Context sizes of the machine's Claude sessions, read there over ssh (herdr itself has no way to
        run a command or read a file on a saved machine). Missing = no number on the row."""
        while True:
            with self.lock:
                ags = self.data.get(name, ([], {}))[0]
                target = self.ssh.get(name)
            sids = {(a.get("agent_session") or {}).get("value") for a in ags if a.get("agent") == "claude"}
            sids = {x for x in sids if isinstance(x, str) and SESSION_ID.fullmatch(x)}
            got = remote_tokens(target, sids)
            with self.lock:
                self.tokens[name] = got
            time.sleep(self.TOKENS_EVERY_S)

    def collect(self, targets):
        """Remote agents shaped like local ones (unique pane_id/tab_id, "_machine" set), their tab
        labels, and targets filled in."""
        agents, tabs = [], {}
        with self.lock:
            items = [(n, self.tags[n], self.data[n], dict(self.tokens.get(n, {}))) for n in sorted(self.data, key=lambda n: self.tags[n])]
        for name, tag, (ags, tbs), toks in items:
            for a in ags:
                b = dict(a, pane_id=f"{tag}:{a['pane_id']}", tab_id=f"{tag}:{a.get('tab_id')}", _machine=name)
                sid = (a.get("agent_session") or {}).get("value")
                if sid in toks:
                    b["_tokens"] = toks[sid]
                targets[b["pane_id"]] = (name, a["pane_id"])
                agents.append(b)
            tabs.update({f"{tag}:{k}": v for k, v in tbs.items()})
        return agents, tabs


CONTEXT_WINDOW = 1_000_000  # ponytail: assumed for current Claude models; the session log does not record the window size
_ctx_cache = {}  # session id -> (mtime, size, tokens)


def context_tokens(agent):
    """Tokens in a Claude agent's context right now: the last assistant message's input side
    (the number Claude Code shows next to its percentage). None if not Claude / no log yet."""
    sess = (agent.get("agent_session") or {}).get("value")
    if agent.get("agent") != "claude" or not sess or not SESSION_ID.fullmatch(sess):
        return None
    path = next(iter(glob.glob(f"{HOME}/.claude/projects/*/{sess}.jsonl")), None)
    if not path:
        return None
    try:
        st = os.stat(path)
        hit = _ctx_cache.get(sess)
        if hit and hit[:2] == (st.st_mtime, st.st_size):
            return hit[2]
        tokens = last_tokens(path, st.st_size)
        _ctx_cache[sess] = (st.st_mtime, st.st_size, tokens)
        return tokens
    except OSError:
        return None


def usage():
    """5h / 7d plan utilisation via the Heeler plugin's cache. None if unavailable."""
    qs = glob.glob(HEELER_GLOB)
    if not qs:
        return None
    env = {**os.environ, "HERDR_PLUGIN_CONFIG_DIR": HEELER_CFG,
           "HERDR_SOCKET_PATH": os.environ.get("HERDR_SOCKET_PATH", f"{HOME}/.config/herdr/herdr.sock")}
    node = shutil.which("node") or "/opt/homebrew/bin/node"
    try:
        r = subprocess.run([node, qs[0], "--tz", TZ, "--claude-limits", "--no-codex-limits", "--no-agy-limits"],
                           capture_output=True, text=True, timeout=20, env=env, cwd="/",
                           stdin=subprocess.DEVNULL)
        prog = next(p for p in json.loads(r.stdout)["programs"] if p["program"] == "claude")
        w = {x["id"]: x for x in prog["usageLimits"]["windows"]}
        reset = datetime.fromisoformat(w["fiveHour"]["resetsAt"].replace("Z", "+00:00")).astimezone()
        out = {"h5": round(w["fiveHour"]["usedPercent"]), "d7": round(w["sevenDay"]["usedPercent"]),
               "h5_reset": reset.strftime("%H:%M")}
        r7 = w["sevenDay"].get("resetsAt")
        if r7:  # weekday + time, e.g. "Thu 14:00"
            out["d7_reset"] = datetime.fromisoformat(r7.replace("Z", "+00:00")).astimezone().strftime("%a %H:%M")
        return out
    except Exception as e:
        try:  # headless over ssh: leave the reason where it can be read on the Mac
            with open("/tmp/herdr-device-usage.log", "w") as f:
                f.write(f"{datetime.now()} {type(e).__name__}: {e}\n")
                f.write(f"rc={locals().get('r') and r.returncode}\nstdout={(locals().get('r') and r.stdout or '')[:500]}\n")
                f.write(f"stderr={(locals().get('r') and r.stderr or '')[:500]}\nnode={node}\n")
        except Exception:
            pass
        return None


def display_asleep():
    """True when the Mac's screen is off (display sleep, lid closed), None if unknown. Lets the device follow it."""
    try:
        import ctypes
        cg = ctypes.CDLL("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics")
        cg.CGMainDisplayID.restype = ctypes.c_uint32
        cg.CGDisplayIsAsleep.argtypes = [ctypes.c_uint32]
        return bool(cg.CGDisplayIsAsleep(cg.CGMainDisplayID()))
    except Exception:
        return None


_dark_cache = [0.0, None]


def mac_dark():
    """True/False for the Mac's Dark/Light appearance (cached 5 s: it costs a process), None if unknown."""
    now = time.monotonic()
    if now - _dark_cache[0] > 5:
        _dark_cache[0] = now
        try:
            r = subprocess.run(["/usr/bin/defaults", "read", "-g", "AppleInterfaceStyle"],
                               capture_output=True, text=True, timeout=3)
            _dark_cache[1] = r.stdout.strip() == "Dark"  # the key is absent in Light mode
        except Exception:
            _dark_cache[1] = None
    return _dark_cache[1]


def tab_labels():
    """tab_id -> the name shown on the herdr tab (what the user called it)."""
    try:
        return {t["tab_id"]: t["label"] for t in json.loads(herdr("tab", "list"))["result"]["tabs"]}
    except Exception:
        return {}


def snapshot(agents, tabs=None, watch=None, seen=None, targets=None):
    """Agent rows, plus the screen tail + options of the one the device is watching (any status)."""
    tabs = tabs or {}
    out = [{"id": a["pane_id"],
            "title": sanitize(tabs.get(a.get("tab_id")) or a.get("terminal_title_stripped") or a.get("agent", "?"))[:40],
            "status": a["agent_status"], "mach": a.get("_machine", "Local")} for a in agents]
    for row, a in zip(out, agents):
        t = a.get("_tokens") if "_machine" in a else context_tokens(a)  # the session logs are on this Mac only
        if t:
            row["ctx"], row["ctx_pct"] = t, min(100, round(t * 100 / CONTEXT_WINDOW))
    if seen is not None:  # "done" = finished, not yet looked at; opening the agent here counts as looking
        for a in out:
            if a["status"] != "done":
                seen.discard(a["id"])
            elif a["id"] == watch:
                seen.add(a["id"])
            if a["id"] in seen:
                a["status"] = "idle"
    view = None
    cur = next((a for a in out if a["id"] == watch), None)
    if cur:
        machine, pane = (targets or {}).get(cur["id"], (None, cur["id"]))
        raw = herdr("agent", "read", pane, "--source", "visible", "--lines", "40", "--ansi", machine=machine)
        view = {"id": cur["id"], "title": cur["title"], "status": cur["status"],
                "runs": tail_runs(raw), "q": "", "opts": []}
        if cur["status"] == "blocked":  # numbered lists in normal output are not prompts
            view["opts"], view["q"] = parse_options(raw), parse_question(raw)
    return out, view


def selftest():
    raw = "\x1b[1mDo you want to proceed?\x1b[0m\n│ ❯ 1. Yes\n│   2. Yes, and don't ask again\n│   3. No, tell Claude what to do (esc)\n"
    assert parse_options(raw) == [["1", "Yes"], ["2", "Yes, and don't ask again"],
                                  ["3", "No, tell Claude what to do (esc)"]], parse_options(raw)
    assert parse_options("1. [✔] a\n   why\n   Submit\n  ─────\n2. [ ] b") == [["1", "[x] a\nwhy"], ["2", "[ ] b"]]
    assert parse_options("1. a\n2. b\n1. c\n2. d") == [["1", "c"], ["2", "d"]]
    assert parse_options("│ ❯ 1. Yes\n│     Run it now\n│   2. No\n│     Skip\n│\n│ Enter to select") == [["1", "Yes\nRun it now"], ["2", "No\nSkip"]]
    assert parse_options("no options here") == []
    seen = set()
    ag = [{"pane_id": "p1", "agent_status": "done"}]
    assert snapshot(ag, watch=None, seen=seen)[0][0]["status"] == "done"
    global herdr
    real, herdr = herdr, lambda *a, **k: ""
    assert snapshot(ag, watch="p1", seen=seen)[0][0]["status"] == "idle"
    herdr = real
    assert snapshot(ag, watch=None, seen=seen)[0][0]["status"] == "idle"
    ag[0]["agent_status"] = "working"
    assert snapshot(ag, seen=seen)[0][0]["status"] == "working" and not seen
    assert parse_machines({"result": {"machines": [{"label": "carbonair"}, {"name": "b", "enabled": False}, {"id": "c1"}]}}) == ["carbonair", "c1"]
    assert parse_machines([{"label": "x"}]) == ["x"] and parse_machines({"result": {}}) == [] and parse_machines("junk") == []
    real_list = [{"id": "d93", "label": "carbonair", "target": "carbonair", "session": "default", "enabled": True, "selected": True},
                 {"id": "x", "label": "off", "target": "off", "enabled": False}]
    assert machine_items(real_list) == [("carbonair", "carbonair")] and machine_items([{"label": "a"}]) == [("a", None)]
    import tempfile
    sid = "0df38090-82ff-4c26-9174-d01609163187"
    with tempfile.TemporaryDirectory() as home:  # the program sent to a machine, run as `python3 -` there
        os.makedirs(f"{home}/.claude/projects/p")
        with open(f"{home}/.claude/projects/p/{sid}.jsonl", "w") as f:
            f.write(json.dumps({"message": {"role": "assistant", "usage": {"input_tokens": 3, "cache_creation_input_tokens": 100, "cache_read_input_tokens": 1000}}}) + "\n")
            f.write(json.dumps({"message": {"role": "user"}}) + "\n")
        r = subprocess.run([sys.executable, "-"], input=remote_script([sid]), capture_output=True, text=True, env={**os.environ, "HOME": home})
        assert json.loads(r.stdout) == {sid: 1103}, (r.stdout, r.stderr)
    assert remote_tokens("-oProxyCommand=x", [sid]) == {} and remote_tokens("host", []) == {}
    rem = Remotes()
    rem.tags, rem.data = {"carbonair": "r1"}, {"carbonair": ([{"pane_id": "w1:p4", "tab_id": "w1:t4", "agent_status": "idle", "agent": "claude"}], {"w1:t4": "Main"})}
    tg = {}
    far, far_tabs = rem.collect(tg)
    assert far[0]["pane_id"] == "r1:w1:p4" and tg == {"r1:w1:p4": ("carbonair", "w1:p4")} and far_tabs == {"r1:w1:t4": "Main"}
    rows, _ = snapshot(far, far_tabs, None, None, tg)
    assert rows[0]["id"] == "r1:w1:p4" and rows[0]["mach"] == "carbonair" and rows[0]["title"] == "Main" and "ctx" not in rows[0]
    assert snapshot([{"pane_id": "w1:p1", "agent_status": "idle"}])[0][0]["mach"] == "Local"
    rem.data["carbonair"][0][0].update(agent_session={"value": sid})
    rem.tokens = {"carbonair": {sid: 250000}}
    far2, _ = rem.collect({})
    row2 = snapshot(far2, {}, None, None, {})[0][0]
    assert row2["ctx"] == 250000 and row2["ctx_pct"] == 25, row2
    assert valid_command({"id": "r1:w1:p4", "key": "1"}, {"r1:w1:p4"}) and not valid_command({"id": "w1:p4", "key": "1"}, {"r1:w1:p4"})
    assert parse_question("Do you want to proceed?\n│ ❯ 1. Yes\n│   2. No") == "Do you want to proceed?"
    assert sanitize("\x1b[31m❯ hi─\x1b[0m") == "  hi "
    def tail_text(raw, n=TEXT_LINES):  # plain text of the lines tail_idx keeps
        plain = [l.rstrip() for l in ANSI.sub("", raw).splitlines()]
        return "\n".join(plain[i] for i in tail_idx(plain, n))
    assert tail_text("a\n\n\nb\nc", 2) == "b\nc"
    assert tail_text("work\n✳ Whisking\n" + "─" * 20 + " x ─\n❯\n" + "─" * 20 + "\n  status\n  more") == "work\n✳ Whisking"
    assert valid_command({"id": "w1:p1", "key": "1"}, {"w1:p1"})
    assert valid_command({"id": "w1:p1", "key": "esc"}, {"w1:p1"})
    assert not valid_command({"id": "w1:p1", "key": "rm"}, {"w1:p1"})
    assert not valid_command({"id": "w9:p9", "key": "1"}, {"w1:p1"})
    assert not valid_command("1", {"w1:p1"})
    assert valid_watch({"watch": None}, set()) and valid_watch({"watch": "w1:p1"}, {"w1:p1"})
    assert not valid_watch({"watch": "w9:p9"}, {"w1:p1"}) and not valid_watch({"id": "w1:p1"}, {"w1:p1"})
    print("ok")


def main():
    sel = selectors.DefaultSelector()
    os.set_blocking(sys.stdin.fileno(), False)
    sel.register(sys.stdin, selectors.EVENT_READ)
    buf, ids, usage_box, watch, seen = "", set(), [None], None, set()
    targets = {}  # agent id -> (saved machine or None, pane id), rebuilt every tick
    remotes = Remotes()
    remotes.start()

    def refresh_usage():  # slow (node + network): off the heartbeat loop
        good_at = 0
        while True:
            u = usage()
            if u:
                good_at = time.time()
            if u or time.time() - good_at > 3600:  # a failed refresh (rate limit, offline) keeps the last numbers for an hour
                usage_box[0] = u
            time.sleep(USAGE_EVERY_S)

    threading.Thread(target=refresh_usage, daemon=True).start()
    while True:
        usage_val = usage_box[0]
        try:
            agents = list_agents()
            targets = {a["pane_id"]: (None, a["pane_id"]) for a in agents}
            far, far_tabs = remotes.collect(targets)
            agents += far
            ids = {a["pane_id"] for a in agents}
            out, view = snapshot(agents, {**tab_labels(), **far_tabs}, watch, seen, targets)
            line = {"agents": out, "multi": bool(far), "view": view, "usage": usage_val, "asleep": display_asleep(), "dark": mac_dark()}
        except Exception as e:  # herdr down: keep heartbeat so device shows the reason
            line = {"agents": [], "view": None, "usage": usage_val, "asleep": display_asleep(), "dark": mac_dark(), "error": sanitize(str(e))[:80]}
        sys.stdout.write(json.dumps(line, separators=(",", ":")) + "\n")
        sys.stdout.flush()
        # wait up to one tick for device input; stdin EOF = device gone, exit
        for _ in sel.select(TICK_S):
            try:
                chunk = os.read(sys.stdin.fileno(), 4096)
            except BlockingIOError:
                continue
            if not chunk:
                return
            buf += chunk.decode("utf-8", "replace")
            *lines, buf = buf.split("\n")
            for l in lines:
                try:
                    cmd = json.loads(l)
                except ValueError:
                    continue
                if valid_watch(cmd, ids):
                    watch = cmd["watch"]
                elif valid_command(cmd, ids):
                    try:
                        machine, pane = targets.get(cmd["id"], (None, cmd["id"]))
                        herdr("agent", "send-keys", pane, cmd["key"], machine=machine)
                    except Exception:
                        pass


if __name__ == "__main__":
    selftest() if "--selftest" in sys.argv else main()
