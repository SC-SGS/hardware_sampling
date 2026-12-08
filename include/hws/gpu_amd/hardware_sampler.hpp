/**
 * @file
 * @author Marcel Breyer
 * @copyright 2024-today All Rights Reserved
 * @license This file is released under the MIT license.
 *          See the LICENSE.md file in the project root for full license information.
 *
 * @brief Defines a hardware sampler for AMD GPUs using AMD's AMD SMI library (or AMD's ROCm SMI library as fallback).
 */

#ifndef HWS_GPU_AMD_HARDWARE_SAMPLER_HPP_
#define HWS_GPU_AMD_HARDWARE_SAMPLER_HPP_
#pragma once

#if defined(HWS_FOR_AMD_GPUS_VIA_AMD_SMI)
    #include "hws/gpu_amd/amd_smi_samples.hpp"  // hws::{amd_smi_general_samples, amd_smi_clock_samples, amd_smi_power_samples, amd_smi_memory_samples, amd_smi_temperature_samples}
#else
    #include "hws/gpu_amd/rocm_smi_samples.hpp"  // hws::{rocm_smi_general_samples, rocm_smi_clock_samples, rocm_smi_power_samples, rocm_smi_memory_samples, rocm_smi_temperature_samples}
#endif
#include "hws/hardware_sampler.hpp"  // hws::hardware_sampler
#include "hws/sample_category.hpp"   // hws::sample_category

#include "fmt/ostream.h"  // fmt::formatter, fmt::ostream_formatter

#include <chrono>   // std::chrono::milliseconds, std::chrono_literals namespace
#include <cstddef>  // std::size_t
#include <cstdint>  // std::uint32_t
#include <iosfwd>   // std::ostream forward declaration
#include <mutex>    // std::mutex

namespace hws {

using namespace std::chrono_literals;

/**
 * @brief A hardware sampler for AMD GPUs.
 * @details Uses AMD's AMD SMI library or, if hws was built with `HWS_AMD_GPU_SMI_LIBRARY=ROCM_SMI` or AMD SMI couldn't be found,
 *          AMD's ROCm SMI library. The returned sample types depend on the used library (`amd_smi_*_samples` vs. `rocm_smi_*_samples`).
 */
class gpu_amd_hardware_sampler : public hardware_sampler {
  public:
#if defined(HWS_FOR_AMD_GPUS_VIA_AMD_SMI)
    /// The type of the general AMD GPU samples.
    using general_samples_type = amd_smi_general_samples;
    /// The type of the clock related AMD GPU samples.
    using clock_samples_type = amd_smi_clock_samples;
    /// The type of the power related AMD GPU samples.
    using power_samples_type = amd_smi_power_samples;
    /// The type of the memory related AMD GPU samples.
    using memory_samples_type = amd_smi_memory_samples;
    /// The type of the temperature related AMD GPU samples.
    using temperature_samples_type = amd_smi_temperature_samples;
#else
    /// The type of the general AMD GPU samples.
    using general_samples_type = rocm_smi_general_samples;
    /// The type of the clock related AMD GPU samples.
    using clock_samples_type = rocm_smi_clock_samples;
    /// The type of the power related AMD GPU samples.
    using power_samples_type = rocm_smi_power_samples;
    /// The type of the memory related AMD GPU samples.
    using memory_samples_type = rocm_smi_memory_samples;
    /// The type of the temperature related AMD GPU samples.
    using temperature_samples_type = rocm_smi_temperature_samples;
#endif

    /**
     * @brief Construct a new AMD GPU hardware sampler for the default device with the default sampling interval.
     * @details If this is the first AMD GPU sampler, initializes the AMD SMI (or ROCm SMI) environment.
     * @param[in] category the sample categories that are enabled for hardware sampling (default: all)
     */
    explicit gpu_amd_hardware_sampler(sample_category category = sample_category::all);
    /**
     * @brief Construct a new AMD GPU hardware sampler for device @p device_id with the default sampling interval.
     * @details If this is the first AMD GPU sampler, initializes the AMD SMI (or ROCm SMI) environment.
     * @param[in] device_id the HIP device index of the device to sample (i.e., as enumerated by HIP after applying `HIP_VISIBLE_DEVICES`/`ROCR_VISIBLE_DEVICES`);
     *                      internally mapped to the matching AMD SMI (or ROCm SMI) device via its PCI bus ID
     * @param[in] category the sample categories that are enabled for hardware sampling (default: all)
     */
    explicit gpu_amd_hardware_sampler(std::size_t device_id, sample_category category = sample_category::all);
    /**
     * @brief Construct a new AMD GPU hardware sampler for the default device with the @p sampling_interval.
     * @details If this is the first AMD GPU sampler, initializes the AMD SMI (or ROCm SMI) environment.
     * @param[in] sampling_interval the used sampling interval
     * @param[in] category the sample categories that are enabled for hardware sampling (default: all)
     */
    explicit gpu_amd_hardware_sampler(std::chrono::milliseconds sampling_interval, sample_category category = sample_category::all);
    /**
     * @brief Construct a new AMD GPU hardware sampler for device @p device_id with the @p sampling_interval.
     * @details If this is the first AMD GPU sampler, initializes the AMD SMI (or ROCm SMI) environment.
     * @param[in] device_id the HIP device index of the device to sample (i.e., as enumerated by HIP after applying `HIP_VISIBLE_DEVICES`/`ROCR_VISIBLE_DEVICES`);
     *                      internally mapped to the matching AMD SMI (or ROCm SMI) device via its PCI bus ID
     * @param[in] sampling_interval the used sampling interval
     * @param[in] category the sample categories that are enabled for hardware sampling (default: all)
     */
    gpu_amd_hardware_sampler(std::size_t device_id, std::chrono::milliseconds sampling_interval, sample_category category = sample_category::all);

