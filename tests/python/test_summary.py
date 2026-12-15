"""Tests for HardwareSampling.summarize using hand-written YAML fixtures (no hardware needed)."""

import pytest

hws = pytest.importorskip("HardwareSampling")


def _device(summary, index=0):
    return summary["devices"][index]


def test_energy_from_cumulative_counter(data_file):
    summary = hws.summarize(data_file("gpu_single.yaml"))
    device = _device(summary)
    assert device["device"] == "gpu_nvidia_device_0"
    assert device["duration_s"] == pytest.approx(4.0)
    assert device["num_samples"] == 5
    assert device["sampling_interval_ms"] == 1000
    assert device["energy"]["method"] == "energy_counter"
    assert device["energy"]["total_J"] == pytest.approx(600)
    assert device["energy"]["mean_power_W"] == pytest.approx(150)
    assert summary["total_energy_J"] == pytest.approx(600)


def test_metric_statistics_and_fixed_values(data_file):
    device = _device(hws.summarize(data_file("gpu_single.yaml")))
    power = device["metrics"]["power.power_usage"]
    assert power == {"unit": "W", "mean": 130, "min": 50, "max": 250, "first": 50, "last": 50}
    assert device["metrics"]["clock.clock_frequency"]["max"] == 1500
    assert device["metrics"]["temperature.temperature"]["unit"] == "°C"
    assert device["fixed"]["general.name"] == {"unit": "string", "value": "Test GPU"}


def test_event_phases(data_file):
    phases = _device(hws.summarize(data_file("gpu_single.yaml")))["phases"]
    assert [p["name"] for p in phases] == ["sampling_started", "init", "compute"]
    init = phases[1]
    assert init["until"] == "compute"
    assert init["duration_s"] == pytest.approx(2.0)
    assert init["energy_J"] == pytest.approx(500)
    assert init["mean_power_W"] == pytest.approx(250)
    assert phases[0]["energy_J"] == pytest.approx(50)


def test_energy_from_power_integration(data_file):
    summary = hws.summarize(data_file("cpu_power_only.yaml"))
    energy = _device(summary)["energy"]
    assert energy["method"] == "power_integration"
    assert energy["total_J"] == pytest.approx(40)
    assert energy["mean_power_W"] == pytest.approx(20)
    assert _device(summary)["fixed"]["general.num_threads"]["value"] == 8


def test_mpi_layout(data_file):
    summary = hws.summarize(data_file("mpi_system.yaml"))
    devices = summary["devices"]
    assert [(d["rank"], d["sampler"], d["device"]) for d in devices] == \
        [(0, 0, "cpu_device"), (0, 1, "gpu_amd_device_0"), (1, 0, "cpu_device")]
    assert [d["energy"]["total_J"] for d in devices] == pytest.approx([200, 600, 100])
    assert summary["total_energy_J"] == pytest.approx(900)


def test_cray_pm_counters_layout(data_file):
    summary = hws.summarize(data_file("cray_pm_counters.yaml"))
    device = _device(summary)
    assert device["energy"]["source"] == "power.energy"
    assert device["energy"]["total_J"] == pytest.approx(1500)
    assert device["energy_counters_J"] == {"accel0_energy": 500, "energy": 1500}
    assert device["phases"][1]["name"] == "solve"
    assert device["phases"][1]["energy_J"] == pytest.approx(1000)
    assert "device_correlation_hints.note" not in device["metrics"]
    # the node energy contains the other devices, it must not be added to the per-device total
    assert "total_energy_J" not in summary
    assert summary["node_energy_J"] == pytest.approx(1500)


def test_yaml_string_and_text_output(data_file):
    with open(data_file("gpu_single.yaml"), encoding="utf-8") as file:
        text = file.read()
    summary = hws.summarize(text)
    assert _device(summary)["energy"]["total_J"] == pytest.approx(600)
    rendered = hws.format_summary(summary)
    assert "gpu_nvidia_device_0" in rendered
    assert "energy: 600 J" in rendered
    assert "init -> compute: 2 s" in rendered


def test_invalid_source():
    with pytest.raises(TypeError):
        hws.summarize(42)
