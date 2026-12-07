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
