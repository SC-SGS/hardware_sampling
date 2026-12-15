########################################################################################################################
# Authors: Marcel Breyer, Alexander Van Craen                                                                          #
# Copyright (C): 2024-today All Rights Reserved                                                                        #
# License: This file is released under the MIT license.                                                                #
#          See the LICENSE.md file in the project root for full license information.                                   #
########################################################################################################################

"""Condense hws YAML output into a compact, machine-readable summary.

A full hws track file contains every sample of every metric. For quick answers (e.g., "how much energy did my
program use?") and for AI agents with a limited context window, :func:`summarize` reduces it to per device
statistics (mean/min/max per sampled metric), the consumed energy, and per event phase durations, mean power, and
energy.

Supported inputs are a (System)HardwareSampler object after ``stop()``, the path to a YAML file written by
``dump_yaml``/``dump_yaml_global``, or a YAML string. The plain, MPI (``rank`` + ``sampler_N``), and Cray
pm_counters layouts are all understood.
"""

from __future__ import annotations

import math
import os
from typing import Any, Dict, Iterable, List, Optional, Tuple

import yaml

__all__ = ["summarize", "load_documents", "format_summary"]

# top-level keys of a sampler YAML document that are no sample categories
_METADATA_KEYS = {"device_identification", "version", "start_time", "events", "sampling_interval", "time_points",
                  "rank", "device_correlation_hints"}

# conversion factors to Joule for cumulative energy counters
_ENERGY_UNITS = {"J": 1.0, "mJ": 1e-3, "uJ": 1e-6, "µJ": 1e-6, "kJ": 1e3, "Wh": 3600.0}
# conversion factors to Watt for power readings
_POWER_UNITS = {"W": 1.0, "mW": 1e-3, "uW": 1e-6, "µW": 1e-6, "kW": 1e3}


# ------------------------------------------------------------------------------------------------------------------- #
#                                                    loading                                                          #
# ------------------------------------------------------------------------------------------------------------------- #

def _looks_like_yaml_text(source: str) -> bool:
    return "\n" in source or source.lstrip().startswith(("---", "device_identification", "rank"))


def _documents_from_text(text: str) -> List[Dict[str, Any]]:
    return [doc for doc in yaml.safe_load_all(text) if isinstance(doc, dict)]


def load_documents(source: Any) -> List[Dict[str, Any]]:
    """Return one dict per hardware sampler found in ``source``.

    Each returned dict is a single-sampler YAML document; for MPI output, the ``rank`` (and ``sampler`` index) is
    added to it.
    """
    # a SystemHardwareSampler: its as_yaml_string() concatenates the samplers without document separators,
    # therefore query every sampler on its own
    if hasattr(source, "samplers") and callable(source.samplers):
        docs: List[Dict[str, Any]] = []
        for sampler in source.samplers():
            docs.extend(_documents_from_text(sampler.as_yaml_string()))
        return _flatten(docs)
    # a single hardware sampler
    if hasattr(source, "as_yaml_string") and callable(source.as_yaml_string):
        return _flatten(_documents_from_text(source.as_yaml_string()))
    # already parsed YAML
    if isinstance(source, dict):
        return _flatten([source])
    if isinstance(source, list) and all(isinstance(d, dict) for d in source):
        return _flatten(source)
    # file path or YAML text
    if isinstance(source, (str, os.PathLike)):
        if isinstance(source, str) and _looks_like_yaml_text(source):
            return _flatten(_documents_from_text(source))
        with open(source, "r", encoding="utf-8") as file:
            return _flatten(_documents_from_text(file.read()))
    raise TypeError(f"can't summarize an object of type {type(source).__name__}; expected a hardware sampler, "
                    f"a YAML file path, or a YAML string")


def _flatten(docs: Iterable[Dict[str, Any]]) -> List[Dict[str, Any]]:
    """Expand MPI documents (``rank`` + ``sampler_N``) into one document per sampler."""
    result: List[Dict[str, Any]] = []
    for doc in docs:
        sampler_keys = sorted((k for k in doc if isinstance(k, str) and k.startswith("sampler_")
                               and isinstance(doc[k], dict)), key=lambda k: int(k[len("sampler_"):] or 0))
        if sampler_keys:
            for key in sampler_keys:
                sub = dict(doc[key])
                if "rank" in doc:
                    sub["rank"] = doc["rank"]
                sub["sampler"] = int(key[len("sampler_"):])
                result.append(sub)
        elif "device_identification" in doc or "time_points" in doc:
            result.append(doc)
    return result


