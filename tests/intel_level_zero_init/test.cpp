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

int main() {
    try {
        hws::system_hardware_sampler sampler{ std::chrono::milliseconds{ 100 } };
        std::cout << "  ok:     system_hardware_sampler constructed without crashing\n";
    } catch (const std::exception &e) {
        std::cerr << "  FAILED: unexpected exception: " << e.what() << "\n";
        return 1;
    }
    return 0;
}
