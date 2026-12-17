/**
 * @author Alexander Van Craen
 * @copyright 2024-today All Rights Reserved
 * @license This file is released under the MIT license.
 *          See the LICENSE.md file in the project root for full license information.
 *
 * @brief Regression test: a failing Level Zero initialization (no Intel GPU, broken driver/kernel state, ...) must
 *        never crash hws::system_hardware_sampler; the Intel backend is skipped instead.
 * @details Previously, zeInit/zeDriverGet were unchecked unless HWS_ENABLE_ERROR_CHECKS was ON, so a failing zeInit
 *          left a null driver handle and zeDeviceGet segfaulted. This test passes both on machines with a working
 *          Intel GPU and on machines where Level Zero can't be initialized.
 */

#include "hws/core.hpp"

#include <chrono>     // std::chrono::milliseconds
#include <exception>  // std::exception
#include <iostream>   // std::cout, std::cerr
#include <string>     // std::string
#include <thread>     // std::this_thread::sleep_for

int main() {
    try {
        hws::system_hardware_sampler sampler{ std::chrono::milliseconds{ 100 } };
        std::cout << "  ok:     system_hardware_sampler constructed without crashing\n";
    } catch (const std::exception &e) {
        std::cerr << "  FAILED: unexpected exception: " << e.what() << "\n";
        return 1;
    }

#if defined(HWS_FOR_INTEL_GPUS_ENABLED)
    // if an Intel GPU is usable, the Sysman (zes*) based sections must be present, not only "general"
    // (regression test: without zesInit() newer Level Zero loaders return ZE_RESULT_ERROR_UNINITIALIZED for all zes* calls)
    try {
        hws::gpu_intel_hardware_sampler gpu_sampler{ std::chrono::milliseconds{ 100 } };
        gpu_sampler.start_sampling();
        std::this_thread::sleep_for(std::chrono::milliseconds{ 500 });
        gpu_sampler.stop_sampling();
        const std::string yaml = gpu_sampler.as_yaml_string();
        const bool has_sysman_section = yaml.find("\nclock:") != std::string::npos || yaml.find("\npower:") != std::string::npos
                                        || yaml.find("\nmemory:") != std::string::npos || yaml.find("\ntemperature:") != std::string::npos;
        if (!has_sysman_section) {
            std::cerr << "  FAILED: Intel GPU found, but the YAML only contains the general section (Sysman unavailable)\n";
            return 1;
        }
        std::cout << "  ok:     Intel GPU sampler provides Sysman sections\n";
    } catch (const std::exception &e) {
        // no (usable) Intel GPU, e.g. in CI: nothing to check
        std::cout << "  skip:   no usable Intel GPU (" << e.what() << ")\n";
    }
#endif
    return 0;
}
