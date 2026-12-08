/**
 * @author Tim Thüring
 * @copyright 2024-today All Rights Reserved
 * @license This file is released under the MIT license.
 *          See the LICENSE.md file in the project root for full license information.
 */

#include "hws/gpu_amd/hardware_sampler.hpp"

#include "hws/gpu_amd/amd_smi_samples.hpp"  // hws::{amd_smi_general_samples, amd_smi_clock_samples, amd_smi_power_samples, amd_smi_memory_samples, amd_smi_temperature_samples}
#include "hws/gpu_amd/utility.hpp"          // hws::detail::{performance_level_to_string, amd_device_pci_bus_id}, HWS_AMD_SMI_ERROR_CHECK
#include "hws/hardware_sampler.hpp"         // hws::hardware_sampler
#include "hws/sample_category.hpp"          // hws::sample_category
#include "hws/utility.hpp"                  // hws::detail::{time_points_to_epoch, format_pci_bus_id}

#include "amd_smi/amdsmi.h"       // AMD SMI runtime functions
#include "fmt/chrono.h"           // direct formatting of std::chrono types
#include "fmt/format.h"           // fmt::format
#include "fmt/ranges.h"           // fmt::join
#include "hip/hip_runtime_api.h"  // HIP runtime functions

#include <chrono>     // std::chrono::{steady_clock, duration_cast, milliseconds}
#include <cstddef>    // std::size_t
#include <cstdint>    // std::uint16_t, std::uint32_t, std::uint64_t
#include <exception>  // std::exception, std::terminate
#include <ios>        // std::ios_base
#include <iostream>   // std::cerr, std::endl
#include <limits>     // std::numeric_limits
#include <mutex>      // std::mutex, std::lock_guard
#include <optional>   // std::optional
#include <ostream>    // std::ostream
#include <stdexcept>  // std::runtime_error
#include <string>     // std::string
#include <thread>     // std::this_thread
#include <utility>    // std::move
#include <vector>     // std::vector

