########################################################################################################################
# Authors: Marcel Breyer, Alexander Van Craen                                                                          #
# Copyright (C): 2024-today All Rights Reserved                                                                        #
# License: This file is released under the MIT license.                                                                #
#          See the LICENSE.md file in the project root for full license information.                                   #
########################################################################################################################

"""The ``hws`` command line interface.

    hws info [--json]                        which backends were compiled in and which devices are visible
    hws run [options] -- <command> [args]    sample the hardware while <command> runs
    hws summarize <track.yaml> [--json]      condense a YAML file written by hws

Also available as ``python -m HardwareSampling``.
"""

from __future__ import annotations

import argparse
import datetime
import json
import os
import shutil
import signal
import subprocess
import sys
import time
from typing import Any, Dict, List, Optional

import yaml

from .summary import format_summary, summarize

EVENT_PREFIX = "HWS_EVENT:"

_BACKENDS = {
    "cpu": "has_cpu_hardware_sampler",
    "gpu_nvidia": "has_gpu_nvidia_hardware_sampler",
    "gpu_amd": "has_gpu_amd_hardware_sampler",
    "gpu_intel": "has_gpu_intel_hardware_sampler",
    "cray_pm_counters": "has_cray_pm_counters_hardware_sampler",
}


def _core():
    from . import HardwareSampling as core  # the compiled extension module
    return core


def _print_json(data: Any) -> None:
    json.dump(data, sys.stdout, indent=2, default=str)
    sys.stdout.write("\n")
    sys.stdout.flush()


# ------------------------------------------------------------------------------------------------------------------- #
#                                                     hws info                                                        #
# ------------------------------------------------------------------------------------------------------------------- #

def collect_info(probe: bool = True) -> Dict[str, Any]:
    core = _core()
    info: Dict[str, Any] = {
        "version": core.__version__,
        "backends": {name: bool(getattr(core, fn)()) for name, fn in _BACKENDS.items()},
        "mpi_support": bool(core.has_mpi_support()),
        "devices": [],
        "hints": [],
    }

    if probe:
        # a very short sampling run is the most reliable way to learn which devices hws can actually see
        try:
            system = core.SystemHardwareSampler(datetime.timedelta(milliseconds=10))
            system.start()
            time.sleep(0.05)
            system.stop()
            for sampler in system.samplers():
                summary = summarize(sampler)["devices"]
                entry = {"sampler": type(sampler).__name__,
                         "device": summary[0]["device"] if summary else None}
                if summary:
                    categories = sorted({key.split(".")[0] for key in list(summary[0]["metrics"]) + list(summary[0]["fixed"])})
                    entry["categories"] = categories
                    name = summary[0]["fixed"].get("general.name") or summary[0]["fixed"].get("general.product_name")
                    if name is not None:
                        entry["name"] = name["value"]
                info["devices"].append(entry)
        except Exception as error:  # noqa: BLE001 - report any probing failure instead of crashing
            info["probe_error"] = f"{type(error).__name__}: {error}"

    hints: List[str] = info["hints"]
    if info["backends"]["cpu"]:
        if shutil.which("turbostat") is None:
            hints.append("turbostat not found: CPU power/energy, clock, and temperature samples are unavailable "
                         "(install linux-tools / kernel-tools)")
        elif hasattr(os, "geteuid") and os.geteuid() != 0:
            hints.append("not running as root: turbostat-based CPU power/energy, clock, and temperature samples "
                         "need root (or passwordless sudo/capabilities for turbostat)")
    if info["backends"]["gpu_intel"] and os.environ.get("ZES_ENABLE_SYSMAN") != "1":
        hints.append("Intel GPU backend compiled in but ZES_ENABLE_SYSMAN is not set to 1; set "
                     "'export ZES_ENABLE_SYSMAN=1' before starting Python, otherwise Level Zero Sysman may fail")
    if not any(info["backends"][b] for b in ("gpu_nvidia", "gpu_amd", "gpu_intel")):
        hints.append("no GPU backend compiled in; if this machine has GPUs, reinstall with the vendor library "
                     "(NVML/CUDA, ROCm SMI, Level Zero) discoverable at build time: "
                     "pip install --no-cache-dir --force-reinstall hws-sampler")
    return info


def _cmd_info(args: argparse.Namespace) -> int:
    info = collect_info(probe=not args.no_probe)
    if args.json:
        _print_json(info)
        return 0
    print(f"hws {info['version']}")
    print("compiled backends: " + ", ".join(f"{k}={'yes' if v else 'no'}" for k, v in info["backends"].items()))
    print(f"MPI support: {'yes' if info['mpi_support'] else 'no'}")
    if info["devices"]:
        print("devices:")
        for device in info["devices"]:
            name = f" ({device['name']})" if "name" in device else ""
            print(f"  {device['sampler']}: {device['device']}{name} - categories: {', '.join(device.get('categories', []))}")
    elif not args.no_probe:
        print("devices: none found")
    if "probe_error" in info:
        print(f"probing failed: {info['probe_error']}")
    for hint in info["hints"]:
        print(f"hint: {hint}")
    return 0


# ------------------------------------------------------------------------------------------------------------------- #
#                                                      hws run                                                        #
# ------------------------------------------------------------------------------------------------------------------- #

