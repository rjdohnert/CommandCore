#!/usr/bin/env python3
import argparse
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path


CATEGORIES = {
    "quoting",
    "empty_args",
    "at_args",
    "ifs",
    "globbing",
    "variables_export",
    "subshells",
    "pipelines",
    "here_docs",
    "functions",
    "loop_control",
    "status",
}

ROOT = Path(__file__).resolve().parent
REPOSITORY = ROOT.parents[1]
WORK_ROOT = REPOSITORY / "tests" / "portable" / ".differential-work"


class SuiteError(Exception):
    pass


def load_cases():
    manifest = ROOT / "cases.json"
    try:
        data = json.loads(manifest.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise SuiteError(f"cannot load {manifest}: {exc}") from exc
    if data.get("schema") != 1 or not isinstance(data.get("cases"), list):
        raise SuiteError("manifest has an unknown schema")

    cases = data["cases"]
    ids = set()
    for case in cases:
        missing = {"id", "category", "script", "commandcore", "status", "stdout", "stderr"} - case.keys()
        if missing:
            raise SuiteError(f"case {case.get('id', '<unknown>')} is missing {sorted(missing)}")
        if case["id"] in ids:
            raise SuiteError(f"duplicate case id: {case['id']}")
        ids.add(case["id"])
        if case["category"] not in CATEGORIES:
            raise SuiteError(f"{case['id']}: unknown category {case['category']!r}")
        support = case["commandcore"]
        if not isinstance(support, dict) or support.get("support") not in {"supported", "unsupported"}:
            raise SuiteError(f"{case['id']}: commandcore support must be supported or unsupported")
        if support["support"] == "unsupported" and not support.get("reason"):
            raise SuiteError(f"{case['id']}: unsupported CommandCore case needs a reason")
        script = ROOT / "cases" / case["script"]
        if not script.is_file():
            raise SuiteError(f"{case['id']}: script does not exist: {script}")
        if not isinstance(case["status"], int) or not isinstance(case["stdout"], str) or not isinstance(case["stderr"], str):
            raise SuiteError(f"{case['id']}: invalid expected result types")
        files = case.get("files", [])
        if not isinstance(files, list) or not all(isinstance(item, str) and item for item in files):
            raise SuiteError(f"{case['id']}: files must be a list of non-empty paths")
    categories = {case["category"] for case in cases}
    missing_categories = CATEGORIES - categories
    if missing_categories:
        raise SuiteError(f"manifest is missing required categories: {sorted(missing_categories)}")
    return cases


def normalized(value):
    return value.replace("\r\n", "\n").replace("\r", "\n")


def execute(command, script, case, work):
    case_work = work / case["id"]
    case_work.mkdir(parents=True)
    for relative in case.get("files", []):
        target = case_work / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        target.touch()
    normalized_script = case_work / f"{case['id']}.sh"
    normalized_script.write_bytes(
        (ROOT / "cases" / script).read_bytes().replace(b"\r\n", b"\n").replace(b"\r", b"\n")
    )
    try:
        result = subprocess.run(
            [str(command), str(normalized_script)],
            cwd=case_work,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            encoding="utf-8",
            errors="replace",
            timeout=20,
            check=False,
            env=os.environ.copy(),
        )
    except (OSError, subprocess.TimeoutExpired) as exc:
        raise SuiteError(f"{case['id']}: could not execute {command}: {exc}") from exc
    return {
        "status": result.returncode,
        "stdout": normalized(result.stdout),
        "stderr": normalized(result.stderr),
    }


def expected(case):
    return {"status": case["status"], "stdout": case["stdout"], "stderr": case["stderr"]}


def mismatch_lines(actual, wanted):
    lines = []
    for field in ("status", "stdout", "stderr"):
        if actual[field] != wanted[field]:
            lines.append(
                f"  {field}: expected {wanted[field]!r}, got {actual[field]!r}"
            )
    return lines


def run(mode, reference, candidate, direct, include_unsupported=False):
    cases = load_cases()
    if WORK_ROOT.exists():
        raise SuiteError(
            f"refusing to reuse existing suite work directory {WORK_ROOT}; remove it after investigating"
        )
    WORK_ROOT.mkdir(parents=True)
    failures = 0
    skipped = 0
    passed = 0
    try:
        for case in cases:
            support = case["commandcore"]
            if (
                mode in {"commandcore", "differential"}
                and support["support"] == "unsupported"
                and not include_unsupported
            ):
                skipped += 1
                print(f"SKIP {case['id']}: unsupported by CommandCore: {support['reason']}")
                continue

            if direct:
                wanted = execute(reference, case["script"], case, WORK_ROOT / "reference")
            else:
                wanted = expected(case)

            runner = candidate if mode in {"commandcore", "differential"} else reference
            actual = execute(runner, case["script"], case, WORK_ROOT / "actual")
            differences = mismatch_lines(actual, wanted)
            if differences:
                failures += 1
                print(f"FAIL {case['id']} ({case['category']})", file=sys.stderr)
                print("\n".join(differences), file=sys.stderr)
            else:
                passed += 1
                print(f"PASS {case['id']} ({case['category']})")
    finally:
        shutil.rmtree(WORK_ROOT)

    print(f"{mode}: {passed} passed, {skipped} unsupported, {failures} failed")
    if failures:
        raise SuiteError(f"{failures} differential case(s) failed")


def main():
    parser = argparse.ArgumentParser(description="Run CommandCore's differential POSIX cases")
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--reference", metavar="SH", help="verify checked-in results with a POSIX /bin/sh")
    group.add_argument("--commandcore", metavar="EXE", help="compare a Windows CommandCore binary to checked-in results")
    group.add_argument("--differential", metavar="EXE", help="compare a candidate directly to /bin/sh")
    parser.add_argument(
        "--include-unsupported",
        action="store_true",
        help="execute cases marked unsupported so their current failures are visible",
    )
    args = parser.parse_args()

    try:
        if args.commandcore:
            run(
                "commandcore",
                Path("/bin/sh"),
                Path(args.commandcore).resolve(),
                False,
                args.include_unsupported,
            )
        elif args.differential:
            run(
                "differential",
                Path("/bin/sh"),
                Path(args.differential).resolve(),
                True,
                args.include_unsupported,
            )
        elif args.reference:
            run(
                "reference",
                Path(args.reference).resolve(),
                None,
                False,
                args.include_unsupported,
            )
        else:
            parser.error("one of --reference, --commandcore, or --differential is required")
    except SuiteError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
