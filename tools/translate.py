"""Run the translator and apply the selected project's optional hook before splitting."""

import argparse
from collections.abc import Mapping
import json
from pathlib import Path
import runpy
import subprocess
import sys

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent))

from split_generated_unit import split
from fmac import specialize
from native_registry import Report, Unit, binding_report
from awtool.cartridge import validate_id


def load_hook(path, names):
    if not path:
        return None, {}
    sys.path.insert(0, str(path.parent))
    hook = runpy.run_path(str(path))
    legacy = hook.get("apply")
    units = hook.get("sdk_units", {})
    if (("apply" in hook and not callable(legacy)) or
            (legacy is None and "sdk_units" not in hook)):
        raise ValueError("translation hook must define apply(source) or sdk_units")
    if not isinstance(units, Mapping):
        raise ValueError("sdk_units must map generated unit names to native_registry.Unit")
    for name, unit in units.items():
        if name not in names or not isinstance(unit, Unit):
            raise ValueError(f"invalid SDK translation unit {name!r}")
    return legacy, units


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--translator", required=True, type=Path)
    parser.add_argument("--config", required=True, type=Path)
    parser.add_argument("--id", required=True)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--parts", type=int, default=1)
    parser.add_argument("--reloc", action="append", default=[])
    parser.add_argument("--hook", type=Path)
    parser.add_argument("--replay-hooks", action="store_true")
    parser.add_argument("--sq-loop", action="store_true")
    parser.add_argument("--ram-groups", action="store_true")
    parser.add_argument("--candidates", type=Path)
    parser.add_argument("--hle-defs", type=Path)
    parser.add_argument("--hle-namespace")
    args = parser.parse_args()
    validate_id(args.id)
    for unit in args.reloc:
        validate_id(unit)
    names = {args.id, *args.reloc}
    if len(names) != 1 + len(args.reloc):
        raise ValueError("duplicate translation unit name")
    command = [args.translator, "game", "--config", args.config, "--out-dir", args.out]
    if args.replay_hooks:
        command.append("--replay-hooks")
    if args.candidates:
        command.extend(["--candidates", args.candidates])
    if args.hle_defs:
        command.extend(["--hle-defs", args.hle_defs, "--hle-namespace", args.hle_namespace])
    args.out.mkdir(parents=True, exist_ok=True)
    report_path = args.out / "sdk-bindings.json"
    report_path.unlink(missing_ok=True)
    subprocess.run(command, check=True)
    legacy, units = load_hook(args.hook, names)
    reports = {}

    def bind(name, source):
        if legacy and name == args.id:
            source = legacy(source)
        if name in units:
            source, reports[name] = units[name].apply(source)
        else:
            reports[name] = Report(())
        return source

    # Operate on final units, after native hooks and FMAC variants. The original
    # guest blocks remain available for slow accesses and interrupt resumption.
    passes = []
    if args.sq_loop:
        import sq_loop
        passes.append(("SQ loops", sq_loop.transform))
    if args.ram_groups:
        import ram_group
        passes.append(("RAM groups", ram_group.transform))

    def optimize(source):
        for label, apply in passes:
            source, count = apply(source)
            if count:
                print(f"  {label}: {count} sites")
        return source

    split(args.out / f"{args.id}.cpp", args.out / f"{args.id}_part", args.parts,
          lambda source: bind(args.id, source), optimize)
    # Relocated units bypass the main unit splitter. Keep their overlay
    # signatures and resume tables intact while applying the same selection.
    for unit in args.reloc:
        path = args.out / f"{unit}.cpp"
        source = path.read_text(encoding="utf-8")
        result = optimize(specialize(bind(unit, source)))
        if result != source:
            path.write_bytes(result.encode("utf-8"))

    report = binding_report(reports, legacy_hook=legacy is not None)
    report_path.write_bytes((json.dumps(report, indent=2, sort_keys=True) + "\n").encode("utf-8"))
    if units:
        for name, result in reports.items():
            for group in result.decisions:
                if group.result not in {"bound", "disabled"}:
                    print(f"  SDK {name}/{group.name}: {group.result} mismatch, "
                          f"kept {group.sites} sites on AOT ({group.detail})")
        print("  SDK sites: {sites} registered, {bound} bound, {mismatch} mismatched, "
              "{disabled} disabled".format(**report["totals"]))


if __name__ == "__main__":
    main()
