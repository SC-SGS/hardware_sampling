# import all bindings from the compiled hws module
from .HardwareSampling import *
from . import HardwareSampling as _core
# explicitly set the module level attributes
__doc__ = _core.__doc__
__version__ = _core.__version__

# pure Python helpers
from .summary import summarize, format_summary


def available_samplers():
    """Return the names of the hardware sampler classes compiled into this build (e.g., ["CpuHardwareSampler"]).

    Note: a compiled-in sampler can still fail at runtime if no matching device or driver is present;
    use ``hws info`` (or ``HardwareSampling.cli.collect_info()``) to probe the actual devices.
    """
    candidates = {
        "CpuHardwareSampler": _core.has_cpu_hardware_sampler,
        "GpuNvidiaHardwareSampler": _core.has_gpu_nvidia_hardware_sampler,
        "GpuAmdHardwareSampler": _core.has_gpu_amd_hardware_sampler,
        "GpuIntelHardwareSampler": _core.has_gpu_intel_hardware_sampler,
        "CrayPmCountersHardwareSampler": _core.has_cray_pm_counters_hardware_sampler,
    }
    return [name for name, available in candidates.items() if available()]
