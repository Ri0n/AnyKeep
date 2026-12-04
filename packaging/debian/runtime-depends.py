#!/usr/bin/env python3
"""Generate Debian runtime requirements from dependencies.lock.json.

Each provider's minimum_version is independent from its selected stable tag
and the newer compatible tags permitted for nightly builds.
"""

import argparse
import json
from pathlib import Path
import re
import subprocess


DEFAULT_LOCK = Path(__file__).resolve().parents[2] / "dependencies.lock.json"
VERSION_PATTERN = re.compile(r"v?(\d+)\.(\d+)(?:\.(\d+))?\Z")
RUNTIME_PACKAGES = {
    "qca": ("libqca3-qt6-3", "libqca3-qt6-plugins"),
    "iris": ("libiris-qt6-1",),
}


def version_tuple(value: str) -> tuple[int, int, int]:
    if not isinstance(value, str):
        raise ValueError(f"Expected a semantic version string, got {value!r}")
    match = VERSION_PATTERN.fullmatch(value)
    if not match:
        raise ValueError(f"Invalid semantic version: {value!r}")
    return int(match.group(1)), int(match.group(2)), int(match.group(3) or 0)


def locked_minimums(lock_path: Path = DEFAULT_LOCK) -> dict[str, str]:
    lock = json.loads(lock_path.read_text(encoding="utf-8"))
    result = {}
    for name in RUNTIME_PACKAGES:
        dependency = lock[name]
        minimum = dependency["minimum_version"]
        pinned = dependency["tag"]
        # Debian accepts both 1.2 and 1.2.0 but considers 1.2 < 1.2.0.
        # Preserve the upstream Iris package version's actual precision.
        # Runtime floors never include an upstream tag's leading "v".
        if not isinstance(minimum, str) or not re.fullmatch(r"\d+\.\d+(?:\.\d+)?", minimum):
            raise ValueError(f"{name}: invalid minimum_version {minimum!r}")
        floor_version = version_tuple(minimum)
        pinned_version = version_tuple(pinned)
        if pinned_version < floor_version:
            raise ValueError(
                f"{name}: stable tag {pinned} is older than minimum_version {minimum}"
            )
        result[name] = minimum
    return result


def runtime_depends(lock_path: Path = DEFAULT_LOCK) -> str:
    minima = locked_minimums(lock_path)
    dependencies = [
        f"{package} (>= {minima[name]})"
        for name, packages in RUNTIME_PACKAGES.items()
        for package in packages
    ]
    # Cyrus loads SCRAM/PLAIN mechanisms at runtime through the system plugin directory.
    dependencies.append("libsasl2-modules")
    return ", ".join(dependencies)


def verify_runtime_depends(depends: str, lock_path: Path = DEFAULT_LOCK) -> None:
    minima = locked_minimums(lock_path)
    # Only unconditional dependencies qualify; an alternative or a similarly
    # named package cannot guarantee the required provider.
    clauses = [clause.strip() for clause in depends.split(",")]
    for name, packages in RUNTIME_PACKAGES.items():
        minimum = minima[name]
        for package in packages:
            pattern = re.compile(re.escape(package) + r"\s*\(\s*>=\s*([^\s()]+)\s*\)")
            for clause in clauses:
                match = pattern.fullmatch(clause)
                if match and subprocess.run(
                    ["dpkg", "--compare-versions", match.group(1), "ge", minimum],
                    check=False,
                ).returncode == 0:
                    break
            else:
                raise ValueError(f"Missing lock-derived dependency: {package} >= {minimum}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--lock", type=Path, default=DEFAULT_LOCK)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--depends", action="store_true",
                       help="Emit comma-separated Debian runtime dependencies")
    group.add_argument("--minimum", choices=RUNTIME_PACKAGES,
                       help="Emit the requested minimum version")
    group.add_argument("--check", metavar="DEPENDS",
                       help="Validate actual Debian dependency minima")
    args = parser.parse_args()
    if args.check is not None:
        try:
            verify_runtime_depends(args.check, args.lock)
        except ValueError as error:
            parser.exit(1, f"Error: {error}\n")
    else:
        print(runtime_depends(args.lock) if args.depends
              else locked_minimums(args.lock)[args.minimum])


if __name__ == "__main__":
    main()
