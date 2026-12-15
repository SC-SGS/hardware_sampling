# hws - Hardware Sampling for CPUs and GPUs

[![License: MIT](https://img.shields.io/github/license/SC-SGS/hardware_sampling)](LICENSE)
[![Documentation](https://img.shields.io/badge/docs-Doxygen-blue)](https://sc-sgs.github.io/hardware_sampling/)

The Hardware Sampling (hws) library can be used to track hardware performance like clock frequency, memory usage,
temperatures, or power draw.
It currently supports CPUs as well as GPUs from NVIDIA, AMD, and Intel, and, on Cray/HPE systems, whole-node
power/energy via the `/sys/cray/pm_counters` sysfs interface.

[Documentation](https://sc-sgs.github.io/hardware_sampling/) ·
[Quickstart](#quickstart) ·
[Getting Started](#getting-started) ·
[Available samples](#available-samples) ·
[Command line](#command-line-interface) ·
[Visualizer](#visualizing-the-results)

## Features

- C++17 library with Python bindings
- Samples clock frequencies, power draw, energy, memory usage, and temperatures of CPUs and NVIDIA (NVML), AMD (ROCm SMI),
  and Intel (Level Zero) GPUs, as well as Cray/HPE `pm_counters`
- Events (`add_event`) to mark program phases in the recorded data
- Optional MPI support: sample every rank or each node's devices exactly once
- `hws` command line tool: sample any program without code changes (`hws run -- ./app`) and get a compact (JSON) summary
  with the consumed energy and per-phase power
- YAML output, which can be turned into interactive HTML reports with [hws_visualizer](https://github.com/SC-SGS/hws_visualizer)

## Quickstart

```bash
pip install hws-sampler
```

```python
import HardwareSampling as hws

sampler = hws.CpuHardwareSampler()  # or, e.g., hws.GpuNvidiaHardwareSampler()
sampler.start()
# ... your workload ...
sampler.stop()
sampler.dump_yaml("track.yaml")
```

The `pip` installation builds the package from source and only supports the hardware whose vendor libraries were found
during the installation, see [Installing via pip](#installing-via-pip).
A more complete example including a plot can be found [below](#example-python-usage).

Or, without changing any code, from the command line:

```bash
hws info                                  # compiled backends, visible devices, setup hints
hws run -o track.yaml -- ./my_benchmark   # sample all devices while the command runs, print a summary
```

## Getting Started

### Dependencies

General dependencies:

- a C++17 capable compiler
- [{fmt} > 11.0.2](https://github.com/fmtlib/fmt) for string formatting (automatically build during the CMake
  configuration if it couldn't be found using the respective `find_package` call)
- [Pybind11 > v2.13.1](https://github.com/pybind/pybind11) if Python bindings are enabled (automatically build during
  the CMake configuration if it couldn't be found using the respective `find_package` call)

Dependencies based on the hardware to sample:

- if a CPU should be targeted: at least one of [`turbostat`](https://www.linux.org/docs/man8/turbostat.html) (may
  require root privileges), [`lscpu`](https://man7.org/linux/man-pages/man1/lscpu.1.html), or [
  `free`](https://man7.org/linux/man-pages/man1/free.1.html) and the [
  `subprocess.h`](https://github.com/sheredom/subprocess.h) library (automatically build during the CMake configuration
  if it couldn't be found using the respective `find_package` call)
- if an NVIDIA GPU should be targeted: NVIDIA's Management Library [`NVML`](https://docs.nvidia.com/deploy/nvml-api/)
- if an AMD GPU should be targeted: AMD's ROCm SMI library [
  `rocm_smi_lib`](https://rocm.docs.amd.com/projects/rocm_smi_lib/en/latest/doxygen/html/modules.html)
- if an Intel GPU should be targeted: Intel's [
  `Level Zero library`](https://oneapi-src.github.io/level-zero-spec/level-zero/latest/index.html)
- if whole-node power/energy should be sampled via Cray/HPE's `pm_counters`: no additional library - only a Linux
  system exposing `/sys/cray/pm_counters` (checked at runtime, so the build host and target host may differ, e.g.
  when cross-compiling on a login node for execution on a compute node)

### Building hws

To download the hardware sampling use:

```bash
git clone git@github.com:SC-SGS/hardware_sampling.git
cd hardware_sampling
```

Building the library can be done using the normal CMake approach:

```bash
mkdir build && cd build
cmake -DCMAKE_BUILD_TYPE=Release [optional_options] ..
cmake --build . -j
```

#### Optional CMake Options

The `[optional_options]` can be one or multiple of:

<details>
<summary>Show all options</summary>

- `HWS_ENABLE_CPU_SAMPLING=ON|OFF|AUTO` (default: `AUTO`):
  - `ON`: check whether CPU information can be sampled and fail if this is not the case
  - `AUTO`: check whether CPU information can be sampled but **do not** fail if this is not the case
  - `OFF`: do not check whether CPU information can be sampled

- `HWS_ENABLE_GPU_NVIDIA_SAMPLING=ON|OFF|AUTO` (default: `AUTO`):
  - `ON`: check whether NVIDIA GPU information can be sampled and fail if this is not the case
  - `AUTO`: check whether NVIDIA GPU information can be sampled but **do not** fail if this is not the case
  - `OFF`: do not check whether NVIDIA GPU information can be sampled

- `HWS_ENABLE_GPU_AMD_SAMPLING=ON|OFF|AUTO` (default: `AUTO`):
  - `ON`: check whether AMD GPU information can be sampled and fail if this is not the case
  - `AUTO`: check whether AMD GPU information can be sampled but **do not** fail if this is not the case
  - `OFF`: do not check whether AMD GPU information can be sampled

- `HWS_AMD_GPU_ENERGY_SOURCE=AUTO|COUNTER|INTEGRATED` (default: `AUTO`): the source of the AMD GPU
  `power_total_energy_consumption` (ROCm SMI's energy counter can't be queried in parallel by multiple AMD GPU samplers)
  - `AUTO`: integrate the energy from `power_usage` if more than one AMD GPU sampler exists, otherwise use ROCm SMI's
    energy counter; if MPI support is enabled, always integrate the energy from `power_usage` (multiple MPI ranks on the
    same node may each own AMD GPU samplers)
  - `COUNTER`: always use ROCm SMI's energy counter, even if multiple AMD GPU samplers query it in parallel
  - `INTEGRATED`: always integrate the energy from `power_usage`

- `HWS_ENABLE_GPU_INTEL_SAMPLING=ON|OFF|AUTO` (default: `AUTO`):
  - `ON`: check whether Intel GPU information can be sampled and fail if this is not the case
  - `AUTO`: check whether Intel GPU information can be sampled but **do not** fail if this is not the case
  - `OFF`: do not check whether Intel GPU information can be sampled

- `HWS_ENABLE_CRAY_PM_COUNTERS_SAMPLING=ON|OFF|AUTO` (default: `AUTO`):
  - `ON`: enable sampling of node power/energy via Cray/HPE's `/sys/cray/pm_counters` and fail if the build system
    is not Linux
  - `AUTO`: enable sampling via `/sys/cray/pm_counters` on Linux, but **do not** fail if this is not the case
  - `OFF`: do not enable sampling via `/sys/cray/pm_counters`

  **Note:** whether `/sys/cray/pm_counters` actually exists is only checked at runtime, so the backend is compiled in
  on every Linux system (e.g. when building on a login node for execution on a compute node).

- `HWS_ENABLE_ERROR_CHECKS=ON|OFF` (default: `OFF`): enable sanity checks during hardware sampling, may be problematic
  with smaller sample intervals
- `HWS_SAMPLING_INTERVAL=100ms` (default: `100ms`): set the sampling interval in milliseconds

- `HWS_TURBOSTAT_INTERVAL=1` (default: `0.001`, kept for backwards compatibility): set the interval in
  seconds (`"sec.subsec"`) that `turbostat` itself measures over for a single CPU power/frequency sample
  (passed directly to `turbostat`'s own `-i` flag).
  **Important:** very short values have been observed to produce
  physically implausible readings (multi-kW package power, multi-GHz core clocks) on heavily loaded,
  many-core machines, especially with older `turbostat` builds.
  **Note:** if this value is larger than `HWS_SAMPLING_INTERVAL`, the `turbostat` backend dominates and
  the achieved CPU sampling cadence will be closer to `HWS_TURBOSTAT_INTERVAL` than to
  `HWS_SAMPLING_INTERVAL` -- a warning is printed at runtime (once per `cpu_hardware_sampler` instance)
  if this is the case.

- `HWS_ENABLE_PYTHON_BINDINGS=ON|OFF` (default: `ON`): enable Python bindings

- `HWS_ENABLE_MPI_SUPPORT=ON|OFF|AUTO` (default: `AUTO`):
  - `ON`: check whether MPI is available and fail if this is not the case
  - `AUTO`: check whether MPI is available but **do not** fail if this is not the case
  - `OFF`: do not check whether MPI is available

</details>

### Installing via CMake

The library supports the `install` target:

```bash
cmake --install . --prefix "/home/myuser/installdir"
```

Afterward, the necessary exports should be performed:

```bash
export CMAKE_PREFIX_PATH=${CMAKE_INSTALL_PREFIX}/share/hws/cmake:${CMAKE_PREFIX_PATH}
export LD_LIBRARY_PATH=${CMAKE_INSTALL_PREFIX}/lib:${CMAKE_INSTALL_PREFIX}/lib64:${LD_LIBRARY_PATH}
export CPLUS_INCLUDE_PATH=${CMAKE_INSTALL_PREFIX}/include:${CPLUS_INCLUDE_PATH}
export PYTHONPATH=${CMAKE_INSTALL_PREFIX}/lib:${CMAKE_INSTALL_PREFIX}/lib64:${PYTHONPATH}
```

**Note:** when using Intel GPUs, the `CMAKE_MODULE_PATH` should be updated to point to our `cmake` directory containing the
`Findlevel_zero.cmake` file and `export ZES_ENABLE_SYSMAN=1` should be set.

### Installing via pip

The library is also available via pip:

```bash
pip install hws-sampler
```

This pip install behaves **as if** no additional CMake options were provided.
This means that only the hardware is supported for which the respective vendor libraries was available at the point of the `pip install hws-sampler` invocation.
The same applies to MPI: if MPI is found during the installation, the Python bindings are built with MPI support.
Therefore, `mpi4py>=4` is always installed as a dependency (and used for building the bindings), even if no MPI is available.
When installing with `--no-build-isolation`, `mpi4py>=4` must already be installed in the used Python environment if MPI is found,
otherwise, disable MPI support via `pip install . -C cmake.define.HWS_ENABLE_MPI_SUPPORT=OFF`.
If the `fmt` library is not installed, it is downloaded from GitHub during the installation, i.e., an internet connection is required
(e.g., run `pip install` on a login node instead of a compute node).

#### GPU support with pip

The vendor libraries are detected at build time, so they must be visible to CMake during `pip install`.
Run `pip install -v` and check the CMake output for lines like `Cannot find NVML`, `Cannot find ROCm SMI`, or `Cannot find Level Zero`.

- **NVIDIA:** the CUDA toolkit (NVML) must be available during the installation, e.g., by loading the corresponding module
  or by adding the toolkit to `CMAKE_PREFIX_PATH`. Since the CUDA runtime is linked dynamically, it must also be found at
  runtime, otherwise `import HardwareSampling` fails with an error like `libcudart.so.<version>: cannot open shared object file`.
- **AMD:** if ROCm SMI and HIP are not installed in a default location, point CMake to your ROCm installation, e.g.:
  ```bash
  CMAKE_PREFIX_PATH=<path-to-rocm> pip install hws-sampler
  ```
- **Intel:** if Level Zero is not installed in a default location, set `LEVEL_ZERO_ROOT` to its installation directory, e.g.:
  ```bash
  LEVEL_ZERO_ROOT=<path-to-level-zero> pip install hws-sampler
  ```
  Additionally, `export ZES_ENABLE_SYSMAN=1` must be set when sampling.

pip caches built wheels.
If the cache is shared between machines with different hardware (e.g., via a shared home directory),
an already built wheel may be reused and silently lack GPU support.
In that case, install with `pip install --no-cache-dir hws-sampler` (add `--force-reinstall` to rebuild an installed package).

## Available samples

The sampling type `fixed` denotes samples that are gathered once per hardware samples like maximum clock frequencies or
temperatures or the total available memory.
The sampling type `sampled` denotes samples that are gathered during the whole hardware sampling process like the
current clock frequencies, temperatures, or memory consumption.

### General samples

<details>
<summary>Show table</summary>

| sample              | sample type |    CPUs     | NVIDIA GPUs | AMD GPUs  |  Intel GPUs   |
|:--------------------|:-----------:|:-----------:|:-----------:|:---------:|:-------------:|
| architecture        |    fixed    |     str     |     str     |    str    |       -       |
| byte_order          |    fixed    |     str     |  str (fix)  | str (fix) |   str (fix)   |
| num_cores           |    fixed    |     int     |     int     |     -     |       -       |
| num_threads         |    fixed    |     int     |      -      |     -     |       -       |
| threads_per_core    |    fixed    |     int     |      -      |     -     |       -       |
| cores_per_socket    |    fixed    |     int     |      -      |     -     |       -       |
| num_sockets         |    fixed    |     int     |      -      |     -     |       -       |
| numa_nodes          |    fixed    |     int     |      -      |     -     |       -       |
| vendor_id           |    fixed    |     str     |  str (fix)  |    str    | str (PCIe ID) |
| name                |    fixed    |     str     |     str     |    str    |      str      |
| flags               |    fixed    | list of str |      -      |     -     |  list of str  |
| persistence_mode    |    fixed    |      -      |    bool     |     -     |       -       |
| standby_mode        |    fixed    |      -      |      -      |     -     |      str      |
| num_threads_per_eu  |    fixed    |      -      |      -      |     -     |      int      |
| eu_simd_width       |    fixed    |      -      |      -      |     -     |      int      |
| compute_utilization |   sampled   |      %      |      %      |     %     |       -       |
| memory_utilization  |   sampled   |      -      |      %      |     %     |       -       |
| ipc                 |   sampled   |    float    |      -      |     -     |       -       |
| irq                 |   sampled   |     int     |      -      |     -     |       -       |
| smi                 |   sampled   |     int     |      -      |     -     |       -       |
| poll                |   sampled   |     int     |      -      |     -     |       -       |
| poll_percent        |   sampled   |      %      |      -      |     -     |       -       |
| performance_level   |   sampled   |      -      |     int     |    str    |       -       |

</details>

### clock-related samples

<details>
<summary>Show table</summary>

| sample                             | sample type | CPUs | NVIDIA GPUs |  AMD GPUs   | Intel GPUs  |
|:-----------------------------------|:-----------:|:----:|:-----------:|:-----------:|:-----------:|
| auto_boosted_clock_enabled         |    fixed    | bool |    bool     |      -      |      -      |
| clock_frequency_min                |    fixed    | MHz  |     MHz     |     MHz     |     MHz     |
| clock_frequency_max                |    fixed    | MHz  |     MHz     |     MHz     |     MHz     |
| memory_clock_frequency_min         |    fixed    |  -   |     MHz     |     MHz     |     MHz     |
| memory_clock_frequency_max         |    fixed    |  -   |     MHz     |     MHz     |     MHz     |
| socket_clock_frequency_min         |    fixed    |  -   |      -      |     MHz     |      -      |
| socket_clock_frequency_max         |    fixed    |  -   |      -      |     MHz     |      -      |
| sm_clock_frequency_max             |    fixed    |  -   |     MHz     |      -      |      -      |
| available_clock_frequencies        |    fixed    |  -   | map of MHz  | list of MHz | list of MHz |
| available_memory_clock_frequencies |    fixed    |  -   | list of MHz | list of MHz | list of MHz |
| clock_frequency                    |   sampled   | MHz  |     MHz     |     MHz     |     MHz     |
| average_non_idle_clock_frequency   |   sampled   | MHz  |      -      |      -      |      -      |
| time_stamp_counter                 |   sampled   | MHz  |      -      |      -      |      -      |
| memory_clock_frequency             |   sampled   |  -   |     MHz     |     MHz     |     MHz     |
| socket_clock_frequency             |   sampled   |  -   |      -      |     MHz     |      -      |
| sm_clock_frequency                 |   sampled   |  -   |     MHz     |      -      |      -      |
| overdrive_level                    |   sampled   |  -   |      -      |      %      |      -      |
| memory_overdrive_level             |   sampled   |  -   |      -      |      %      |      -      |
| throttle_reason                    |   sampled   |  -   |   bitmask   |      -      |   bitmask   |
| throttle_reason_string             |   sampled   |  -   |     str     |      -      |     str     |
| memory_throttle_reason             |   sampled   |  -   |      -      |      -      |   bitmask   |
| memory_throttle_reason_string      |   sampled   |  -   |      -      |      -      |     str     |
| auto_boosted_clock                 |   sampled   |  -   |    bool     |      -      |      -      |
| frequency_limit_tdp                |   sampled   |  -   |      -      |      -      |     MHz     |
| memory_frequency_limit_tdp         |   sampled   |  -   |      -      |      -      |     MHz     |

</details>

### power-related samples

<details>
<summary>Show table</summary>

| sample                         | sample type |               CPUs                | NVIDIA GPUs |                                        AMD GPUs                                        |                      Intel GPUs                      |
|:-------------------------------|:-----------:|:---------------------------------:|:-----------:|:--------------------------------------------------------------------------------------:|:----------------------------------------------------:|
| power_management_limit         |    fixed    |                 -                 |      W      |                                           W                                            |                          -                           |
| power_enforced_limit           |    fixed    |                 -                 |      W      |                                           W                                            |                          W                           |
| power_measurement_type         |    fixed    |             str (fix)             |     str     |                                          str                                           |                         str                          |
| power_management_mode          |    fixed    |                 -                 |    bool     |                                           -                                            |                         bool                         |
| available_power_profiles       |    fixed    |                 -                 | list of int |                                      list of str                                       |                          -                           |
| power_usage                    |   sampled   |                 W                 |      W      |                                           W                                            | W<br>(calculated via power_total_energy_consumption) |
| system_power_usage             |   sampled   |                 W                 |      W      |                                           -                                            |                          -                           |
| core_watt                      |   sampled   |                 W                 |      -      |                                           -                                            |                          -                           |
| dram_watt                      |   sampled   |                 W                 |      -      |                                           -                                            |                          -                           |
| package_rapl_throttling        |   sampled   |                 %                 |      -      |                                           -                                            |                          -                           |
| dram_rapl_throttling           |   sampled   |                 %                 |      -      |                                           -                                            |                          -                           |
| power_total_energy_consumption |   sampled   | J<br>(calculated via power_usage) |      J      | J<br>(calculated via power_usage if<br>power_total_energy_consumption isn't available) |                          J                           |
| power_profile                  |   sampled   |                 -                 |     int     |                                          str                                           |                          -                           |

**Note:** for AMD GPUs, `power_total_energy_consumption` is also calculated via `power_usage` if more than one AMD GPU
sampler exists or MPI support is enabled, since ROCm SMI's energy counter can't be queried in parallel by multiple
samplers (see the CMake option `HWS_AMD_GPU_ENERGY_SOURCE`).

</details>

### memory-related samples

<details>
<summary>Show table</summary>

| sample                      | sample type | CPUs | NVIDIA GPUs | AMD GPUs |           Intel GPUs           |
|:----------------------------|:-----------:|:----:|:-----------:|:--------:|:------------------------------:|
| cache_size_L1d              |    fixed    | str  |      -      |    -     |               -                |
| cache_size_L1i              |    fixed    | str  |      -      |    -     |               -                |
| cache_size_L2               |    fixed    | str  |      -      |    -     |               -                |
| cache_size_L3               |    fixed    | str  |      -      |    -     |               -                |
| memory_total                |    fixed    |  B   |      B      |    B     |  B<br>(map of memory modules)  |
| visible_memory_total        |    fixed    |  -   |      -      |    B     |  B<br>(map of memory modules)  |
| swap_memory_total           |    fixed    |  B   |      -      |    -     |               -                |
| num_pcie_lanes_min          |    fixed    |  -   |      -      |   int    |               -                |
| num_pcie_lanes_max          |    fixed    |  -   |     int     |   int    |              int               |
| pcie_link_generation_max    |    fixed    |  -   |     int     |    -     |              int               |
| pcie_link_speed_max         |    fixed    |  -   |    MBPS     |    -     |              MBPS              |
| pcie_link_transfer_rate_min |    fixed    |  -   |      -      |   MT/s   |               -                |
| pcie_link_transfer_rate_max |    fixed    |  -   |      -      |   MT/s   |               -                |
| memory_bus_width            |    fixed    |  -   |     Bit     |    -     | Bit<br>(map of memory modules) |
| memory_num_channels         |    fixed    |  -   |      -      |    -     | int<br>(map of memory modules) |
| memory_used                 |   sampled   |  B   |      B      |    B     |  B<br>(map of memory modules)  |
| memory_free                 |   sampled   |  B   |      B      |    B     |  B<br>(map of memory modules)  |
| swap_memory_used            |   sampled   |  B   |      -      |    -     |               -                |
| swap_memory_free            |   sampled   |  B   |      -      |    -     |               -                |
| num_pcie_lanes              |   sampled   |  -   |     int     |   int    |              int               |
| pcie_link_generation        |   sampled   |  -   |     int     |    -     |              int               |
| pcie_link_speed             |   sampled   |  -   |    MBPS     |    -     |              MBPS              |
| pcie_link_transfer_rate     |   sampled   |  -   |      -      |   MT/s   |               -                |

</details>

### temperature-related samples

<details>
<summary>Show table</summary>

| sample                  | sample type | CPUs | NVIDIA GPUs | AMD GPUs | Intel GPUs |
|:------------------------|:-----------:|:----:|:-----------:|:--------:|:----------:|
| num_fans                |    fixed    |  -   |     int     |   int    |    int     |
| fan_speed_min           |    fixed    |  -   |      %      |    -     |     -      |
| fan_speed_max           |    fixed    |  -   |      %      |   RPM    |    RPM     |
| temperature_min         |    fixed    |  -   |      -      |    °C    |     -      |
| temperature_max         |    fixed    |  -   |     °C      |    °C    |     °C     |
| memory_temperature_min  |    fixed    |  -   |      -      |    °C    |     -      |
| memory_temperature_max  |    fixed    |  -   |     °C      |    °C    |     °C     |
| hotspot_temperature_min |    fixed    |  -   |      -      |    °C    |     -      |
| hotspot_temperature_max |    fixed    |  -   |      -      |    °C    |     -      |
| hbm_0_temperature_min   |    fixed    |  -   |      -      |    °C    |     -      |
| hbm_0_temperature_max   |    fixed    |  -   |      -      |    °C    |     -      |
| hbm_1_temperature_min   |    fixed    |  -   |      -      |    °C    |     -      |
| hbm_1_temperature_max   |    fixed    |  -   |      -      |    °C    |     -      |
| hbm_2_temperature_min   |    fixed    |  -   |      -      |    °C    |     -      |
| hbm_2_temperature_max   |    fixed    |  -   |      -      |    °C    |     -      |
| hbm_3_temperature_min   |    fixed    |  -   |      -      |    °C    |     -      |
| hbm_3_temperature_max   |    fixed    |  -   |      -      |    °C    |     -      |
| global_temperature_max  |    fixed    |  -   |      -      |    °C    |     °C     |
| fan_speed_percentage    |   sampled   |  -   |      %      |    %     |     %      |
| temperature             |   sampled   |  °C  |     °C      |    °C    |     °C     |
| memory_temperature      |   sampled   |  -   |      -      |    °C    |     °C     |
| hotspot_temperature     |   sampled   |  -   |      -      |    °C    |     -      |
| hbm_0_temperature       |   sampled   |  -   |      -      |    °C    |     -      |
| hbm_1_temperature       |   sampled   |  -   |      -      |    °C    |     -      |
| hbm_2_temperature       |   sampled   |  -   |      -      |    °C    |     -      |
| hbm_3_temperature       |   sampled   |  -   |      -      |    °C    |     -      |
| global_temperature      |   sampled   |  -   |      -      |    -     |     °C     |
| psu_temperature         |   sampled   |  -   |      -      |    -     |     °C     |
| core_temperature        |   sampled   |  °C  |      -      |    -     |     -      |
| core_throttle_percent   |   sampled   |  %   |      -      |    -     |     -      |

</details>

### gfx-related (iGPU) samples

<details>
<summary>Show table</summary>

| sample                    | sample type | CPUs |
|:--------------------------|:-----------:|:----:|
| gfx_render_state_percent  |   sampled   |  %   |
| gfx_frequency             |   sampled   | MHz  |
| average_gfx_frequency     |   sampled   | MHz  |
| gfx_state_c0_percent      |   sampled   |  %   |
| cpu_works_for_gpu_percent |   sampled   |  %   |
| gfx_watt                  |   sampled   |  W   |

</details>

### "idle states"-related samples

<details>
<summary>Show table</summary>

| sample                               | sample type |     CPUs      |
|:-------------------------------------|:-----------:|:-------------:|
| idle_states                          |    fixed    | map of values |
| all_cpus_state_c0_percent            |   sampled   |       %       |
| any_cpu_state_c0_percent             |   sampled   |       %       |
| low_power_idle_state_percent         |   sampled   |       %       |
| system_low_power_idle_state_percent  |   sampled   |       %       |
| package_low_power_idle_state_percent |   sampled   |       %       |

</details>

### Cray/HPE `pm_counters` samples

<details>
<summary>Show table</summary>

Cray/HPE's `/sys/cray/pm_counters` sysfs interface exposes a *measured* (not modeled) whole-node power/energy ground
truth, e.g. to validate hws's other, software-based samples against real hardware readings. Unlike the per-vendor
tables above, `pm_counters` doesn't expose a fixed, well-known set of sample names: the counter files present differ
across PM counter versions and node generations, so they are discovered and classified at runtime instead. Each
discovered file is classified into one of:

| YAML section | sample type | description                                                                                                                               |
|:-------------|:-----------:|:-------------------------------------------------------------------------------------------------------------------------------------------|
| general      |    fixed    | static protocol metadata, read only once: `version`, `raw_scan_hz`                                                                        |
| general      |   sampled   | other numeric metadata, e.g. `freshness`, `generation`, `overshoot`, `startup` (unit `int`/`float` if the file doesn't report one)        |
| general      |   sampled   | fallback for files that aren't numeric at all, sampled as raw strings (unit `string`)                                                     |
| power        |   sampled   | measured power counters, in W (instantaneous), e.g. `power` (whole node) or `accel[i]_power` (per accelerator)                            |
| power        |   sampled   | measured energy counters, in J (cumulative), e.g. `energy` (whole node) or `accel[i]_energy` (per accelerator)                            |
| power        |   sampled   | other power/energy related counters (name contains `power`/`energy` or unit W/J), e.g. `power_cap`, `capped_energy`, `overshoot_energy`   |

Every pm_counters file is parsed as `"<value> [<unit>] [<timestamp> us]"`: the value is sampled as a number, the unit
is written to the YAML `unit` field, and the HSS timestamp (if present) to `timestamps_us`.

On a node with accelerators visible to hws (NVIDIA or AMD GPUs), `system_hardware_sampler` additionally emits a
best-effort, **UNVERIFIED** `device_correlation_hints` YAML block inside the pm_counters sampler's entry (next to its
`version`, `events`, etc.) that guesses which `accel[i]` counter corresponds to which visible GPU device, based on
ascending PCI bus address order - see
[`system_hardware_sampler::device_correlation_hints_as_yaml_string()`](include/hws/system_hardware_sampler.hpp) for
the exact caveats.

</details>

## How it works

`system_hardware_sampler` is the usual entry point: it creates one sampler per available device (the CPU and every
visible GPU of all enabled backends) and forwards `start`/`stop`/events to all of them.
Each sampler records its samples in a dedicated thread and the results can be written as YAML.

```mermaid
flowchart LR
    A["system_hardware_sampler"] --> B["CPU sampler"]
    A --> C["NVIDIA GPU sampler (NVML)"]
    A --> D["AMD GPU sampler (ROCm SMI)"]
    A --> E["Intel GPU sampler (Level Zero)"]
    A --> F["Cray pm_counters sampler"]
    B & C & D & E & F --> G[("YAML file")]
    G --> H["hws_visualizer (HTML report)"]
```

## Command line interface

Installing the Python package also installs the `hws` command (equivalent: `python -m HardwareSampling`):

```bash
hws info [--json]                        # version, compiled backends, MPI support, visible devices, setup hints
hws run [options] -- <command> [args]    # sample all devices while <command> runs
hws summarize track.yaml [--json]        # condense a YAML file written by hws
```

`hws run` samples every device found by the `SystemHardwareSampler` while the command runs, prints a summary
(duration, energy, mean power, mean/min/max of every metric) and returns the exit code of the command. Options:

| option                 | meaning                                                                                       |
|------------------------|-----------------------------------------------------------------------------------------------|
| `--interval MS`        | sampling interval in milliseconds (default: 100)                                              |
| `-o FILE`              | write all samples to a YAML file (overwritten), e.g., for the [visualizer](#visualizing-the-results) |
| `--json`               | print only a JSON summary on stdout; the command's own stdout is redirected to stderr          |
| `--events-from-stdout` | every line `HWS_EVENT: <name>` printed by the command starts a new phase (event)              |

With `--events-from-stdout`, phases can be marked from any language without linking against hws:

```bash
hws run --events-from-stdout --json -- python -c "
print('HWS_EVENT: load', flush=True)
...
print('HWS_EVENT: compute', flush=True)
..."
```

The summary then contains the duration, energy, and mean power of every phase.
The same summary is available in Python:

```python
import HardwareSampling as hws

with hws.SystemHardwareSampler() as sampler:   # starts on enter, stops on exit
    sampler.add_event("compute")
    ...  # your workload

summary = hws.summarize(sampler)   # also accepts a YAML file path or a YAML string
print(summary["total_energy_J"], [d["energy"] for d in summary["devices"] if "energy" in d])
print(hws.format_summary(summary))
```

The energy is taken from the cumulative energy counter of a device if available (`power_total_energy_consumption`,
or `energy` for Cray `pm_counters`), otherwise the power draw is integrated over time.
`hws.available_samplers()` lists the sampler classes compiled into the installed package.

## Example Python usage

```python
import HardwareSampling as hws
import numpy as np
import matplotlib.pyplot as plt
import matplotlib.dates as mdates
import datetime

sampler = hws.CpuHardwareSampler()
# could also be, e.g.,
# sampler = hws.GpuNvidiaHardwareSampler()
sampler.start()

sampler.add_event("init")
A = np.random.rand(2 ** 14, 2 ** 14)
B = np.random.rand(2 ** 14, 2 ** 14)

sampler.add_event("matmul")
C = A @ B

sampler.stop()
sampler.dump_yaml("track.yaml")

# plot the results
time_points = sampler.relative_time_points()

plt.plot(time_points, sampler.clock_samples().get_clock_frequency(), label="average")
plt.plot(time_points, sampler.clock_samples().get_average_non_idle_clock_frequency(), label="average non-idle")

axes = plt.gcf().axes[0]
x_bounds = axes.get_xlim()
for event in sampler.get_relative_events()[1:-1]:
    axes.axvline(x=event.relative_time_point, color='r')
    axes.annotate(text=event.name,
                  xy=(((event.relative_time_point - x_bounds[0]) / (x_bounds[1] - x_bounds[0])), 1.025),
                  xycoords='axes fraction', rotation=270)

plt.xlabel("runtime [ms]")
plt.ylabel("clock frequency [MHz]")
plt.legend()
plt.show()
```

<p align="center">
  <img alt="example frequency plot" src="https://github.com/SC-SGS/hardware_sampling/raw/main/.figures/clock_frequency.png" width="75%">
</p>

## Visualizing the results

The YAML files written by `dump_yaml` (or `dump_yaml_global` for MPI runs) can be turned into a self-contained, interactive HTML report
(one time-series chart per metric, filtering, custom plots, and a comparison mode for multiple runs) using
[hws_visualizer](https://github.com/SC-SGS/hws_visualizer), e.g.:

```bash
git clone https://github.com/SC-SGS/hws_visualizer.git
pip install plotly pyyaml  # requires Python 3.12+
python hws_visualizer/hws-report.py track.yaml
```

<p align="center">
  <img alt="Interactive hws_visualizer report of a CPU sampling run" src=".figures/visualizer_report.png" width="90%">
</p>

*Report generated from the CPU sampling run of the example above (Intel Core Ultra 7 258V): the sidebar filters devices and metric groups,
the dashed vertical lines mark the events set via `add_event`.*

## License

The hws library is distributed under
the [MIT license](https://github.com/SC-SGS/hardware_sampling/blob/main/LICENSE).