def _cmd_run(args: argparse.Namespace) -> int:
    command = list(args.command)
    if command and command[0] == "--":
        command = command[1:]
    if not command:
        print("hws run: no command given, usage: hws run [options] -- <command> [args...]", file=sys.stderr)
        return 2

    core = _core()
    if args.interval is not None:
        system = core.SystemHardwareSampler(datetime.timedelta(milliseconds=args.interval))
    else:
        system = core.SystemHardwareSampler()

    # with --json, stdout must contain the JSON document only -> forward the child's stdout to stderr
    child_out = sys.stderr if args.json else sys.stdout
    capture = args.events_from_stdout

    system.start()
    started = time.monotonic()
    exit_code: Optional[int] = None
    events: List[str] = []
    process = None
    try:
        try:
            process = subprocess.Popen(command, stdout=subprocess.PIPE if capture else (sys.stderr if args.json else None),
                                       text=capture, bufsize=1 if capture else -1)
        except OSError as error:
            print(f"hws run: can't start '{command[0]}': {error}", file=sys.stderr)
            exit_code = 127
        else:
            if capture:
                assert process.stdout is not None
                for line in process.stdout:
                    stripped = line.strip()
                    if stripped.startswith(EVENT_PREFIX):
                        name = stripped[len(EVENT_PREFIX):].strip() or f"event_{len(events)}"
                        system.add_event(name)
                        events.append(name)
                    child_out.write(line)
                    child_out.flush()
            exit_code = process.wait()
    except KeyboardInterrupt:
        if process is not None and process.poll() is None:
            process.send_signal(signal.SIGINT)
            try:
                exit_code = process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill()
                exit_code = process.wait()
        else:
            exit_code = 130
    finally:
        wall_time = time.monotonic() - started
        system.stop()

    if args.output:
        # dump_yaml appends, hws run always writes a fresh file
        if os.path.exists(args.output):
            os.remove(args.output)
        system.dump_yaml(args.output)

    if exit_code is not None and exit_code < 0:
        exit_code = 128 - exit_code  # killed by a signal, mimic the shell convention
    summary = summarize(system)
    if args.json:
        _print_json({"command": command, "exit_code": exit_code, "wall_time_s": round(wall_time, 4),
                     "events": events, "output": os.path.abspath(args.output) if args.output else None,
                     "summary": summary})
    else:
        sys.stdout.flush()
        print(f"\n# hws: '{' '.join(command)}' exited with {exit_code} after {wall_time:.3f} s", file=sys.stderr)
        sys.stderr.write(format_summary(summary, max_metrics=args.max_metrics))
        if args.output:
            print(f"# hws: samples written to {args.output}", file=sys.stderr)
    return int(exit_code if exit_code is not None else 1)


# ------------------------------------------------------------------------------------------------------------------- #
#                                                   hws summarize                                                     #
# ------------------------------------------------------------------------------------------------------------------- #

def _cmd_summarize(args: argparse.Namespace) -> int:
    source = sys.stdin.read() if args.file == "-" else args.file
    summary = summarize(source)
    if args.json:
        _print_json(summary)
    else:
        sys.stdout.write(format_summary(summary, max_metrics=args.max_metrics))
    return 0


# ------------------------------------------------------------------------------------------------------------------- #
#                                                       main                                                          #
# ------------------------------------------------------------------------------------------------------------------- #

def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(prog="hws", description="hws - hardware sampling for CPUs and GPUs "
                                     "(clock frequencies, memory, temperatures, power, and energy)")
    sub = parser.add_subparsers(dest="subcommand", metavar="{info,run,summarize}")
    sub.required = True

    info = sub.add_parser("info", help="show compiled backends, visible devices, and setup hints")
    info.add_argument("--json", action="store_true", help="print machine-readable JSON")
    info.add_argument("--no-probe", action="store_true", help="don't start a short sampling run to detect devices")
    info.set_defaults(func=_cmd_info)

    run = sub.add_parser("run", help="sample all devices while running a command",
                         description="Sample all devices while running a command. The exit code of the command is "
                                     f"returned. With --events-from-stdout, every output line '{EVENT_PREFIX} <name>' "
                                     "of the command marks the begin of a new phase.")
    run.add_argument("--interval", type=int, metavar="MS", help="sampling interval in milliseconds (default: 100)")
    run.add_argument("-o", "--output", metavar="FILE", help="write all samples to this YAML file (overwritten)")
    run.add_argument("--json", action="store_true",
                     help="print only a JSON summary on stdout (the command's stdout goes to stderr)")
    run.add_argument("--events-from-stdout", action="store_true",
                     help=f"turn '{EVENT_PREFIX} <name>' lines in the command's stdout into hws events")
    run.add_argument("--max-metrics", type=int, metavar="N", help="show at most N metrics per device in the text summary")
    run.add_argument("command", nargs=argparse.REMAINDER, help="the command to run (after '--')")
    run.set_defaults(func=_cmd_run)

    summ = sub.add_parser("summarize", help="summarize a YAML file written by hws")
    summ.add_argument("file", help="the YAML file ('-' reads from stdin)")
    summ.add_argument("--json", action="store_true", help="print machine-readable JSON")
    summ.add_argument("--max-metrics", type=int, metavar="N", help="show at most N metrics per device")
    summ.set_defaults(func=_cmd_summarize)
    return parser


def main(argv: Optional[List[str]] = None) -> int:
    args = build_parser().parse_args(argv)
    try:
        return args.func(args)
    except BrokenPipeError:
        # e.g. "hws summarize track.yaml --json | head", don't print a traceback or error
        try:
            sys.stdout = open(os.devnull, "w")
        except OSError:
            pass
        return 0
    except (OSError, RuntimeError, ValueError, yaml.YAMLError) as error:
        print(f"hws {args.subcommand}: error: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
