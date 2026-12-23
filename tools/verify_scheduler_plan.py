"""Portable runner for the source-wiring checks defined in the PS1 manifest.

Does not alter PowerShell's script-signing policy. Native behavior is tested by
SchedulerRegression.exe; these checks only detect missing integration points.
"""
from pathlib import Path
import re
import sys

root = Path(__file__).resolve().parents[1]
manifest = (root / "tools/verify_scheduler_plan.ps1").read_text(encoding="utf-8-sig")
checks = re.findall(
    r"Path = '([^']+)'\s+Pattern = '([^']+)'\s+Message = '([^']+)'", manifest
)
if not checks:
    sys.exit("No source checks found")
errors = []
for filename, pattern, message in checks:
    path = root / filename
    if not path.is_file() or not re.search(pattern, path.read_text(encoding="utf-8-sig"), re.IGNORECASE):
        errors.append(f"{filename}: {message}")
if errors:
    sys.exit("\n".join(errors))
print(f"Scheduler plan verification passed ({len(checks)} source integration checks).")
