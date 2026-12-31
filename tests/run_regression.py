#!/usr/bin/env python3
"""Run the pinned redistributable ROM selection, without user ROMs or saves."""
import argparse
import collections
import concurrent.futures
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import zipfile

from fixtures.generate_ppu_revision_fixtures import fixtures as generated_ppu_fixtures

MODELS = ("DMG-0", "DMG-A", "DMG-B", "DMG-C",
          "CGB-0", "CGB-A", "CGB-B", "CGB-C", "CGB-D", "CGB-E", "SGB2", "MGB", "SGB1")
WRAM = re.compile(rb"(?m)^GOODBOY_WRAM ([0-9a-f]{1024})\r?$")
RESULT = re.compile(rb"(?m)^GOODBOY_RESULT (\w+) (\d+) (\d+) (\d+)\r?$")


def verify_generated_ppu(archive, manifest):
    # The checked-in ROMs are the pinned inputs, not freshly generated
    # oracles. Rebuild them in memory so edits to the generator, archive
    # or model selections cannot silently diverge.
    generated = list(generated_ppu_fixtures())
    names = {name for name, *_ in generated}
    pinned = {name for name in manifest if name.startswith("goodboy/ppu/")}
    if not names or len(names) != len(generated) or names != pinned:
        raise ValueError("generated GoodBoy PPU fixture inventory differs from manifest")
    for name, data, family, early, late in generated:
        if archive.read(name) != data:
            raise ValueError(f"{name}: pinned ROM differs from generator")
        if family not in ("cgbDE", "GScgb0ABC"):
            raise ValueError(f"{name}: unknown generated PPU hardware family")
        supported = {8, 9} if family == "cgbDE" else set(range(len(MODELS))) - {8, 9}
        spec = manifest[name]
        expected = {str(m): "pass" if m in supported else "fail" for m in range(len(MODELS))}
        byte = late if family == "cgbDE" else early
        if spec["models"] != expected or spec.get("embedded_oracle") != {
                "offset": 0, "expected_bytes": f"{byte:02x}", "models": list(range(len(MODELS)))}:
            raise ValueError(f"{name}: generated PPU model or byte oracle differs from manifest")


def load_cases(fixture_dir):
    manifest = json.loads((fixture_dir / "manifest.json").read_text(encoding="utf-8"))
    suites = {name.split("/")[0] for name in manifest}
    licenses = {f"{suite}/LICENSE.txt" for suite in suites}
    cases = []
    with zipfile.ZipFile(fixture_dir / "roms.zip") as archive:
        members = archive.namelist()
        if len(set(members)) != len(members) or set(members) != set(manifest) | licenses:
            raise ValueError("fixture archive and manifest differ")
        verify_generated_ppu(archive, manifest)
        for suite in suites:
            if archive.read(f"{suite}/LICENSE.txt") != (fixture_dir / f"{suite}-LICENSE.txt").read_bytes():
                raise ValueError(f"{suite}: license differs from the included notice")
        for name, spec in sorted(manifest.items()):
            data = archive.read(name)
            if hashlib.sha256(data).hexdigest() != spec["sha256"]:
                raise ValueError(f"{name}: ROM checksum mismatch")
            if spec["protocol"] not in ("register", "register-serial", "micro") or not spec["models"]:
                raise ValueError(f"{name}: invalid test specification")
            if set(spec["models"]) != {str(i) for i in range(len(MODELS))}:
                raise ValueError(f"{name}: incomplete hardware matrix")
            if set(spec.get("reference_results", {})) != set(spec["models"]):
                raise ValueError(f"{name}: missing full reference results")
            for model, expected in spec["models"].items():
                failure_bytes = spec.get("known_failure_bytes", {}).get(model)
                model = int(model)
                if not 0 <= model < len(MODELS) or expected not in ("pass", "fail", "unknown"):
                    raise ValueError(f"{name}: invalid model or verdict")
                if failure_bytes is not None and (expected != "fail" or spec["protocol"] != "micro" or
                                           not isinstance(failure_bytes, list) or len(failure_bytes) != 2):
                    raise ValueError(f"{name}: expected failure must identify actual/oracle bytes")
                reference = spec["reference_results"][str(model)]
                readback = spec.get("wram_size")
                if name.startswith("samesuite/") and "/apu/" in name and readback != 512:
                    raise ValueError(f"{name}: required primary APU readback missing")
                if readback is not None:
                    if readback != 512 or not re.fullmatch(r"[a-f0-9]{1024}", reference.get("wram","")):
                        raise ValueError(f"{name}: missing primary WRAM capture for model {model}")
                oracle = spec.get("embedded_oracle")
                if oracle:
                    oracle_models = oracle.get("models", [])
                    if (not oracle_models or len(set(oracle_models)) != len(oracle_models) or
                            any(type(m) is not int or not 0 <= m < len(MODELS) for m in oracle_models)):
                        raise ValueError(f"{name}: invalid embedded oracle model list")
                if name.startswith("samesuite/") and "/apu/" in name and (not oracle or not set(range(4,10)).issubset(oracle["models"])):
                    raise ValueError(f"{name}: missing original model-array oracles")
                if oracle and model not in oracle["models"]:
                    oracle = None
                if oracle and (readback != 512 or not oracle["expected_bytes"] or not 0 <= oracle["offset"] <= 512-len(oracle["expected_bytes"])//2 or
                               bytes.fromhex(oracle["expected_bytes"]) not in data):
                    raise ValueError(f"{name}: invalid embedded result-array oracle")
                cases.append((name, data, model, expected, spec["dots"], spec["protocol"], failure_bytes, reference, readback, oracle))
    if not cases:
        raise ValueError("no test cases")
    return cases