namespace hws {

namespace {

/**
 * @brief Value AMD SMI reports for an activity value (`amdsmi_engine_usage_t`) that isn't supported by the device.
 * @details The activity values are taken from the GPU metrics table, which marks unsupported `uint16_t` fields with their maximum value.
 */
constexpr std::uint32_t amd_smi_unsupported_activity = std::numeric_limits<std::uint16_t>::max();

/**
 * @brief Check whether the power value @p value reported by `amdsmi_get_power_info()` is supported.
 * @details The values are taken from the GPU metrics table, which marks unsupported `uint16_t` fields with their maximum value;
 *          the AMD SMI documentation additionally states that unsupported `amdsmi_power_info_t` members are set to `UINT32_MAX`.
 * @param[in] value the power value to check
 * @return `true` if @p value is a valid power value, otherwise `false` (`[[nodiscard]]`)
 */
[[nodiscard]] constexpr bool is_supported_power_value(const std::uint64_t value) noexcept {
    return value != std::numeric_limits<std::uint16_t>::max() && value != std::numeric_limits<std::uint32_t>::max();
}

/**
 * @brief Convert the AMD SMI power profile @p profile to a string.
 * @param[in] profile the power profile
 * @return the power profile as string (`[[nodiscard]]`)
 */
[[nodiscard]] std::string power_profile_to_string(const amdsmi_power_profile_preset_masks_t profile) {
    switch (profile) {
        case AMDSMI_PWR_PROF_PRST_CUSTOM_MASK:
            return "CUSTOM";
        case AMDSMI_PWR_PROF_PRST_VIDEO_MASK:
            return "VIDEO";
        case AMDSMI_PWR_PROF_PRST_POWER_SAVING_MASK:
            return "POWER_SAVING";
        case AMDSMI_PWR_PROF_PRST_COMPUTE_MASK:
            return "COMPUTE";
        case AMDSMI_PWR_PROF_PRST_VR_MASK:
            return "VR";
        case AMDSMI_PWR_PROF_PRST_3D_FULL_SCR_MASK:
            return "3D_FULL_SCREEN";
        case AMDSMI_PWR_PROF_PRST_BOOTUP_DEFAULT:
            return "BOOTUP_DEFAULT";
        case AMDSMI_PWR_PROF_PRST_INVALID:
        default:
            return "INVALID";
    }
}

/**
 * @brief Throw a `std::runtime_error` containing the AMD SMI error string of @p errc for the AMD SMI function @p func_name.
 * @param[in] func_name the name of the failed AMD SMI function
 * @param[in] errc the error code returned by the AMD SMI function
 */
[[noreturn]] void throw_amd_smi_error(const std::string &func_name, const amdsmi_status_t errc) {
    const char *error_string = nullptr;
    if (amdsmi_status_code_to_string(errc, &error_string) == AMDSMI_STATUS_SUCCESS && error_string != nullptr) {
        throw std::runtime_error{ fmt::format("Error in AMD SMI function call \"{}\": {}", func_name, error_string) };
    }
    throw std::runtime_error{ fmt::format("Error in AMD SMI function call \"{}\": {}", func_name, static_cast<int>(errc)) };
}

/**
 * @brief Convert an AMD SMI BDF (as returned by `amdsmi_get_gpu_device_bdf()`) to a sysfs-style PCI bus ID string.
 * @details The function number is intentionally not used, see `hws::detail::format_pci_bus_id()`.
 */
[[nodiscard]] std::string bdf_to_pci_bus_id(const amdsmi_bdf_t &bdf) {
    return detail::format_pci_bus_id(static_cast<std::uint32_t>(bdf.domain_number), static_cast<std::uint32_t>(bdf.bus_number), static_cast<std::uint32_t>(bdf.device_number));
}

/**
 * @brief The AMD SMI processor that matches a HIP device.
 */
struct amd_smi_processor {
    /// The position of the processor in AMD SMI's device enumeration (all sockets, in order).
    std::uint32_t index{};
    /// The AMD SMI processor handle.
    amdsmi_processor_handle handle{ nullptr };
};

/**
 * @brief Resolve the AMD SMI processor that corresponds to the physical device HIP considers index @p hip_device_id, by
 *        matching PCI bus IDs.
 * @details Necessary because AMD SMI enumerates every physical AMD GPU on the node unconditionally, while HIP's
 *          enumeration is filtered/reordered by `HIP_VISIBLE_DEVICES`/`ROCR_VISIBLE_DEVICES`. Requires `amdsmi_init()`
 *          to have already been called.
 * @throws std::runtime_error if AMD SMI's sockets or processors can't be queried, if none of its processors' PCI bus IDs
 *         match @p hip_device_id's, or if more than one does (e.g., a partitioned MI-series accelerator, since
 *         `bdf_to_pci_bus_id()` drops the function number)
 */
[[nodiscard]] amd_smi_processor resolve_amd_smi_processor(const std::uint32_t hip_device_id) {
    // get all sockets
    std::uint32_t socket_count{};
    if (const amdsmi_status_t errc = amdsmi_get_socket_handles(&socket_count, nullptr); errc != AMDSMI_STATUS_SUCCESS) {
        throw_amd_smi_error("amdsmi_get_socket_handles", errc);
    }
    std::vector<amdsmi_socket_handle> sockets(socket_count);
    if (const amdsmi_status_t errc = amdsmi_get_socket_handles(&socket_count, sockets.data()); errc != AMDSMI_STATUS_SUCCESS) {
        throw_amd_smi_error("amdsmi_get_socket_handles", errc);
    }
    sockets.resize(socket_count);

    const std::string hip_bus_id = detail::amd_device_pci_bus_id(static_cast<int>(hip_device_id));
    std::optional<amd_smi_processor> resolved{};
    std::uint32_t processor_index{ 0 };
    for (const amdsmi_socket_handle socket : sockets) {
        // get all processors of the current socket
        std::uint32_t processor_count{};
        if (const amdsmi_status_t errc = amdsmi_get_processor_handles(socket, &processor_count, nullptr); errc != AMDSMI_STATUS_SUCCESS) {
            throw_amd_smi_error("amdsmi_get_processor_handles", errc);
        }
        std::vector<amdsmi_processor_handle> processors(processor_count);
        if (const amdsmi_status_t errc = amdsmi_get_processor_handles(socket, &processor_count, processors.data()); errc != AMDSMI_STATUS_SUCCESS) {
            throw_amd_smi_error("amdsmi_get_processor_handles", errc);
        }
        processors.resize(processor_count);

        // check whether any of the processors matches the HIP device
        for (const amdsmi_processor_handle processor : processors) {
            amdsmi_bdf_t bdf{};
            if (amdsmi_get_gpu_device_bdf(processor, &bdf) == AMDSMI_STATUS_SUCCESS && bdf_to_pci_bus_id(bdf) == hip_bus_id) {
                if (resolved.has_value()) {
                    throw std::runtime_error{ fmt::format("gpu_amd_hardware_sampler: found more than one AMD SMI device with PCI bus ID {} (HIP index {}) - likely a partitioned accelerator, which isn't supported yet!", hip_bus_id, hip_device_id) };
                }
                resolved = amd_smi_processor{ processor_index, processor };
            }
            ++processor_index;
        }
    }
    if (!resolved.has_value()) {
        throw std::runtime_error{ fmt::format("gpu_amd_hardware_sampler: couldn't find an AMD SMI device with PCI bus ID {} (HIP index {})!", hip_bus_id, hip_device_id) };
    }
    return resolved.value();
}

}  // namespace

gpu_amd_hardware_sampler::gpu_amd_hardware_sampler(const sample_category category) :
    gpu_amd_hardware_sampler{ 0, HWS_SAMPLING_INTERVAL, category } { }

gpu_amd_hardware_sampler::gpu_amd_hardware_sampler(const std::size_t device_id, const sample_category category) :
    gpu_amd_hardware_sampler{ device_id, HWS_SAMPLING_INTERVAL, category } { }

gpu_amd_hardware_sampler::gpu_amd_hardware_sampler(const std::chrono::milliseconds sampling_interval, const sample_category category) :
    gpu_amd_hardware_sampler{ 0, sampling_interval, category } { }

gpu_amd_hardware_sampler::gpu_amd_hardware_sampler(const std::size_t device_id, const std::chrono::milliseconds sampling_interval, const sample_category category) :
    hardware_sampler{ sampling_interval, category },
    hip_device_id_{ static_cast<std::uint32_t>(device_id) } {
    // make sure that amdsmi_init is only called once for all instances; holding lifecycle_mutex_ for the whole
    // "am I first?" decision plus the amdsmi_init() call itself serializes it against every other constructor and
    // destructor, so a failing amdsmi_init() is simply retried by the next constructor (instances_ is still 0)
    {
        const std::lock_guard<std::mutex> lock{ lifecycle_mutex_ };
        if (instances_ == 0) {
            // always check for errors (regardless of HWS_ERROR_CHECKS_ENABLED): otherwise a failed amdsmi_init() would
            // still be counted as a successful initialization and never be retried
            if (const amdsmi_status_t errc = amdsmi_init(AMDSMI_INIT_AMD_GPUS); errc != AMDSMI_STATUS_SUCCESS) {
                throw_amd_smi_error("amdsmi_init", errc);
            }
        }
        ++instances_;
    }

    // resolve the processor only after amdsmi_init() has definitely run (by this instance or a previous one, guaranteed
    // since we're now a counted instance); if resolution throws, roll the count back under the same mutex
    try {
        const amd_smi_processor processor = resolve_amd_smi_processor(hip_device_id_);
        device_id_ = processor.index;
        processor_handle_ = processor.handle;
    } catch (...) {
        const std::lock_guard<std::mutex> lock{ lifecycle_mutex_ };
        if (--instances_ == 0) {
            amdsmi_shut_down();
        }
        throw;
    }
}

gpu_amd_hardware_sampler::~gpu_amd_hardware_sampler() {
    try {
        // if this hardware sampler is still sampling, stop it
        if (this->has_sampling_started() && !this->has_sampling_stopped()) {
            this->stop_sampling();
        }

        // the last instance must shut down the AMD SMI library; guarded by the same mutex as the constructor so
        // this can't race a concurrent constructor's "am I first?" check
        const std::lock_guard<std::mutex> lock{ lifecycle_mutex_ };
        if (--instances_ == 0) {
            HWS_AMD_SMI_ERROR_CHECK(amdsmi_shut_down())
        }
    } catch (const std::exception &e) {
        std::cerr << e.what() << std::endl;
        std::terminate();
    }
}

void gpu_amd_hardware_sampler::sampling_loop() {
    // amdsmi_processor_handle is a void *, stored as such in the header to keep amdsmi.h out of it
    const amdsmi_processor_handle handle = processor_handle_;

    //
    // add samples where we only have to retrieve the value once
    //

    this->add_time_point(std::chrono::steady_clock::now());

    double initial_total_power_consumption{};  // initial total power consumption in J
    bool use_current_socket_power{};           // whether the power usage is the current (or the average) socket power

    // retrieve initial general information
    if (this->sample_category_enabled(sample_category::general)) {
        // fixed information -> only retrieved once
        // the byte order is given by AMD directly
        general_samples_.byte_order_ = "Little Endian";

        hipDeviceProp_t prop{};
        if (hipGetDeviceProperties(&prop, static_cast<int>(hip_device_id_)) == hipSuccess) {
            const std::string architecture{ prop.gcnArchName };
            general_samples_.architecture_ = architecture.substr(0, architecture.find_first_of('\0'));
        }

        std::string vendor_id(static_cast<std::string::size_type>(AMDSMI_MAX_STRING_LENGTH), '\0');
        if (amdsmi_get_gpu_vendor_name(handle, vendor_id.data(), vendor_id.size()) == AMDSMI_STATUS_SUCCESS) {
            general_samples_.vendor_id_ = vendor_id.substr(0, vendor_id.find_first_of('\0'));
        }

        amdsmi_asic_info_t asic_info{};
        if (amdsmi_get_gpu_asic_info(handle, &asic_info) == AMDSMI_STATUS_SUCCESS) {
            const std::string name{ asic_info.market_name };
            general_samples_.name_ = name.substr(0, name.find_first_of('\0'));
        }

        // queried samples -> retrieved every iteration if available
        amdsmi_dev_perf_level_t pstate{};
        if (amdsmi_get_gpu_perf_level(handle, &pstate) == AMDSMI_STATUS_SUCCESS) {
            general_samples_.performance_level_ = decltype(general_samples_.performance_level_)::value_type{ detail::performance_level_to_string(pstate) };
        }

        decltype(general_samples_.compute_utilization_)::value_type::value_type utilization_gpu{};
        if (amdsmi_get_gpu_busy_percent(handle, &utilization_gpu) == AMDSMI_STATUS_SUCCESS) {
            general_samples_.compute_utilization_ = decltype(general_samples_.compute_utilization_)::value_type{ utilization_gpu };
        }

        // AMD SMI has no direct equivalent of ROCm SMI's memory busy percent -> use the memory controller (UMC) activity
        amdsmi_engine_usage_t engine_usage{};
        if (amdsmi_get_gpu_activity(handle, &engine_usage) == AMDSMI_STATUS_SUCCESS && engine_usage.umc_activity != amd_smi_unsupported_activity) {
            general_samples_.memory_utilization_ = decltype(general_samples_.memory_utilization_)::value_type{ engine_usage.umc_activity };
        }
    }

    // retrieve initial clock related information
    if (this->sample_category_enabled(sample_category::clock)) {
        // note: for the system, socket, and memory clocks, AMD SMI forwards ROCm SMI's frequencies -> the values are in Hz
        amdsmi_frequencies_t frequency_info{};
        if (amdsmi_get_clk_freq(handle, AMDSMI_CLK_TYPE_SYS, &frequency_info) == AMDSMI_STATUS_SUCCESS && frequency_info.num_supported > 0) {
            clock_samples_.clock_frequency_min_ = static_cast<decltype(clock_samples_.clock_frequency_min_)::value_type>(frequency_info.frequency[0]) / 1000'000.0;
            clock_samples_.clock_frequency_max_ = static_cast<decltype(clock_samples_.clock_frequency_max_)::value_type>(frequency_info.frequency[frequency_info.num_supported - 1]) / 1000'000.0;
            decltype(clock_samples_.available_clock_frequencies_)::value_type frequencies{};
            for (std::size_t i = 0; i < frequency_info.num_supported; ++i) {
                frequencies.push_back(static_cast<decltype(frequencies)::value_type>(frequency_info.frequency[i]) / 1000'000.0);
            }
            clock_samples_.available_clock_frequencies_ = frequencies;

            // queried samples -> retrieved every iteration if available
            clock_samples_.clock_frequency_ = decltype(clock_samples_.clock_frequency_)::value_type{};
            if (frequency_info.current < AMDSMI_MAX_NUM_FREQUENCIES) {
                clock_samples_.clock_frequency_->push_back(static_cast<decltype(clock_samples_.clock_frequency_)::value_type::value_type>(frequency_info.frequency[frequency_info.current]) / 1000'000.0);
            } else {
                clock_samples_.clock_frequency_->push_back(0);
            }
        }

        if (amdsmi_get_clk_freq(handle, AMDSMI_CLK_TYPE_SOC, &frequency_info) == AMDSMI_STATUS_SUCCESS && frequency_info.num_supported > 0) {
            clock_samples_.socket_clock_frequency_min_ = static_cast<decltype(clock_samples_.socket_clock_frequency_min_)::value_type>(frequency_info.frequency[0]) / 1000'000.0;
            clock_samples_.socket_clock_frequency_max_ = static_cast<decltype(clock_samples_.socket_clock_frequency_max_)::value_type>(frequency_info.frequency[frequency_info.num_supported - 1]) / 1000'000.0;
            // queried samples -> retrieved every iteration if available
            clock_samples_.socket_clock_frequency_ = decltype(clock_samples_.socket_clock_frequency_)::value_type{};
            if (frequency_info.current < AMDSMI_MAX_NUM_FREQUENCIES) {
                clock_samples_.socket_clock_frequency_->push_back(static_cast<decltype(clock_samples_.socket_clock_frequency_)::value_type::value_type>(frequency_info.frequency[frequency_info.current]) / 1000'000.0);
            } else {
                clock_samples_.socket_clock_frequency_->push_back(0);
            }
        }

        if (amdsmi_get_clk_freq(handle, AMDSMI_CLK_TYPE_MEM, &frequency_info) == AMDSMI_STATUS_SUCCESS && frequency_info.num_supported > 0) {
            clock_samples_.memory_clock_frequency_min_ = static_cast<decltype(clock_samples_.memory_clock_frequency_min_)::value_type>(frequency_info.frequency[0]) / 1000'000.0;
            clock_samples_.memory_clock_frequency_max_ = static_cast<decltype(clock_samples_.memory_clock_frequency_max_)::value_type>(frequency_info.frequency[frequency_info.num_supported - 1]) / 1000'000.0;
            decltype(clock_samples_.available_memory_clock_frequencies_)::value_type frequencies{};
            for (std::size_t i = 0; i < frequency_info.num_supported; ++i) {
                frequencies.push_back(static_cast<decltype(frequencies)::value_type>(frequency_info.frequency[i]) / 1000'000.0);
            }
            clock_samples_.available_memory_clock_frequencies_ = frequencies;

            // queried samples -> retrieved every iteration if available
            clock_samples_.memory_clock_frequency_ = decltype(clock_samples_.memory_clock_frequency_)::value_type{};
            if (frequency_info.current < AMDSMI_MAX_NUM_FREQUENCIES) {
                clock_samples_.memory_clock_frequency_->push_back(static_cast<decltype(clock_samples_.memory_clock_frequency_)::value_type::value_type>(frequency_info.frequency[frequency_info.current]) / 1000'000.0);
            } else {
                clock_samples_.memory_clock_frequency_->push_back(0);
            }
        }

        // queried samples -> retrieved every iteration if available
        decltype(clock_samples_.overdrive_level_)::value_type::value_type overdrive_level{};
        if (amdsmi_get_gpu_overdrive_level(handle, &overdrive_level) == AMDSMI_STATUS_SUCCESS) {
            clock_samples_.overdrive_level_ = decltype(clock_samples_.overdrive_level_)::value_type{ overdrive_level };
        }

        decltype(clock_samples_.memory_overdrive_level_)::value_type::value_type memory_overdrive_level{};
        if (amdsmi_get_gpu_mem_overdrive_level(handle, &memory_overdrive_level) == AMDSMI_STATUS_SUCCESS) {
            clock_samples_.memory_overdrive_level_ = decltype(clock_samples_.memory_overdrive_level_)::value_type{ memory_overdrive_level };
        }
    }

    // retrieve initial power related information
    if (this->sample_category_enabled(sample_category::power)) {
        // the power caps are reported in µW
        amdsmi_power_cap_info_t power_cap_info{};
        if (amdsmi_get_power_cap_info(handle, std::uint32_t{ 0 }, &power_cap_info) == AMDSMI_STATUS_SUCCESS) {
            power_samples_.power_enforced_limit_ = static_cast<decltype(power_samples_.power_enforced_limit_)::value_type>(power_cap_info.power_cap) / 1000'000.0;
            // the default power cap is set to 0 if it couldn't be retrieved
            if (power_cap_info.default_power_cap != 0) {
                power_samples_.power_management_limit_ = static_cast<decltype(power_samples_.power_management_limit_)::value_type>(power_cap_info.default_power_cap) / 1000'000.0;
            }
        }

        // the socket power is reported in W (in contrast to ROCm SMI's µW)
        amdsmi_power_info_t power_info{};
        if (amdsmi_get_power_info(handle, &power_info) == AMDSMI_STATUS_SUCCESS) {
            if (is_supported_power_value(power_info.current_socket_power)) {
                use_current_socket_power = true;
                power_samples_.power_measurement_type_ = "current/instant";
                // report power usage since the first sample
                power_samples_.power_usage_ = decltype(power_samples_.power_usage_)::value_type{ static_cast<decltype(power_samples_.power_usage_)::value_type::value_type>(power_info.current_socket_power) };
            } else if (is_supported_power_value(power_info.average_socket_power)) {
                use_current_socket_power = false;
                power_samples_.power_measurement_type_ = "average";
                // report power usage since the first sample
                power_samples_.power_usage_ = decltype(power_samples_.power_usage_)::value_type{ static_cast<decltype(power_samples_.power_usage_)::value_type::value_type>(power_info.average_socket_power) };
            }
        }

        amdsmi_power_profile_status_t power_profile{};
        if (amdsmi_get_gpu_power_profile_presets(handle, std::uint32_t{ 0 }, &power_profile) == AMDSMI_STATUS_SUCCESS) {
            decltype(power_samples_.available_power_profiles_)::value_type available_power_profiles{};
            // go through all possible power profiles
            for (const amdsmi_power_profile_preset_masks_t mask : { AMDSMI_PWR_PROF_PRST_CUSTOM_MASK, AMDSMI_PWR_PROF_PRST_VIDEO_MASK, AMDSMI_PWR_PROF_PRST_POWER_SAVING_MASK, AMDSMI_PWR_PROF_PRST_COMPUTE_MASK, AMDSMI_PWR_PROF_PRST_VR_MASK, AMDSMI_PWR_PROF_PRST_3D_FULL_SCR_MASK, AMDSMI_PWR_PROF_PRST_BOOTUP_DEFAULT }) {
                if ((power_profile.available_profiles & static_cast<amdsmi_bit_field_t>(mask)) != amdsmi_bit_field_t{ 0 }) {
                    available_power_profiles.push_back(power_profile_to_string(mask));
                }
            }
            power_samples_.available_power_profiles_ = std::move(available_power_profiles);

            // queried samples -> retrieved every iteration if available
            power_samples_.power_profile_ = decltype(power_samples_.power_profile_)::value_type{ power_profile_to_string(power_profile.current) };
        }

        // queried samples -> retrieved every iteration if available
        // note: the energy source selection (HWS_AMD_GPU_ENERGY_SOURCE) isn't supported for AMD SMI yet -> always use the
        // energy counter if available
        [[maybe_unused]] std::uint64_t timestamp{};
        float resolution{};
        std::uint64_t power_total_energy_consumption{};
        if (amdsmi_get_energy_count(handle, &power_total_energy_consumption, &resolution, &timestamp) == AMDSMI_STATUS_SUCCESS) {
            // the energy counter multiplied by its resolution is in µJ
            const auto scaled_value = static_cast<decltype(power_samples_.power_total_energy_consumption_)::value_type::value_type>(power_total_energy_consumption) * static_cast<decltype(power_samples_.power_total_energy_consumption_)::value_type::value_type>(resolution);
            initial_total_power_consumption = scaled_value / 1000'000.0;
            power_samples_.power_total_energy_consumption_ = decltype(power_samples_.power_total_energy_consumption_)::value_type{ 0.0 };
        } else if (power_samples_.power_usage_.has_value()) {
            // if the total energy consumption cannot be retrieved, but the current power draw, approximate it
            power_samples_.power_total_energy_consumption_ = decltype(power_samples_.power_total_energy_consumption_)::value_type{ 0.0 };
        }
    }

    // retrieve initial memory related information
    if (this->sample_category_enabled(sample_category::memory)) {
        decltype(memory_samples_.memory_total_)::value_type memory_total{};
        if (amdsmi_get_gpu_memory_total(handle, AMDSMI_MEM_TYPE_VRAM, &memory_total) == AMDSMI_STATUS_SUCCESS) {
            memory_samples_.memory_total_ = memory_total;
        }

        decltype(memory_samples_.visible_memory_total_)::value_type visible_memory_total{};
        if (amdsmi_get_gpu_memory_total(handle, AMDSMI_MEM_TYPE_VIS_VRAM, &visible_memory_total) == AMDSMI_STATUS_SUCCESS) {
            memory_samples_.visible_memory_total_ = visible_memory_total;
        }

        // note: AMD SMI forwards ROCm SMI's PCIe bandwidth information -> the transfer rates are in T/s
        amdsmi_pcie_bandwidth_t bandwidth_info{};
        if (amdsmi_get_gpu_pci_bandwidth(handle, &bandwidth_info) == AMDSMI_STATUS_SUCCESS && bandwidth_info.transfer_rate.num_supported > 0) {
            memory_samples_.num_pcie_lanes_min_ = bandwidth_info.lanes[0];
            memory_samples_.num_pcie_lanes_max_ = bandwidth_info.lanes[bandwidth_info.transfer_rate.num_supported - 1];
            memory_samples_.pcie_link_transfer_rate_min_ = bandwidth_info.transfer_rate.frequency[0] / 1'000'000;
            memory_samples_.pcie_link_transfer_rate_max_ = bandwidth_info.transfer_rate.frequency[bandwidth_info.transfer_rate.num_supported - 1] / 1'000'000;

            // queried samples -> retrieved every iteration if available
            memory_samples_.pcie_link_transfer_rate_ = decltype(memory_samples_.pcie_link_transfer_rate_)::value_type{};
            memory_samples_.num_pcie_lanes_ = decltype(memory_samples_.num_pcie_lanes_)::value_type{};
            if (bandwidth_info.transfer_rate.current < AMDSMI_MAX_NUM_FREQUENCIES) {
                memory_samples_.pcie_link_transfer_rate_->push_back(bandwidth_info.transfer_rate.frequency[bandwidth_info.transfer_rate.current] / 1'000'000);
                memory_samples_.num_pcie_lanes_->push_back(bandwidth_info.lanes[bandwidth_info.transfer_rate.current]);
            } else {
                // the current index is (somehow) wrong
                memory_samples_.pcie_link_transfer_rate_->push_back(0);
                memory_samples_.num_pcie_lanes_->push_back(0);
            }
        }

        // queried samples -> retrieved every iteration if available
        decltype(memory_samples_.memory_used_)::value_type::value_type memory_used{};
        if (amdsmi_get_gpu_memory_usage(handle, AMDSMI_MEM_TYPE_VRAM, &memory_used) == AMDSMI_STATUS_SUCCESS) {
            memory_samples_.memory_used_ = decltype(memory_samples_.memory_used_)::value_type{ memory_used };
            if (memory_samples_.memory_total_.has_value()) {
                memory_samples_.memory_free_ = decltype(memory_samples_.memory_used_)::value_type{ memory_samples_.memory_total_.value() - memory_samples_.memory_used_->front() };
            }
        }
    }

    // retrieve fixed temperature related information
    if (this->sample_category_enabled(sample_category::temperature)) {
        std::uint32_t fan_id{ 0 };
        std::int64_t fan_speed{};
        while (amdsmi_get_gpu_fan_speed(handle, fan_id, &fan_speed) == AMDSMI_STATUS_SUCCESS) {
            if (fan_id == 0) {
                // queried samples -> retrieved every iteration if available
                const auto percentage = static_cast<decltype(temperature_samples_.fan_speed_percentage_)::value_type::value_type>(fan_speed) / static_cast<decltype(temperature_samples_.fan_speed_percentage_)::value_type::value_type>(AMDSMI_MAX_FAN_SPEED);
                temperature_samples_.fan_speed_percentage_ = decltype(temperature_samples_.fan_speed_percentage_)::value_type{ percentage };
            }
            ++fan_id;
        }
        temperature_samples_.num_fans_ = fan_id;

        decltype(temperature_samples_.fan_speed_max_)::value_type max_fan_speed{};
        if (amdsmi_get_gpu_fan_speed_max(handle, std::uint32_t{ 0 }, &max_fan_speed) == AMDSMI_STATUS_SUCCESS) {
            temperature_samples_.fan_speed_max_ = max_fan_speed;
        }

        // the temperatures are reported in °C (in contrast to ROCm SMI's m°C)
        const auto query_fixed_temperature = [handle](const amdsmi_temperature_type_t sensor, const amdsmi_temperature_metric_t metric, std::optional<double> &target) {
            std::int64_t value{};
            if (amdsmi_get_temp_metric(handle, sensor, metric, &value) == AMDSMI_STATUS_SUCCESS) {
                target = static_cast<double>(value);
            }
        };
        query_fixed_temperature(AMDSMI_TEMPERATURE_TYPE_EDGE, AMDSMI_TEMP_MIN, temperature_samples_.temperature_min_);
        query_fixed_temperature(AMDSMI_TEMPERATURE_TYPE_EDGE, AMDSMI_TEMP_MAX, temperature_samples_.temperature_max_);
        query_fixed_temperature(AMDSMI_TEMPERATURE_TYPE_VRAM, AMDSMI_TEMP_MIN, temperature_samples_.memory_temperature_min_);
        query_fixed_temperature(AMDSMI_TEMPERATURE_TYPE_VRAM, AMDSMI_TEMP_MAX, temperature_samples_.memory_temperature_max_);
        query_fixed_temperature(AMDSMI_TEMPERATURE_TYPE_HOTSPOT, AMDSMI_TEMP_MIN, temperature_samples_.hotspot_temperature_min_);
        query_fixed_temperature(AMDSMI_TEMPERATURE_TYPE_HOTSPOT, AMDSMI_TEMP_MAX, temperature_samples_.hotspot_temperature_max_);
        query_fixed_temperature(AMDSMI_TEMPERATURE_TYPE_HBM_0, AMDSMI_TEMP_MIN, temperature_samples_.hbm_0_temperature_min_);
        query_fixed_temperature(AMDSMI_TEMPERATURE_TYPE_HBM_0, AMDSMI_TEMP_MAX, temperature_samples_.hbm_0_temperature_max_);
        query_fixed_temperature(AMDSMI_TEMPERATURE_TYPE_HBM_1, AMDSMI_TEMP_MIN, temperature_samples_.hbm_1_temperature_min_);
        query_fixed_temperature(AMDSMI_TEMPERATURE_TYPE_HBM_1, AMDSMI_TEMP_MAX, temperature_samples_.hbm_1_temperature_max_);
        query_fixed_temperature(AMDSMI_TEMPERATURE_TYPE_HBM_2, AMDSMI_TEMP_MIN, temperature_samples_.hbm_2_temperature_min_);
        query_fixed_temperature(AMDSMI_TEMPERATURE_TYPE_HBM_2, AMDSMI_TEMP_MAX, temperature_samples_.hbm_2_temperature_max_);
        query_fixed_temperature(AMDSMI_TEMPERATURE_TYPE_HBM_3, AMDSMI_TEMP_MIN, temperature_samples_.hbm_3_temperature_min_);
        query_fixed_temperature(AMDSMI_TEMPERATURE_TYPE_HBM_3, AMDSMI_TEMP_MAX, temperature_samples_.hbm_3_temperature_max_);

        // queried samples -> retrieved every iteration if available
        const auto query_temperature = [handle](const amdsmi_temperature_type_t sensor, std::optional<std::vector<double>> &target) {
            std::int64_t value{};
            if (amdsmi_get_temp_metric(handle, sensor, AMDSMI_TEMP_CURRENT, &value) == AMDSMI_STATUS_SUCCESS) {
                target = std::vector<double>{ static_cast<double>(value) };
            }
        };
        query_temperature(AMDSMI_TEMPERATURE_TYPE_EDGE, temperature_samples_.temperature_);
        query_temperature(AMDSMI_TEMPERATURE_TYPE_HOTSPOT, temperature_samples_.hotspot_temperature_);
        query_temperature(AMDSMI_TEMPERATURE_TYPE_VRAM, temperature_samples_.memory_temperature_);
        query_temperature(AMDSMI_TEMPERATURE_TYPE_HBM_0, temperature_samples_.hbm_0_temperature_);
        query_temperature(AMDSMI_TEMPERATURE_TYPE_HBM_1, temperature_samples_.hbm_1_temperature_);
        query_temperature(AMDSMI_TEMPERATURE_TYPE_HBM_2, temperature_samples_.hbm_2_temperature_);
        query_temperature(AMDSMI_TEMPERATURE_TYPE_HBM_3, temperature_samples_.hbm_3_temperature_);
    }

    //
    // loop until stop_sampling() is called
    //

    while (!this->has_sampling_stopped()) {
        // only sample values if the sampler currently isn't paused
        if (this->is_sampling()) {
            // add current time point
            this->add_time_point(std::chrono::steady_clock::now());

            // retrieve general samples
            if (this->sample_category_enabled(sample_category::general)) {
                if (general_samples_.performance_level_.has_value()) {
                    amdsmi_dev_perf_level_t pstate{};
                    HWS_AMD_SMI_ERROR_CHECK(amdsmi_get_gpu_perf_level(handle, &pstate))
                    general_samples_.performance_level_->push_back(detail::performance_level_to_string(pstate));
                }

                if (general_samples_.compute_utilization_.has_value()) {
                    decltype(general_samples_.compute_utilization_)::value_type::value_type value{};
                    HWS_AMD_SMI_ERROR_CHECK(amdsmi_get_gpu_busy_percent(handle, &value))
                    general_samples_.compute_utilization_->push_back(value);
                }

                if (general_samples_.memory_utilization_.has_value()) {
                    amdsmi_engine_usage_t engine_usage{};
                    HWS_AMD_SMI_ERROR_CHECK(amdsmi_get_gpu_activity(handle, &engine_usage))
                    general_samples_.memory_utilization_->push_back(engine_usage.umc_activity);
                }
            }

            // retrieve clock related samples
            if (this->sample_category_enabled(sample_category::clock)) {
                if (clock_samples_.clock_frequency_.has_value()) {
                    amdsmi_frequencies_t frequency_info{};
                    HWS_AMD_SMI_ERROR_CHECK(amdsmi_get_clk_freq(handle, AMDSMI_CLK_TYPE_SYS, &frequency_info))
                    if (frequency_info.current < AMDSMI_MAX_NUM_FREQUENCIES) {
                        clock_samples_.clock_frequency_->push_back(static_cast<decltype(clock_samples_.clock_frequency_)::value_type::value_type>(frequency_info.frequency[frequency_info.current]) / 1000'000.0);
                    } else {
                        // the current index is (somehow) wrong
                        clock_samples_.clock_frequency_->push_back(0);
                    }
                }

                if (clock_samples_.socket_clock_frequency_.has_value()) {
                    amdsmi_frequencies_t frequency_info{};
                    HWS_AMD_SMI_ERROR_CHECK(amdsmi_get_clk_freq(handle, AMDSMI_CLK_TYPE_SOC, &frequency_info))
                    if (frequency_info.current < AMDSMI_MAX_NUM_FREQUENCIES) {
                        clock_samples_.socket_clock_frequency_->push_back(static_cast<decltype(clock_samples_.socket_clock_frequency_)::value_type::value_type>(frequency_info.frequency[frequency_info.current]) / 1000'000.0);
                    } else {
                        // the current index is (somehow) wrong
                        clock_samples_.socket_clock_frequency_->push_back(0);
                    }
                }

                if (clock_samples_.memory_clock_frequency_.has_value()) {
                    amdsmi_frequencies_t frequency_info{};
                    HWS_AMD_SMI_ERROR_CHECK(amdsmi_get_clk_freq(handle, AMDSMI_CLK_TYPE_MEM, &frequency_info))
                    if (frequency_info.current < AMDSMI_MAX_NUM_FREQUENCIES) {
                        clock_samples_.memory_clock_frequency_->push_back(static_cast<decltype(clock_samples_.memory_clock_frequency_)::value_type::value_type>(frequency_info.frequency[frequency_info.current]) / 1000'000.0);
                    } else {
                        // the current index is (somehow) wrong
                        clock_samples_.memory_clock_frequency_->push_back(0);
                    }
                }

                if (clock_samples_.overdrive_level_.has_value()) {
                    decltype(clock_samples_.overdrive_level_)::value_type::value_type value{};
                    HWS_AMD_SMI_ERROR_CHECK(amdsmi_get_gpu_overdrive_level(handle, &value))
                    clock_samples_.overdrive_level_->push_back(value);
                }

                if (clock_samples_.memory_overdrive_level_.has_value()) {
                    decltype(clock_samples_.memory_overdrive_level_)::value_type::value_type value{};
                    HWS_AMD_SMI_ERROR_CHECK(amdsmi_get_gpu_mem_overdrive_level(handle, &value))
                    clock_samples_.memory_overdrive_level_->push_back(value);
                }
            }

            // retrieve power related samples
            if (this->sample_category_enabled(sample_category::power)) {
                if (power_samples_.power_usage_.has_value()) {
                    amdsmi_power_info_t power_info{};
                    HWS_AMD_SMI_ERROR_CHECK(amdsmi_get_power_info(handle, &power_info))
                    const std::uint32_t value = use_current_socket_power ? power_info.current_socket_power : power_info.average_socket_power;
                    power_samples_.power_usage_->push_back(static_cast<decltype(power_samples_.power_usage_)::value_type::value_type>(value));
                }

                if (power_samples_.power_total_energy_consumption_.has_value()) {
                    [[maybe_unused]] std::uint64_t timestamp{};
                    float resolution{};
                    std::uint64_t value{};
                    if (amdsmi_get_energy_count(handle, &value, &resolution, &timestamp) == AMDSMI_STATUS_SUCCESS) {
                        const auto scaled_value = static_cast<decltype(power_samples_.power_total_energy_consumption_)::value_type::value_type>(value) * static_cast<decltype(power_samples_.power_total_energy_consumption_)::value_type::value_type>(resolution);
                        power_samples_.power_total_energy_consumption_->push_back((scaled_value / 1000'000.0) - initial_total_power_consumption);
                    } else if (power_samples_.power_usage_.has_value()) {
                        // if the total energy consumption cannot be retrieved, but the current power draw, approximate it
                        const std::size_t num_time_points = this->sampling_time_points().size();
                        const auto time_difference = std::chrono::duration<double>(this->sampling_time_points()[num_time_points - 1] - this->sampling_time_points()[num_time_points - 2]).count();
                        const auto current = power_samples_.power_usage_->back() * time_difference;
                        power_samples_.power_total_energy_consumption_->push_back(power_samples_.power_total_energy_consumption_->back() + current);
                    }
                }

                if (power_samples_.power_profile_.has_value()) {
                    amdsmi_power_profile_status_t power_profile{};
                    HWS_AMD_SMI_ERROR_CHECK(amdsmi_get_gpu_power_profile_presets(handle, std::uint32_t{ 0 }, &power_profile))
                    power_samples_.power_profile_->push_back(power_profile_to_string(power_profile.current));
                }
            }

            // retrieve memory related samples
            if (this->sample_category_enabled(sample_category::memory)) {
                if (memory_samples_.memory_used_.has_value()) {
                    decltype(memory_samples_.memory_used_)::value_type::value_type value{};
                    HWS_AMD_SMI_ERROR_CHECK(amdsmi_get_gpu_memory_usage(handle, AMDSMI_MEM_TYPE_VRAM, &value))
                    memory_samples_.memory_used_->push_back(value);
                    if (memory_samples_.memory_free_.has_value()) {
                        memory_samples_.memory_free_->push_back(memory_samples_.memory_total_.value() - value);
                    }
                }

                if (memory_samples_.pcie_link_transfer_rate_.has_value() && memory_samples_.num_pcie_lanes_.has_value()) {
                    amdsmi_pcie_bandwidth_t bandwidth_info{};
                    HWS_AMD_SMI_ERROR_CHECK(amdsmi_get_gpu_pci_bandwidth(handle, &bandwidth_info))
                    if (bandwidth_info.transfer_rate.current < AMDSMI_MAX_NUM_FREQUENCIES) {
                        memory_samples_.pcie_link_transfer_rate_->push_back(bandwidth_info.transfer_rate.frequency[bandwidth_info.transfer_rate.current] / 1'000'000);
                        memory_samples_.num_pcie_lanes_->push_back(bandwidth_info.lanes[bandwidth_info.transfer_rate.current]);
                    } else {
                        // the current index is (somehow) wrong
                        memory_samples_.pcie_link_transfer_rate_->push_back(0);
                        memory_samples_.num_pcie_lanes_->push_back(0);
                    }
                }
            }

            // retrieve temperature related samples
            if (this->sample_category_enabled(sample_category::temperature)) {
                if (temperature_samples_.fan_speed_percentage_.has_value()) {
                    std::int64_t value{};
                    HWS_AMD_SMI_ERROR_CHECK(amdsmi_get_gpu_fan_speed(handle, std::uint32_t{ 0 }, &value))
                    temperature_samples_.fan_speed_percentage_->push_back(static_cast<decltype(temperature_samples_.fan_speed_percentage_)::value_type::value_type>(value) / static_cast<decltype(temperature_samples_.fan_speed_percentage_)::value_type::value_type>(AMDSMI_MAX_FAN_SPEED));
                }

                // the temperatures are reported in °C
                const auto sample_temperature = [handle](const amdsmi_temperature_type_t sensor, std::optional<std::vector<double>> &target) {
                    if (target.has_value()) {
                        std::int64_t value{};
                        HWS_AMD_SMI_ERROR_CHECK(amdsmi_get_temp_metric(handle, sensor, AMDSMI_TEMP_CURRENT, &value))
                        target->push_back(static_cast<double>(value));
                    }
                };
                sample_temperature(AMDSMI_TEMPERATURE_TYPE_EDGE, temperature_samples_.temperature_);
                sample_temperature(AMDSMI_TEMPERATURE_TYPE_VRAM, temperature_samples_.memory_temperature_);
                sample_temperature(AMDSMI_TEMPERATURE_TYPE_HOTSPOT, temperature_samples_.hotspot_temperature_);
                sample_temperature(AMDSMI_TEMPERATURE_TYPE_HBM_0, temperature_samples_.hbm_0_temperature_);
                sample_temperature(AMDSMI_TEMPERATURE_TYPE_HBM_1, temperature_samples_.hbm_1_temperature_);
                sample_temperature(AMDSMI_TEMPERATURE_TYPE_HBM_2, temperature_samples_.hbm_2_temperature_);
                sample_temperature(AMDSMI_TEMPERATURE_TYPE_HBM_3, temperature_samples_.hbm_3_temperature_);
            }
        }

        // wait for the sampling interval to pass to retrieve the next sample
        std::this_thread::sleep_for(this->sampling_interval());
    }
}

std::string gpu_amd_hardware_sampler::device_identification() const {
    return fmt::format("gpu_amd_device_{}", device_id_);
}

std::string gpu_amd_hardware_sampler::pci_bus_id() const {
    amdsmi_bdf_t bdf{};
    HWS_AMD_SMI_ERROR_CHECK(amdsmi_get_gpu_device_bdf(processor_handle_, &bdf))
    return bdf_to_pci_bus_id(bdf);
}

std::string gpu_amd_hardware_sampler::samples_only_as_yaml_string() const {
    // check whether it's safe to generate the YAML entry
    if (this->is_sampling()) {
        throw std::runtime_error{ "Can't create the final YAML entry if the hardware sampler is still running!" };
    }

    return fmt::format("{}{}"
                       "{}{}"
                       "{}{}"
                       "{}{}"
                       "{}",
                       general_samples_.generate_yaml_string(),
                       general_samples_.has_samples() ? "\n" : "",
                       clock_samples_.generate_yaml_string(),
                       clock_samples_.has_samples() ? "\n" : "",
                       power_samples_.generate_yaml_string(),
                       power_samples_.has_samples() ? "\n" : "",
                       memory_samples_.generate_yaml_string(),
                       memory_samples_.has_samples() ? "\n" : "",
                       temperature_samples_.generate_yaml_string());
}

std::ostream &operator<<(std::ostream &out, const gpu_amd_hardware_sampler &sampler) {
    if (sampler.is_sampling()) {
        out.setstate(std::ios_base::failbit);
        return out;
    } else {
        return out << fmt::format("sampling interval: {}\n"
                                  "time points: [{}]\n\n"
                                  "general samples:\n{}\n\n"
                                  "clock samples:\n{}\n\n"
                                  "power samples:\n{}\n\n"
                                  "memory samples:\n{}\n\n"
                                  "temperature samples:\n{}",
                                  sampler.sampling_interval(),
                                  fmt::join(detail::time_points_to_epoch(sampler.sampling_time_points()), ", "),
                                  sampler.general_samples(),
                                  sampler.clock_samples(),
                                  sampler.power_samples(),
                                  sampler.memory_samples(),
                                  sampler.temperature_samples());
    }
}

}  // namespace hws
