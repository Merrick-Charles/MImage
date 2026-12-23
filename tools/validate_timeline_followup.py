"""Focused native/console checks; never starts Photos or the WinUI app."""
from pathlib import Path
import hashlib
import json
import os
import shutil
import subprocess
import time

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "_verify_build/timeline-validation-20261024"
def find_msbuild():
    env = os.environ.get("MSBUILD")
    if env and Path(env).exists():
        return env
    found = shutil.which("msbuild")
    if found:
        return found
    vswhere = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
    if vswhere.exists():
        out = subprocess.check_output(
            [str(vswhere), "-latest", "-requires", "Microsoft.Component.MSBuild", "-find", r"MSBuild\**\Bin\MSBuild.exe"],
            text=True, encoding="utf-8", errors="replace"
        ).splitlines()
        if out and Path(out[0].strip()).exists():
            return out[0].strip()
    return "msbuild"


MSBUILD = find_msbuild()
OUT.mkdir(parents=True, exist_ok=True)
steps = []
FIXTURES = OUT / f"fixtures-{time.time_ns()}"
FIXTURES.mkdir()


def run(name, command, mode="off", timeout=180):
    env = os.environ.copy()
    env["MIMAGE_DECODE_ISOLATION"] = mode
    env["PYTHONIOENCODING"] = "utf-8"
    started = time.monotonic()
    result = subprocess.run([str(c) for c in command], cwd=ROOT, env=env,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
    log = OUT / f"{name}.log"
    log.write_bytes(result.stdout)
    step = dict(name=name, command=[str(c) for c in command], exit_code=result.returncode,
                elapsed_seconds=round(time.monotonic()-started, 3), mode=mode, log=str(log))
    steps.append(step)
    (OUT / "steps.json").write_text(json.dumps(steps, indent=2), encoding="utf-8")
    print(f"{name}: exit={result.returncode} ({step['elapsed_seconds']}s)", flush=True)
    if result.returncode:
        print(result.stdout.decode("utf-8", errors="replace")[-5000:], flush=True)
        raise SystemExit(result.returncode)


for project, configuration in [("TimelineNavigationRegression", "Debug"),
                                ("TimelineNavigationRegression", "Release"),
                                ("DatePolicyRegression", "Debug"),
                                ("PhotoSearchRegression", "Debug"),
                                ("SchedulerRegression", "Debug"),
                                ("GalleryGeometryRegression", "Debug")]:
    run(f"build-{project}-{configuration}", [MSBUILD, f"tools/{project}.vcxproj",
        f"/p:Configuration={configuration}", "/p:Platform=x64", "/m", "/v:minimal"])

for configuration in ["Debug", "Release"]:
    run(f"timeline-{configuration}", [ROOT / f"_verify_build/timeline-navigation/{configuration}/TimelineNavigationRegression.exe"])
run("date-sparse-2013", [ROOT / "_verify_build/date-policy-tests/DatePolicyRegression.exe"])
run("search", [ROOT / "_verify_build/photo-search-tests/PhotoSearchRegression.exe"])
run("scheduler", [ROOT / "_verify_build/scheduler-tests/SchedulerRegression.exe", FIXTURES / "scheduler.db"])
run("scheduler-integration", ["python", "tools/verify_scheduler_plan.py"])
run("gallery-geometry", [ROOT / "_verify_build/gallery-geometry/Debug/GalleryGeometryRegression.exe"])
image = Path(r"F:\IMAGE\DCIM\Camera\2013-06-12[10 31 37].JPG")
if image.exists():
    image_hash = hashlib.sha256(image.read_bytes()).hexdigest()
    for mode in ["off", "all"]:
        run(f"real-2013-image-{mode}", [ROOT / "_verify_build/loading-tests/LoadingRegression.exe",
            FIXTURES / f"loading-{mode}", image, "--image"], mode)
    assert image_hash == hashlib.sha256(image.read_bytes()).hexdigest()
    integrity = {"path":str(image), "sha256":image_hash, "unchanged":True, "available":True}
else:
    for mode in ["off", "all"]:
        run(f"loading-synthetic-{mode}", [ROOT / "_verify_build/loading-tests/LoadingRegression.exe",
            FIXTURES / f"loading-{mode}"], mode)
    integrity = {"path":str(image), "available":False,
        "reason":"F: source drive unavailable; real-image recheck not performed this run"}
(OUT / "image-integrity.json").write_text(json.dumps(integrity, indent=2), encoding="utf-8")
print(f"PASS {len(steps)} focused checks; no target UI launched", flush=True)
