/**
 * @author Tim Thüring
 * @copyright 2024-today All Rights Reserved
 * @license This file is released under the MIT license.
 *          See the LICENSE.md file in the project root for full license information.
 *
 * @brief Simple sanity checks for the AMD GPU sampler, independent of the used library (AMD SMI or ROCm SMI).
 * @details Samples the first AMD GPU for about one second and checks that the core samples are present and lie in a
 *          plausible range. The ranges are deliberately wide: they are meant to catch unit mix-ups between AMD SMI
 *          and ROCm SMI (e.g., W vs. µW, °C vs. m°C, or MHz vs. Hz), not to validate exact values. Returns 77 (skipped)
 *          if no AMD GPU sampler can be constructed on the current machine.
 */

#include "hws/core.hpp"

#include <chrono>     // std::chrono::milliseconds
#include <cstddef>    // std::size_t
#include <exception>  // std::exception
#include <iostream>   // std::cout, std::cerr
#include <memory>     // std::unique_ptr, std::make_unique
#include <optional>   // std::optional
#include <string>     // std::string
#include <thread>     // std::this_thread::sleep_for
#include <vector>     // std::vector

namespace {

int g_failures = 0;

void check(bool condition, const std::string &description) {
    if (condition) {
        std::cout << "  ok:     " << description << "\n";
    } else {
        std::cerr << "  FAILED: " << description << "\n";
        ++g_failures;
    }
}

// check that the fixed sample is present and lies in [min, max]
template <typename T>
void check_fixed(const std::optional<T> &sample, const double min, const double max, const std::string &name) {
    check(sample.has_value(), name + " is present");
    if (sample.has_value()) {
        const auto value = static_cast<double>(sample.value());
        check(min <= value && value <= max, name + " = " + std::to_string(value) + " is in [" + std::to_string(min) + ", " + std::to_string(max) + "]");
    }
}

// check that the sampled values are present, have one value per time point, and all lie in [min, max]
template <typename T>
void check_sampled(const std::optional<std::vector<T>> &samples, const std::size_t num_time_points, const double min, const double max, const std::string &name) {
    check(samples.has_value(), name + " is present");
    if (samples.has_value()) {
        check(samples->size() == num_time_points, name + " has one value per time point (" + std::to_string(samples->size()) + " vs. " + std::to_string(num_time_points) + ")");
        bool in_range = true;
        for (const T &value : samples.value()) {
            in_range = in_range && min <= static_cast<double>(value) && static_cast<double>(value) <= max;
        }
        check(in_range, name + " values are in [" + std::to_string(min) + ", " + std::to_string(max) + "]");
    }
}

}  // namespace

int main() {
#if defined(HWS_FOR_AMD_GPUS_VIA_AMD_SMI)
    std::cout << "AMD GPU sampling via AMD SMI\n";
#else
    std::cout << "AMD GPU sampling via ROCm SMI\n";
#endif

    std::unique_ptr<hws::gpu_amd_hardware_sampler> sampler{};
    try {
        sampler = std::make_unique<hws::gpu_amd_hardware_sampler>(std::size_t{ 0 }, std::chrono::milliseconds{ 100 });
    } catch (const std::exception &e) {
        std::cout << "  skipped: couldn't construct an AMD GPU sampler: " << e.what() << "\n";
        return 77;
    }

    sampler->start_sampling();
    std::this_thread::sleep_for(std::chrono::milliseconds{ 1000 });
    sampler->stop_sampling();

    const std::size_t num_time_points = sampler->sampling_time_points().size();
    std::cout << "sampled device " << sampler->device_identification() << " (PCI bus ID " << sampler->pci_bus_id() << ") with " << num_time_points << " time points\n";
    check(num_time_points > 1, "more than one time point was sampled");

    // general samples
    std::cout << "general samples\n";
    const auto &general = sampler->general_samples();
    check(general.get_name().has_value() && !general.get_name()->empty(), "name is present and not empty");
    check(general.get_architecture().has_value() && !general.get_architecture()->empty(), "architecture is present and not empty");
    check_sampled(general.get_compute_utilization(), num_time_points, 0.0, 100.0, "compute_utilization [%]");

    // clock samples (catches MHz vs. Hz)
    std::cout << "clock samples\n";
    const auto &clock = sampler->clock_samples();
    check_fixed(clock.get_clock_frequency_max(), 1.0, 10'000.0, "clock_frequency_max [MHz]");
    check_sampled(clock.get_clock_frequency(), num_time_points, 0.0, 10'000.0, "clock_frequency [MHz]");

    // power samples (catches W vs. µW and J vs. µJ)
    std::cout << "power samples\n";
    const auto &power = sampler->power_samples();
    check_sampled(power.get_power_usage(), num_time_points, 0.0, 5'000.0, "power_usage [W]");
    // at most 5 kW over the (generously rounded up) sampling duration of 5 s
    check_sampled(power.get_power_total_energy_consumption(), num_time_points, 0.0, 25'000.0, "power_total_energy_consumption [J]");
    if (power.get_power_total_energy_consumption().has_value()) {
        const std::vector<double> &energy = power.get_power_total_energy_consumption().value();
        bool non_decreasing = true;
        for (std::size_t i = 1; i < energy.size(); ++i) {
            non_decreasing = non_decreasing && energy[i - 1] <= energy[i];
        }
        check(non_decreasing, "power_total_energy_consumption is non-decreasing");
    }

    // memory samples
    std::cout << "memory samples\n";
    const auto &memory = sampler->memory_samples();
    check(memory.get_memory_total().has_value() && memory.get_memory_total().value() > 0, "memory_total is present and greater than 0");
    check(memory.get_memory_used().has_value(), "memory_used is present");
    if (memory.get_memory_total().has_value() && memory.get_memory_used().has_value()) {
        bool used_le_total = true;
        for (const auto value : memory.get_memory_used().value()) {
            used_le_total = used_le_total && value <= memory.get_memory_total().value();
        }
        check(used_le_total, "memory_used is at most memory_total");
    }

    // temperature samples (catches °C vs. m°C)
    std::cout << "temperature samples\n";
    const auto &temperature = sampler->temperature_samples();
    check_sampled(temperature.get_temperature(), num_time_points, 0.0, 150.0, "temperature [°C]");
    if (temperature.get_hotspot_temperature().has_value()) {
        check_sampled(temperature.get_hotspot_temperature(), num_time_points, 0.0, 150.0, "hotspot_temperature [°C]");
    }

    // output
    std::cout << "output\n";
    check(!sampler->samples_only_as_yaml_string().empty(), "YAML output is not empty");

    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "all checks passed\n";
    return 0;
}