# ------------------------------------------------------------------------------------------------------------------- #
#                                                 numeric helpers                                                     #
# ------------------------------------------------------------------------------------------------------------------- #

def _to_float(value: Any) -> Optional[float]:
    if isinstance(value, bool):
        return float(value)
    if isinstance(value, (int, float)):
        return None if math.isnan(value) or math.isinf(value) else float(value)
    if isinstance(value, str):
        try:
            number = float(value)
        except ValueError:
            return None
        return None if math.isnan(number) or math.isinf(number) else number
    return None


def _series(times: List[float], values: List[Any]) -> Tuple[List[float], List[float]]:
    """Pair time points with numeric values, dropping missing or non-numeric samples."""
    ts: List[float] = []
    vs: List[float] = []
    for t, v in zip(times, values):
        number = _to_float(v)
        if number is not None and t is not None:
            ts.append(float(t))
            vs.append(number)
    return ts, vs


def _round(value: Optional[float], digits: int = 4) -> Optional[float]:
    if value is None:
        return None
    if value == 0 or not math.isfinite(value):
        return value
    # round to "digits" significant digits to keep the output short
    return round(value, max(0, digits - int(math.floor(math.log10(abs(value)))) - 1))


def _interpolate(ts: List[float], vs: List[float], t: float) -> Optional[float]:
    if not ts:
        return None
    if t <= ts[0]:
        return vs[0]
    if t >= ts[-1]:
        return vs[-1]
    lo, hi = 0, len(ts) - 1
    while hi - lo > 1:
        mid = (lo + hi) // 2
        if ts[mid] <= t:
            lo = mid
        else:
            hi = mid
    if ts[hi] == ts[lo]:
        return vs[lo]
    return vs[lo] + (vs[hi] - vs[lo]) * (t - ts[lo]) / (ts[hi] - ts[lo])


def _integrate(ts: List[float], vs: List[float], start: float, end: float) -> Optional[float]:
    """Trapezoidal integral of the piecewise linear series between start and end (clamped to the sampled range)."""
    if len(ts) < 2:
        return None
    start, end = max(start, ts[0]), min(end, ts[-1])
    if end <= start:
        return 0.0
    points = [start] + [t for t in ts if start < t < end] + [end]
    values = [_interpolate(ts, vs, t) for t in points]
    return sum((points[i + 1] - points[i]) * (values[i] + values[i + 1]) / 2.0 for i in range(len(points) - 1))


# ------------------------------------------------------------------------------------------------------------------- #
#                                                  summarizing                                                        #
# ------------------------------------------------------------------------------------------------------------------- #

def _metric_entries(doc: Dict[str, Any]) -> Iterable[Tuple[str, str, Dict[str, Any]]]:
    for category, entries in doc.items():
        if category in _METADATA_KEYS or category == "sampler" or not isinstance(entries, dict):
            continue
        for name, entry in entries.items():
            if isinstance(entry, dict) and "values" in entry:
                yield category, name, entry


def _pick(doc: Dict[str, Any], candidates: Iterable[Tuple[str, str]], units: Dict[str, float]):
    """Return (key, factor, entry) of the first sampled candidate entry with a known unit."""
    for category, name in candidates:
        entry = doc.get(category, {}).get(name) if isinstance(doc.get(category), dict) else None
        if isinstance(entry, dict) and isinstance(entry.get("values"), list) and entry.get("unit") in units:
            return f"{category}.{name}", units[entry["unit"]], entry
    return None


