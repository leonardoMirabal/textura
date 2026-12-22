# SPDX-License-Identifier: GPL-3.0-only
"""runner-retry's decision (tools/runner_retry.py) on the job shapes GitHub's runs have had: a macOS job never acquired
(GitHub gives up after 15 minutes and cancels it, no step run; the jobs that need it skipped), in plugin.yml and in
plugin-attach.yml (plugin.yml called: its jobs named "plugin / ..."); the run then cancelled by hand; a real failure
(a step ran); a sibling cancelled mid-way. Its attempt cap (.github/workflows/runner-retry.yml) covers every workflow
it watches. Run from the top of the tree: python3 -I tests/runner_retry_check.py"""
import os
import re
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
from runner_retry import decide  # noqa: E402

FAILS = []


def check(ok, what):
    print(("ok    " if ok else "FAIL  ") + what)
    if not ok:
        FAILS.append(what)


def job(name, conclusion, steps=0):
    return {"name": name, "conclusion": conclusion, "steps": [{"name": "s"}] * steps}


SKIP = ["macos", "windows", "linux ${{ matrix.arch }}", "linux-validate"]
# plugin 51070815840 attempt 1: manual (macOS) never acquired, cancelled at 15:00, the rest skipped
plugin_a1 = [job("manual", "cancelled")] + [job(n, "skipped") for n in SKIP]
# attempt 2: manual ran, macos never acquired, the others passed
plugin_a2 = [job("manual", "success", 8), job("macos", "cancelled"), job("windows", "success", 19),
             job("linux x86_64", "success", 14), job("linux aarch64", "success", 14), job("linux-validate", "success", 9)]
# plugin-attach 51081840060 attempts 1 .. 5: plugin.yml's manual never acquired
attach_a1 = [job("plugin / manual", "cancelled")] + [job("plugin / " + n, "skipped") for n in SKIP] + [job("attach", "skipped")]
r, why = decide(plugin_a1, "failure", "plugin")
check(r, "plugin: manual never acquired, the rest skipped: rerun (%s)" % why)
r, why = decide(plugin_a2, "failure", "plugin")
check(r, "plugin: macos never acquired, the others passed: rerun (%s)" % why)
r, why = decide(attach_a1, "failure", "plugin-attach")
check(r, "plugin-attach: plugin / manual never acquired: rerun (%s)" % why)
r, why = decide(attach_a1, "cancelled", "plugin-attach")
check(not r, "a run cancelled by hand (50898084313 attempt 2): no rerun (%s)" % why)
r, why = decide([job("manual", "success", 8), job("macos", "failure", 12)] + [job(n, "success", 9) for n in SKIP[1:]], "failure", "plugin")
check(not r, "a step ran and failed: no rerun (%s)" % why)
r, why = decide([job("manual", "success", 8), job("macos", "cancelled", 5), job("windows", "failure", 7)], "failure", "plugin")
check(not r, "a real failure and a sibling cancelled mid-way: no rerun (%s)" % why)

yml = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".github", "workflows", "runner-retry.yml")).read()
wf = re.search(r"workflows:\s*\[([^\]]*)\]", yml)
cap = re.search(r"run_attempt\s*<\s*(\d+)", yml)
watched = [w.strip() for w in wf.group(1).split(",")] if wf else []
check(set(watched) >= {"ci", "plugin", "release", "plugin-attach"}, "runner-retry watches ci, plugin, release, plugin-attach (%s)" % watched)
check(cap is not None and int(cap.group(1)) >= 6, "runner-retry's attempt cap at least 6 (%s)" % (cap.group(1) if cap else "-"))
sys.exit(1 if FAILS else 0)
