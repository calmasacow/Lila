"""Runs every corpus tool's driver in lilabatch and reports what passes and what Lila lacks.

maya_harness.py [tools...] --lilabatch <exe> [--root X:/maya-corpus] [--out <dir>] [--jobs 8] [--timeout 180] [--verbose]

A driver (tests/mayacompat/drivers/<tool>.py) is a list of steps, each a function taking the tool's folder, that does what a
user of the tool would and asserts the result. A tool passes when every step does. The report ranks what was missing.
"""

import argparse
import collections
import concurrent.futures
import datetime
import json
import os
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DRIVERS = os.path.join(REPO, "tests", "mayacompat", "drivers")
RUNNER = os.path.join(DRIVERS, "_run.py")


def driver_of(tool):
    return os.path.join(DRIVERS, tool.get("driver") or tool["name"].replace("-", "_").replace(".", "_") + ".py")


def run_tool(tool, args):
    driver = driver_of(tool)
    if not os.path.isfile(driver):
        return {"tool": tool["name"], "category": tool["category"], "steps": [], "state": "no driver"}
    result = os.path.abspath(os.path.join(args.out, tool["name"] + ".json"))
    if os.path.exists(result):
        os.remove(result)
    config = os.path.abspath(os.path.join(args.out, "config", tool["name"]))
    os.makedirs(config, exist_ok=True)
    env = dict(os.environ, QT_QPA_PLATFORM="offscreen", LILA_CRASH_NO_UI="1", LILA_CONFIG_DIR=config, LILA_LOG_LEVEL="warning")
    command = [os.path.abspath(args.lilabatch), "-q", "-b", RUNNER, driver, os.path.join(args.root, tool["name"]), result]
    log_path = os.path.join(args.out, tool["name"] + ".log")
    crashed = None
    with open(log_path, "w", encoding="utf-8", errors="replace") as log:
        try:
            code = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, env=env, timeout=args.timeout).returncode
            if code not in (0, 1):
                crashed = f"exit code {code & 0xFFFFFFFF:#x}"
        except subprocess.TimeoutExpired:
            crashed = f"timed out after {args.timeout} s"
    data = {"steps": [], "unsupported": {}, "calls": {}}
    if os.path.exists(result):
        with open(result, encoding="utf-8") as f:
            data = json.load(f)
    if not crashed and len(data["steps"]) != data.get("count", -1):
        crashed = "stopped before its last step"
    if crashed:
        data["steps"].append({"name": data.get("running", "start"), "ok": False, "error": crashed})
    good = bool(data["steps"]) and all(s["ok"] for s in data["steps"])
    return {"tool": tool["name"], "category": tool["category"], "state": "pass" if good else "fail", **data}


def report(results, args):
    ran = [r for r in results if r["state"] != "no driver"]
    passed = [r for r in ran if r["state"] == "pass"]
    steps = [s for r in ran for s in r["steps"]]
    missing, calls = collections.Counter(), collections.Counter()
    tools_missing = collections.defaultdict(set)
    for r in ran:
        for what, n in r.get("unsupported", {}).items():
            missing[what] += n
            tools_missing[what].add(r["tool"])
        calls.update(r.get("calls", {}))
    for r in sorted(results, key=lambda r: (r["state"], r["tool"])):
        ok = sum(s["ok"] for s in r["steps"])
        print(f"{r['state']:9} {r['tool']:26} {ok}/{len(r['steps'])}")
        for s in r["steps"]:
            if not s["ok"]:
                print(f"            {s['name']}: {s['error'][:220 if not args.verbose else 2000]}")
    print(f"\n{len(passed)}/{len(ran)} tools pass, {sum(s['ok'] for s in steps)}/{len(steps)} steps, "
          f"{sum(calls.values()) - sum(missing.values())}/{sum(calls.values())} calls supported")
    print("\nMissing, by tools then calls:")
    for what in sorted(missing, key=lambda w: (-len(tools_missing[w]), -missing[w]))[:40]:
        print(f"  {len(tools_missing[what]):3} {missing[what]:5}  {what}")
    by_category = collections.defaultdict(list)
    for r in ran:
        by_category[r["category"]].append(r["state"] == "pass")
    summary = {
        "date": datetime.datetime.now().isoformat(timespec="seconds"),
        "tools": len(ran),
        "passed": len(passed),
        "steps": len(steps),
        "stepsPassed": sum(s["ok"] for s in steps),
        "categories": {k: [sum(v), len(v)] for k, v in sorted(by_category.items())},
    }
    with open(os.path.join(args.out, "report.json"), "w", encoding="utf-8") as f:
        json.dump({"summary": summary, "results": results, "missing": missing.most_common()}, f, indent=1)
    if not args.tools:
        history = os.path.join(args.out, "history.json")
        past = []
        if os.path.exists(history):
            with open(history, encoding="utf-8") as f:
                past = json.load(f)
        with open(history, "w", encoding="utf-8") as f:
            json.dump(past + [summary], f, indent=1)
    return len(passed) == len(ran)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("tools", nargs="*")
    parser.add_argument("--lilabatch", required=True)
    parser.add_argument("--root", default=os.environ.get("LILA_MAYA_CORPUS", "X:/maya-corpus"))
    parser.add_argument("--out", default=os.path.join(REPO, "build-wt", "mayacompat"))
    parser.add_argument("--jobs", type=int, default=8)
    parser.add_argument("--timeout", type=float, default=180)
    parser.add_argument("--verbose", action="store_true")
    args = parser.parse_args()
    sys.path.insert(0, os.path.join(REPO, "scripts"))
    import maya_corpus

    if not os.path.isdir(args.root):
        print(f"no corpus at {args.root} (scripts/maya_corpus.py fetch)")
        return 0
    os.makedirs(args.out, exist_ok=True)
    tools = [t for t in maya_corpus.load()["tools"] if (t["name"] in args.tools if args.tools else not t.get("excluded"))]
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        results = list(pool.map(lambda t: run_tool(t, args), tools))
    return 0 if report(results, args) else 1


if __name__ == "__main__":
    sys.exit(main())