def _summarize_document(doc: Dict[str, Any]) -> Dict[str, Any]:
    times = [t for t in (doc.get("time_points") or {}).get("values") or []]
    events = doc.get("events") or {}
    event_times = list((events.get("time_points") or {}).get("values") or [])
    event_names = [str(n) for n in (events.get("names") or [])]
    interval = (doc.get("sampling_interval") or {}).get("values")

    result: Dict[str, Any] = {"device": doc.get("device_identification")}
    if "rank" in doc:
        result["rank"] = doc["rank"]
    if "sampler" in doc:
        result["sampler"] = doc["sampler"]
    result["sampling_interval_ms"] = interval
    result["num_samples"] = len(times)
    if event_times:
        result["duration_s"] = _round(float(event_times[-1]) - float(event_times[0]))
    elif times:
        result["duration_s"] = _round(float(times[-1]) - float(times[0]))

    metrics: Dict[str, Any] = {}
    fixed: Dict[str, Any] = {}
    for category, name, entry in _metric_entries(doc):
        key = f"{category}.{name}"
        values = entry["values"]
        unit = entry.get("unit")
        if isinstance(values, list):
            # samples with their own timestamps (e.g., Cray pm_counters) are not necessarily aligned with time_points
            _, numbers = _series(times if len(times) >= len(values) else list(range(len(values))), values)
            if not numbers:
                continue
            metrics[key] = {"unit": unit, "mean": _round(sum(numbers) / len(numbers)), "min": _round(min(numbers)),
                            "max": _round(max(numbers)), "first": _round(numbers[0]), "last": _round(numbers[-1])}
        else:
            fixed[key] = {"unit": unit, "value": values}
    result["metrics"] = metrics
    result["fixed"] = fixed

    # energy: prefer the difference of a cumulative energy counter, fall back to integrating the power draw
    energy_counter = _pick(doc, [("power", "power_total_energy_consumption"), ("power", "energy")], _ENERGY_UNITS)
    power_reading = _pick(doc, [("power", "power_usage"), ("power", "power")], _POWER_UNITS)
    energy_series = power_series = None
    if energy_counter is not None:
        ts, vs = _series(times, energy_counter[2]["values"])
        if len(ts) >= 2:
            energy_series = (ts, [v * energy_counter[1] for v in vs])
    if power_reading is not None:
        ts, vs = _series(times, power_reading[2]["values"])
        if len(ts) >= 2:
            power_series = (ts, [v * power_reading[1] for v in vs])

    energy: Dict[str, Any] = {}
    if energy_series is not None:
        ts, vs = energy_series
        energy = {"total_J": _round(vs[-1] - vs[0]), "method": "energy_counter", "source": energy_counter[0]}
        if ts[-1] > ts[0]:
            energy["mean_power_W"] = _round((vs[-1] - vs[0]) / (ts[-1] - ts[0]))
    elif power_series is not None:
        ts, vs = power_series
        total = _integrate(ts, vs, ts[0], ts[-1])
        energy = {"total_J": _round(total), "method": "power_integration", "source": power_reading[0]}
        if ts[-1] > ts[0]:
            energy["mean_power_W"] = _round(total / (ts[-1] - ts[0]))
    if energy:
        energy["covered_s"] = _round((energy_series or power_series)[0][-1] - (energy_series or power_series)[0][0])
        result["energy"] = energy

    # every pm_counters energy counter (node, cpu, memory, accelerators) on its own
    counters = {}
    for category, name, entry in _metric_entries(doc):
        if category == "power" and entry.get("unit") in _ENERGY_UNITS and isinstance(entry["values"], list) \
                and name != "power_total_energy_consumption":
            numbers = [n for n in (_to_float(v) for v in entry["values"]) if n is not None]
            if len(numbers) >= 2:
                counters[name] = _round((numbers[-1] - numbers[0]) * _ENERGY_UNITS[entry["unit"]])
    if counters:
        result["energy_counters_J"] = counters

    # phases between consecutive events
    phases = []
    for i in range(len(event_times) - 1):
        start, end = float(event_times[i]), float(event_times[i + 1])
        phase: Dict[str, Any] = {"name": event_names[i] if i < len(event_names) else f"phase_{i}",
                                 "until": event_names[i + 1] if i + 1 < len(event_names) else None,
                                 "start_s": _round(start), "duration_s": _round(end - start)}
        num_samples = sum(1 for t in times if start <= float(t) <= end)
        phase["num_samples"] = num_samples
        phase_energy = None
        if energy_series is not None:
            ts, vs = energy_series
            if ts[0] <= end and ts[-1] >= start:
                phase_energy = _interpolate(ts, vs, end) - _interpolate(ts, vs, start)
        elif power_series is not None:
            phase_energy = _integrate(power_series[0], power_series[1], start, end)
        if phase_energy is not None:
            phase["energy_J"] = _round(phase_energy)
            if end > start:
                phase["mean_power_W"] = _round(phase_energy / (end - start))
        if num_samples < 2:
            phase["warning"] = "fewer than 2 samples in this phase; values are interpolated, decrease the sampling interval or lengthen the phase"
        phases.append(phase)
    if phases:
        result["phases"] = phases
    return result


