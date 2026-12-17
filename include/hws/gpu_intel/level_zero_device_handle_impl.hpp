/**
 * @file
 * @author Marcel Breyer
 * @copyright 2024-today All Rights Reserved
 * @license This file is released under the MIT license.
 *          See the LICENSE.md file in the project root for full license information.
 *
 * @brief Implements a pImpl class for a Level Zero device handle.
 */

#ifndef HWS_GPU_INTEL_LEVEL_ZERO_DEVICE_HANDLE_IMPL_HPP_
#define HWS_GPU_INTEL_LEVEL_ZERO_DEVICE_HANDLE_IMPL_HPP_
#pragma once

#include "hws/gpu_intel/level_zero_device_handle.hpp"  // hws::detail::level_zero_device_handle
#include "hws/gpu_intel/utility.hpp"                   // HWS_LEVEL_ZERO_ERROR_CHECK

#include "fmt/format.h"         // fmt::format
#include "level_zero/ze_api.h"   // Level Zero runtime functions
#include "level_zero/zes_api.h"  // Level Zero Sysman runtime functions

#include <cstddef>    // std::size_t
#include <cstdint>    // std::uint32_t
#include <cstring>    // std::memcmp
#include <iostream>   // std::cerr, std::endl
#include <memory>     // std::make_shared
#include <stdexcept>  // std::runtime_error
#include <vector>     // std::vector

namespace hws::detail {

/**
 * @brief The PImpl implementation struct encapsulating a ze_driver_handle_t and ze_device_handle_t.
 */
struct level_zero_device_handle::level_zero_device_handle_impl {
  public:
    /**
     * @brief Get the ze_driver_handle_t and ze_device_handle_t for the device with ID @p device_id.
     * @param[in] device_id the device to get the handle for
     */
    explicit level_zero_device_handle_impl(const std::size_t device_id) {
        // discover the number of drivers
        std::uint32_t driver_count{ 0 };
        HWS_LEVEL_ZERO_ERROR_CHECK(zeDriverGet(&driver_count, nullptr))

        // check if only the single GPU driver has been found
        if (driver_count > 1) {
            throw std::runtime_error{ fmt::format("Found too many GPU drivers ({})!", driver_count) };
        }

        // get the GPU driver
        HWS_LEVEL_ZERO_ERROR_CHECK(zeDriverGet(&driver_count, &driver))

        // get all GPUs for the current driver
        std::uint32_t device_count{ 0 };
        HWS_LEVEL_ZERO_ERROR_CHECK(zeDeviceGet(driver, &device_count, nullptr))

        // check if enough GPUs have been found
        if (device_count <= device_id) {
            throw std::runtime_error{ fmt::format("Found only {} GPUs, but GPU with ID {} was requested!", device_count, device_id) };
        }

        // get the GPUs
        std::vector<ze_device_handle_t> all_devices(device_count);
        HWS_LEVEL_ZERO_ERROR_CHECK(zeDeviceGet(driver, &device_count, all_devices.data()))

        // save the requested device
        device = all_devices[device_id];

        // fallback for old loaders / headers without zesInit / failing zesInit: use the core handle for Sysman calls
        sysman_device = reinterpret_cast<zes_device_handle_t>(device);
#if defined(HWS_HAS_ZES_INIT)
        // get the matching Sysman device handle; since loader 1.19 the core handle can't be used for zes* calls
        // (they return ZE_RESULT_ERROR_UNINITIALIZED), instead zesDriverGet/zesDeviceGet must be used after zesInit
        std::uint32_t zes_driver_count{ 0 };
        if (zesDriverGet(&zes_driver_count, nullptr) == ZE_RESULT_SUCCESS && zes_driver_count > 0) {
            std::vector<zes_driver_handle_t> zes_drivers(zes_driver_count);
            if (zesDriverGet(&zes_driver_count, zes_drivers.data()) == ZE_RESULT_SUCCESS) {
                ze_device_properties_t core_prop{};
                core_prop.stype = ZE_STRUCTURE_TYPE_DEVICE_PROPERTIES;
                const bool have_core_prop = zeDeviceGetProperties(device, &core_prop) == ZE_RESULT_SUCCESS;
                for (zes_driver_handle_t zes_driver : zes_drivers) {
                    std::uint32_t zes_device_count{ 0 };
                    if (zesDeviceGet(zes_driver, &zes_device_count, nullptr) != ZE_RESULT_SUCCESS || zes_device_count == 0) {
                        continue;
                    }
                    std::vector<zes_device_handle_t> zes_devices(zes_device_count);
                    if (zesDeviceGet(zes_driver, &zes_device_count, zes_devices.data()) != ZE_RESULT_SUCCESS) {
                        continue;
                    }
                    // prefer matching by UUID, fall back to the same index
                    bool found{ false };
                    for (zes_device_handle_t zes_dev : zes_devices) {
                        zes_device_properties_t zes_prop{};
                        zes_prop.stype = ZES_STRUCTURE_TYPE_DEVICE_PROPERTIES;
                        if (have_core_prop && zesDeviceGetProperties(zes_dev, &zes_prop) == ZE_RESULT_SUCCESS
                            && std::memcmp(zes_prop.core.uuid.id, core_prop.uuid.id, ZE_MAX_DEVICE_UUID_SIZE) == 0) {
                            sysman_device = zes_dev;
                            found = true;
                            break;
                        }
                    }
                    if (!found && device_id < zes_devices.size()) {
                        if (zes_devices.size() > 1) {
                            std::cerr << fmt::format("Warning: Couldn't match the Sysman handle of GPU {} by UUID; falling back to the Sysman device with the same index.", device_id) << std::endl;
                        }
                        sysman_device = zes_devices[device_id];
                    }
                    break;
                }
            }
        }
#endif
    }

    /// The wrapped Level Zero driver handle.
    ze_driver_handle_t driver{};
    /// The wrapped Level Zero device handle.
    ze_device_handle_t device{};
    /// The wrapped Level Zero Sysman device handle (used for all zes* calls).
    zes_device_handle_t sysman_device{};
};

inline level_zero_device_handle::level_zero_device_handle(const std::size_t device_id) :
    impl{ std::make_shared<level_zero_device_handle_impl>(device_id) } { }

}  // namespace hws::detail

#endif  // HWS_GPU_INTEL_LEVEL_ZERO_DEVICE_HANDLE_IMPL_HPP_
