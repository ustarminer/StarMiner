"""Check the tracked factory profiles without printing any credentials."""

import csv
from pathlib import Path
import re


root = Path(__file__).resolve().parents[1]
profiles = sorted((root / "configs").glob("config*.csv*"))
for profile in profiles:
    with profile.open(newline="") as stream:
        rows = list(csv.DictReader(stream))
    for key in ("stratumuser", "fbstratumuser", "fbstratumurl"):
        if [row["value"] for row in rows if row["key"] == key] != [""]:
            raise SystemExit(f"{profile.name} must contain one empty {key}")
    if any(re.fullmatch(r"pool_\d+", row["key"]) for row in rows):
        raise SystemExit(f"{profile.name} contains a preconfigured pool slot")

for board in ("601", "601a"):
    with (root / f"configs/config-{board}.csv").open(newline="") as stream:
        fields = {row["key"]: row["value"] for row in csv.DictReader(stream)}
    if fields["boardversion"] != board:
        raise SystemExit(f"Wrong board ID for {board}")

print(f"Verified {len(profiles)} profiles with no factory payout users or fallback hosts")