def summarize(source: Any) -> Dict[str, Any]:
    """Summarize hws samples.

    :param source: a (System)HardwareSampler after ``stop()``, a path to a hws YAML file, a YAML string, or
                   already parsed YAML documents
    :return: ``{"devices": [...], "total_energy_J": ...}``, one entry per hardware sampler containing
             ``device``, ``duration_s``, ``metrics`` (mean/min/max/first/last plus unit per sampled metric),
             ``fixed`` (constant values like the device name), ``energy`` (``total_J``, ``mean_power_W``, ``method``),
             and ``phases`` (one per pair of consecutive events with ``duration_s``, ``mean_power_W``, ``energy_J``)
    """
    devices = [_summarize_document(doc) for doc in load_documents(source)]
    summary: Dict[str, Any] = {"devices": devices}
    measured = [d for d in devices if d.get("energy", {}).get("total_J") is not None]
    # Cray pm_counters measure the whole node (which includes the CPUs and GPUs of the other samplers),
    # therefore report it separately instead of adding it to the per-device sum
    node = [d for d in measured if d["energy"]["source"] == "power.energy"]
    per_device = [d for d in measured if d["energy"]["source"] != "power.energy"]
    if per_device:
        summary["total_energy_J"] = _round(sum(d["energy"]["total_J"] for d in per_device))
    if node:
        summary["node_energy_J"] = _round(sum(d["energy"]["total_J"] for d in node))
    return summary


# ------------------------------------------------------------------------------------------------------------------- #
#                                                 human-readable                                                      #
# ------------------------------------------------------------------------------------------------------------------- #

def _fmt(value: Any, unit: Optional[str] = None) -> str:
    text = f"{value:g}" if isinstance(value, float) else str(value)
    return f"{text} {unit}" if unit and unit not in ("string", "bool") else text


def format_summary(summary: Dict[str, Any], max_metrics: Optional[int] = None) -> str:
    """Render the result of :func:`summarize` as human-readable text."""
    lines: List[str] = []
    for device in summary.get("devices", []):
        title = device.get("device") or "unknown device"
        if "rank" in device:
            title = f"rank {device['rank']}: {title}"
        lines.append(f"== {title} ==")
        lines.append(f"  duration: {_fmt(device.get('duration_s'), 's')}, samples: {device.get('num_samples')}, "
                     f"interval: {_fmt(device.get('sampling_interval_ms'), 'ms')}")
        if "energy" in device:
            e = device["energy"]
            mean = f", mean power: {_fmt(e['mean_power_W'], 'W')}" if "mean_power_W" in e else ""
            lines.append(f"  energy: {_fmt(e['total_J'], 'J')}{mean} ({e['method']} of {e['source']})")
        for name, value in device.get("energy_counters_J", {}).items():
            lines.append(f"    {name}: {_fmt(value, 'J')}")
        metrics = list(device.get("metrics", {}).items())
        if max_metrics is not None:
            metrics = metrics[:max_metrics]
        if metrics:
            lines.append("  metrics (mean / min / max):")
            for key, m in metrics:
                lines.append(f"    {key}: {_fmt(m['mean'])} / {_fmt(m['min'])} / {_fmt(m['max'])} {m.get('unit') or ''}".rstrip())
        if device.get("phases"):
            lines.append("  phases:")
            for p in device["phases"]:
                extra = ""
                if "energy_J" in p:
                    extra = f", {_fmt(p['energy_J'], 'J')}"
                if "mean_power_W" in p:
                    extra += f", {_fmt(p['mean_power_W'], 'W')}"
                warn = " (!)" if "warning" in p else ""
                lines.append(f"    {p['name']} -> {p['until']}: {_fmt(p['duration_s'], 's')}{extra}{warn}")
        lines.append("")
    if "total_energy_J" in summary:
        lines.append(f"total energy (sum over devices): {_fmt(summary['total_energy_J'], 'J')}")
    if "node_energy_J" in summary:
        lines.append(f"node energy (Cray pm_counters): {_fmt(summary['node_energy_J'], 'J')}")
    return "\n".join(lines).rstrip() + "\n"
