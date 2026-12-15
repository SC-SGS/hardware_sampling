"""Regression tests for the Python bindings (need the CPU backend, no root or GPU)."""

import gc
import time

import pytest

hws = pytest.importorskip("HardwareSampling")

cpu_only = pytest.mark.skipif(not hws.has_cpu_hardware_sampler(), reason="CPU backend not compiled in")


@cpu_only
def test_samplers_are_owned_by_the_system_sampler():
    # samplers()/sampler(i) must return references: deleting them in Python must not destroy the C++ samplers
    system = hws.SystemHardwareSampler()
    samplers = system.samplers()
    first = system.sampler(0)
    del samplers, first
    gc.collect()
    system.start()
    time.sleep(0.05)
    system.stop()
    assert system.has_stopped()
    # the returned sampler keeps its parent alive
    sampler = hws.SystemHardwareSampler().sampler(0)
    gc.collect()
    assert not sampler.has_started()


@cpu_only
def test_context_managers():
    with hws.SystemHardwareSampler() as system:
        assert system.is_sampling()
        system.add_event("work")
        time.sleep(0.05)
    assert system.has_stopped()
    assert any(d["device"] == "cpu_device" for d in hws.summarize(system)["devices"])

    with hws.CpuHardwareSampler() as cpu:
        assert cpu.is_sampling()
    assert cpu.has_stopped()


@cpu_only
def test_context_manager_stops_on_exception():
    system = hws.SystemHardwareSampler()
    with pytest.raises(ZeroDivisionError):
        with system:
            1 / 0
    assert system.has_stopped()


def test_reprs():
    event = hws.Event(__import__("datetime").timedelta(0), "x")
    assert repr(event).startswith("<HardwareSampling.Event")
    if hws.has_cpu_hardware_sampler():
        assert "samplers>" in repr(hws.SystemHardwareSampler())