def run_case(exe, case):
    name, data, model, expected, dots, protocol, failure_bytes, reference, readback, oracle = case
    result = {"rom": name, "model": MODELS[model], "expected": expected,
              "result": "error", "reference": reference}
    # Even battery-backed mapper tests get a private ROM/SRAM location.
    with tempfile.TemporaryDirectory(prefix="goodboy-regression-") as directory:
        path = Path(directory) / "probe.gb"
        path.write_bytes(data)
        env = dict(os.environ, SDL_AUDIO_DRIVER="dummy")
        try:
            command = [str(exe), str(path), str(model), str(dots), protocol]
            if readback:
                command.append("wram")
            proc = subprocess.run(
                command,
                cwd=directory, env=env, capture_output=True, timeout=60, check=False)
            matches = list(RESULT.finditer(proc.stdout))
            if len(matches) == 1:
                verdict, elapsed, actual, oracle_byte = matches[0].groups()
                result.update(result=verdict.decode(), dots=int(elapsed),
                              actual=int(actual), oracle=int(oracle_byte))
                if result["result"] == "serial_terminal":
                    # The headless runner reached the legacy terminal
                    # instruction sequence, not a timeout. Require the
                    # complete explicitly transmitted failure tuple.
                    preceding = proc.stdout[:matches[0].start()]
                    result["result"] = ("fail" if protocol == "register-serial" and
                        re.search(rb"(?:^|\n)BBBBBB\r?\n\Z", preceding) else "error")
            if readback:
                dumps = WRAM.findall(proc.stdout)
                if len(dumps) != 1:
                    result["result"] = "error"
                else:
                    result["wram"] = dumps[0].decode()
                    result["readback_match"] = result["wram"] == reference.get("wram")
                    if oracle and result["result"] in ("pass","fail"):
                        start = 2*oracle["offset"]
                        end = start+len(oracle["expected_bytes"])
                        result["embedded_match"] = result["wram"][start:end] == oracle["expected_bytes"]
                        if result["embedded_match"] != (result["result"]=="pass"):
                            result["result"] = "error"
            # A crash, timeout, invalid ROM or shutdown failure cannot
            # masquerade as an expected guest failure.
            if expected == "fail" and result["result"] == "fail" and failure_bytes is not None:
                if [result["actual"], result["oracle"]] != failure_bytes:
                    result["result"] = "changed-failure"
            if (result["result"] in ("pass", "fail") and proc.returncode != 0) or (
                    result["result"] in ("timeout", "crash", "stalled") and proc.returncode != 1):
                result["result"] = "error"
            if proc.returncode != 0 or result["result"] != expected:
                result["log"] = (proc.stdout + proc.stderr).decode(errors="replace")[-2000:]
        except subprocess.TimeoutExpired:
            result["result"] = "host-timeout"
        except OSError as exc:
            result["log"] = str(exc)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runner", type=Path)
    parser.add_argument("--fixtures", type=Path, default=Path(__file__).parent / "fixtures")
    parser.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 1))
    parser.add_argument("--output", type=Path, default=Path("regression-results.json"))
    args = parser.parse_args()
    exe = args.runner.resolve(strict=True)
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    cases = load_cases(args.fixtures)
    print(f"Running {len(cases)} ROM/model cases", flush=True)
    results = []
    totals = collections.defaultdict(collections.Counter)
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        for index, result in enumerate(pool.map(lambda case: run_case(exe, case), cases), 1):
            results.append(result)
            expected, actual = result["expected"], result["result"]
            status = ("UNSCORED" if expected == "unknown" and actual in ("pass", "fail", "timeout", "crash", "stalled") else
                      "NEGATIVE INCOMPLETE" if expected == "fail" and actual in ("timeout", "crash", "stalled") else
                      "PASS" if actual == expected == "pass" else
                      "KNOWN FAIL" if actual == expected == "fail" else
                      "XPASS" if expected == "fail" and actual == "pass" else
                      "UNEXPECTED")
            # Baseline observations never override a documented model verdict.
            if status in ("UNSCORED", "NEGATIVE INCOMPLETE"):
                ref = result["reference"]
                if actual != ref["verdict"] or (status == "UNSCORED" and
                        (result.get("actual"), result.get("oracle")) != (ref["actual"], ref["oracle"])):
                    status = "UNEXPECTED"
            if result.get("readback_match") is False and status != "XPASS":
                status = "UNEXPECTED"
            result["status"] = status
            totals[result["rom"].split("/")[0]][status] += 1
            if status not in ("PASS", "UNSCORED", "KNOWN FAIL"):
                print(f"{status}: {result['rom']} [{result['model']}] "
                      f"expected {expected}, observed {actual}", flush=True)
            if index % 200 == 0:
                print(f"{index}/{len(cases)}", flush=True)

    args.output.write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")
    print("\nSuite           Pass  Known fail  Unexpected  XPASS  Unscored  Negative incomplete")
    for suite, counts in sorted(totals.items()):
        print(f"{suite:15} {counts['PASS']:4} {counts['KNOWN FAIL']:11} "
              f"{counts['UNEXPECTED']:11} {counts['XPASS']:6} {counts['UNSCORED']:9} {counts['NEGATIVE INCOMPLETE']:19}")
    unexpected = sum(c["UNEXPECTED"] + c["XPASS"] for c in totals.values())
    print(f"{len(cases)} cases, {unexpected} unexpected results. Report: {args.output}")
    return int(bool(unexpected))


if __name__ == "__main__":
    sys.exit(main())
