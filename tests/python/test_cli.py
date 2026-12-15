"""Tests for the hws command line interface."""

import json
import os
import subprocess
import sys

import pytest

hws = pytest.importorskip("HardwareSampling")


def _run(cmd, **kwargs):
    return subprocess.run(cmd, capture_output=True, text=True, timeout=120, **kwargs)


def test_summarize_json(hws_cli, data_file):
    result = _run(hws_cli + ["summarize", data_file("mpi_system.yaml"), "--json"])
    assert result.returncode == 0, result.stderr
    summary = json.loads(result.stdout)
    assert len(summary["devices"]) == 3
    assert summary["total_energy_J"] == pytest.approx(900)


def test_summarize_text(hws_cli, data_file):
    result = _run(hws_cli + ["summarize", data_file("gpu_single.yaml")])
    assert result.returncode == 0, result.stderr
    assert "energy: 600 J" in result.stdout


def test_summarize_missing_file(hws_cli, tmp_path):
    result = _run(hws_cli + ["summarize", str(tmp_path / "does_not_exist.yaml")])
    assert result.returncode == 1
    assert "error" in result.stderr


def test_info_json(hws_cli):
    result = _run(hws_cli + ["info", "--json"])
    assert result.returncode == 0, result.stderr
    info = json.loads(result.stdout)
    assert info["version"] == hws.__version__
    assert set(info["backends"]) == {"cpu", "gpu_nvidia", "gpu_amd", "gpu_intel", "cray_pm_counters"}
    assert isinstance(info["hints"], list)
    assert "probe_error" not in info
    if info["backends"]["cpu"]:
        assert any(d["sampler"] == "CpuHardwareSampler" for d in info["devices"])


def test_available_samplers():
    names = hws.available_samplers()
    assert isinstance(names, list)
    if hws.has_cpu_hardware_sampler():
        assert "CpuHardwareSampler" in names


cpu_only = pytest.mark.skipif(not hws.has_cpu_hardware_sampler(), reason="CPU backend not compiled in")


@cpu_only
def test_run_json_with_events(hws_cli, tmp_path):
    output = tmp_path / "track.yaml"
    child = ("import time\n"
             "print('HWS_EVENT: phase_a', flush=True); time.sleep(0.3)\n"
             "print('hello from child', flush=True)\n"
             "print('HWS_EVENT: phase_b', flush=True); time.sleep(0.3)\n"
             "raise SystemExit(3)\n")
    result = _run(hws_cli + ["run", "--interval", "50", "--json", "--events-from-stdout", "-o", str(output),
                             "--", sys.executable, "-c", child])
    # the exit code of the child is passed through
    assert result.returncode == 3, result.stderr
    # stdout contains only JSON, the child's output went to stderr
    data = json.loads(result.stdout)
    assert "hello from child" in result.stderr
    assert data["exit_code"] == 3
    assert data["events"] == ["phase_a", "phase_b"]
    assert data["wall_time_s"] >= 0.6
    cpu = next(d for d in data["summary"]["devices"] if d["device"] == "cpu_device")
    assert [p["name"] for p in cpu["phases"]][1:3] == ["phase_a", "phase_b"]
    assert cpu["num_samples"] >= 5
    # the written YAML can be summarized again
    assert output.exists()
    again = hws.summarize(str(output))
    assert any(d["device"] == "cpu_device" for d in again["devices"])

    # running again overwrites (and does not append to) the YAML file
    result = _run(hws_cli + ["run", "--interval", "50", "-o", str(output), "--json", "--", sys.executable, "-c", "pass"])
    assert result.returncode == 0, result.stderr
    assert len([d for d in hws.summarize(str(output))["devices"] if d["device"] == "cpu_device"]) == 1


@cpu_only
def test_run_text_mode(hws_cli):
    result = _run(hws_cli + ["run", "--interval", "50", "--", sys.executable, "-c", "print('child output')"])
    assert result.returncode == 0, result.stderr
    assert "child output" in result.stdout
    assert "exited with 0" in result.stderr


def test_run_without_command(hws_cli):
    result = _run(hws_cli + ["run"])
    assert result.returncode == 2


def test_run_unknown_command(hws_cli):
    result = _run(hws_cli + ["run", "--json", "--", "this-command-does-not-exist-hws"])
    assert result.returncode == 127
    assert json.loads(result.stdout)["exit_code"] == 127