    /**
     * @brief Delete the copy-constructor (already implicitly deleted due to the base class's std::atomic member).
     */
    gpu_amd_hardware_sampler(const gpu_amd_hardware_sampler &) = delete;
    /**
     * @brief Delete the move-constructor (already implicitly deleted due to the base class's std::atomic member).
     */
    gpu_amd_hardware_sampler(gpu_amd_hardware_sampler &&) noexcept = delete;
    /**
     * @brief Delete the copy-assignment operator (already implicitly deleted due to the base class's std::atomic member).
     */
    gpu_amd_hardware_sampler &operator=(const gpu_amd_hardware_sampler &) = delete;
    /**
     * @brief Delete the move-assignment operator (already implicitly deleted due to the base class's std::atomic member).
     */
    gpu_amd_hardware_sampler &operator=(gpu_amd_hardware_sampler &&) noexcept = delete;

    /**
     * @brief Destruct the AMD GPU hardware sampler. If the sampler is still running, stops it.
     * @details If this is the last AMD GPU sampler, cleans up the AMD SMI (or ROCm SMI) environment.
     */
    ~gpu_amd_hardware_sampler() override;

    /**
     * @brief Return the general AMD GPU samples of this hardware sampler.
     * @return the general AMD GPU samples (`[[nodiscard]]`)
     */
    [[nodiscard]] const general_samples_type &general_samples() const noexcept { return general_samples_; }

    /**
     * @brief Return the clock related AMD GPU samples of this hardware sampler.
     * @return the clock related AMD GPU samples (`[[nodiscard]]`)
     */
    [[nodiscard]] const clock_samples_type &clock_samples() const noexcept { return clock_samples_; }

    /**
     * @brief Return the power related AMD GPU samples of this hardware sampler.
     * @return the power related AMD GPU samples (`[[nodiscard]]`)
     */
    [[nodiscard]] const power_samples_type &power_samples() const noexcept { return power_samples_; }

    /**
     * @brief Return the memory related AMD GPU samples of this hardware sampler.
     * @return the memory related AMD GPU samples (`[[nodiscard]]`)
     */
    [[nodiscard]] const memory_samples_type &memory_samples() const noexcept { return memory_samples_; }

    /**
     * @brief Return the temperature related AMD GPU samples of this hardware sampler.
     * @return the temperature related AMD GPU samples (`[[nodiscard]]`)
     */
    [[nodiscard]] const temperature_samples_type &temperature_samples() const noexcept { return temperature_samples_; }

    /**
     * @brief Return the AMD SMI (or ROCm SMI) device index of the device this hardware sampler measures.
     * @details With ROCm SMI, this is the index used for all `rsmi_dev_*` calls. With AMD SMI, this is the position of
     *          the sampled processor handle in AMD SMI's device enumeration (all sockets, in order), while the
     *          `amdsmi_*` calls use the processor handle itself.
     *          Resolved at construction time from the HIP-relative index passed to the constructor by matching
     *          PCI bus IDs, since the SMI library's own device enumeration is *not* affected by
     *          `HIP_VISIBLE_DEVICES`/`ROCR_VISIBLE_DEVICES` the way HIP's is - the two can otherwise disagree
     *          about which physical device a given index refers to. Purely local/informational: don't assume
     *          this index is stable across processes or reruns; use `pci_bus_id()` to identify the actual
     *          physical device.
     * @return the AMD SMI (or ROCm SMI) device index (`[[nodiscard]]`)
     */
    [[nodiscard]] std::uint32_t device_id() const noexcept { return device_id_; }

    /**
     * @brief Return the HIP-relative device index this hardware sampler was constructed with (i.e. the index
     *        into the process's `HIP_VISIBLE_DEVICES`/`ROCR_VISIBLE_DEVICES`-filtered device list).
     * @details Unlike `device_id()`, this is exactly the constructor argument, unresolved - the right value to
     *          report when identifying "the Nth GPU visible to this process/rank" (e.g. for a per-rank device
     *          list), as opposed to `pci_bus_id()`/`device_id()` which identify the physical device itself.
     * @return the HIP-relative device index (`[[nodiscard]]`)
     */
    [[nodiscard]] std::uint32_t hip_device_id() const noexcept { return hip_device_id_; }

    /**
     * @brief Return the PCI bus ID (e.g. `"0000:c1:00.0"`) of the physical device this hardware sampler actually
     *        measures.
     * @details Queried via `amdsmi_get_gpu_device_bdf()` (or `rsmi_dev_pci_id_get()` with ROCm SMI) using the same
     *          device this sampler already uses for every other SMI call, so - unlike combining `device_id()` with a
     *          different API family (e.g. HIP's `hipDeviceGetPCIBusId()`) - this is guaranteed to identify the exact
     *          physical device being sampled, even if `HIP_VISIBLE_DEVICES`/`ROCR_VISIBLE_DEVICES` causes the SMI
     *          library's and HIP's device enumerations to diverge. Matches the format used by `enumerate_all_amd_gpu_pci_bus_ids()`.
     * @return the PCI bus ID (`[[nodiscard]]`)
     */
    [[nodiscard]] std::string pci_bus_id() const;

    /**
     * @copydoc hws::hardware_sampler::device_identification
     * @note Uses the AMD SMI (or ROCm SMI) device index (unique per node), not the HIP device index passed to the constructor; both may differ if
     *       `HIP_VISIBLE_DEVICES`/`ROCR_VISIBLE_DEVICES` is set.
     */
    [[nodiscard]] std::string device_identification() const final;

    /**
     * @copydoc hws::hardware_sampler::samples_only_as_yaml_string() const
     */
    [[nodiscard]] std::string samples_only_as_yaml_string() const final;

  private:
    /**
     * @copydoc hws::hardware_sampler::sampling_loop
     */
    void sampling_loop() final;

    /// The AMD SMI (or ROCm SMI) device index to sample, resolved from hip_device_id_ via a PCI bus ID match (the SMI
    /// library's own device enumeration isn't affected by HIP_VISIBLE_DEVICES/ROCR_VISIBLE_DEVICES, unlike HIP's).
    std::uint32_t device_id_{};
    /// The HIP-relative device index this hardware sampler was constructed with; only used for the one HIP call
    /// (hipGetDeviceProperties) that needs a HIP-space rather than an SMI-space index.
    std::uint32_t hip_device_id_{};

#if defined(HWS_FOR_AMD_GPUS_VIA_AMD_SMI)
    /// The AMD SMI processor handle (`amdsmi_processor_handle`, a `void *`) of the device to sample, resolved from
    /// hip_device_id_ via a PCI bus ID match; stored as `void *` to keep `amdsmi.h` out of this public header.
    void *processor_handle_{ nullptr };
#endif

    /// The general AMD GPU samples.
    general_samples_type general_samples_{};
    /// The clock related AMD GPU samples.
    clock_samples_type clock_samples_{};
    /// The power related AMD GPU samples.
    power_samples_type power_samples_{};
    /// The memory related AMD GPU samples.
    memory_samples_type memory_samples_{};
    /// The temperature related AMD GPU samples.
    temperature_samples_type temperature_samples_{};

    /// Guards `instances_` and every `amdsmi_init()`/`amdsmi_shut_down()` (or `rsmi_init()`/`rsmi_shut_down()`) call,
    /// so that the "first instance initializes, last instance shuts down" decision and the actual init/shutdown call
    /// happen as one atomic step - a busy-wait on a plain flag can't do this: a failing first init never sets it, permanently
    /// stranding every waiter, and nothing prevents a shutdown from racing a concurrent init.
    inline static std::mutex lifecycle_mutex_{};
    /// The total number of currently active AMD GPU hardware samplers; only ever read/written while holding
    /// `lifecycle_mutex_`.
    inline static int instances_{ 0 };
};

/**
 * @brief Output all AMD GPU samples gathered by the @p sampler to the given output-stream @p out.
 * @details Sets `std::ios_base::failbit` if the @p sampler is still sampling.
 * @param[in,out] out the output-stream to write the AMD GPU samples to
 * @param[in] sampler the AMD GPU hardware sampler
 * @return the output-stream
 */
std::ostream &operator<<(std::ostream &out, const gpu_amd_hardware_sampler &sampler);

}  // namespace hws

/// @cond Doxygen_suppress

template <>
struct fmt::formatter<hws::gpu_amd_hardware_sampler> : fmt::ostream_formatter { };

/// @endcond

#endif  // HWS_GPU_AMD_HARDWARE_SAMPLER_HPP_
