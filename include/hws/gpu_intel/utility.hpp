/**
 * @file
 * @author Marcel Breyer
 * @copyright 2024-today All Rights Reserved
 * @license This file is released under the MIT license.
 *          See the LICENSE.md file in the project root for full license information.
 *
 * @brief Implements utility functionality for the Intel GPU sampler.
 */

#ifndef HWS_GPU_INTEL_UTILITY_HPP_
#define HWS_GPU_INTEL_UTILITY_HPP_
#pragma once

#include "fmt/format.h"          // fmt::format
#include "level_zero/ze_api.h"   // Level Zero runtime functions
#include "level_zero/zes_api.h"  // Level Zero runtime functions

#include <cstddef>     // std::size_t
#include <cstdint>     // std::uint32_t
#include <optional>     // std::optional
#include <stdexcept>    // std::runtime_error
#include <string>       // std::string
#include <string_view>  // std::string_view
#include <vector>       // std::vector

#if defined(HWS_MPI_SUPPORT_ENABLED)
    #include "hws/visible_gpu_device.hpp"  // hws::detail::visible_gpu_device
#endif

namespace hws::detail {

/**
 * @brief Given the Level Zero API error @p errc, returns a useful error string.
 * @param[in] errc the Level Zero API error code
 * @return the error string (`[[nodiscard]]`)
 */
[[nodiscard]] std::string_view to_result_string(ze_result_t errc);

/**
 * @def HWS_LEVEL_ZERO_ERROR_CHECK
 * @brief Defines the `HWS_LEVEL_ZERO_ERROR_CHECK` macro if `HWS_ERROR_CHECKS_ENABLED` is defined, does nothing otherwise.
 * @details Throws an exception if a Level Zero call returns with an error. Additionally outputs a more concrete custom error string.
 */
#if defined(HWS_ERROR_CHECKS_ENABLED)
    #define HWS_LEVEL_ZERO_ERROR_CHECK(level_zero_func)                                                                                                           \
        {                                                                                                                                                         \
            const ze_result_t errc = level_zero_func;                                                                                                             \
            if (errc != ZE_RESULT_SUCCESS) {                                                                                                                      \
                throw std::runtime_error{ fmt::format("Error in Level Zero function call \"{}\": {}", #level_zero_func, ::hws::detail::to_result_string(errc)) }; \
            }                                                                                                                                                     \
        }
#else
    #define HWS_LEVEL_ZERO_ERROR_CHECK(level_zero_func) level_zero_func;
#endif

/**
 * @brief Convert the @p flags to a vector of strings.
 * @param[in] flags the flags to convert to strings
 * @return a vector containing all flags as strings (`[[nodiscard]]`)
 */
[[nodiscard]] std::vector<std::string> property_flags_to_vector(ze_device_property_flags_t flags);

/**
 * @brief Convert the throttle reason bitmask to a string representation. If the provided bitmask represents multiple reasons, they are split using "|".
 * @param[in] reasons the bitmask to convert to a string
 * @return all throttle reasons (`[[nodiscard]]`)
 */
[[nodiscard]] std::string throttle_reason_to_string(zes_freq_throttle_reason_flags_t reasons);

/**
 * @brief Convert a Level Zero memory type to a string representation.
 * @param[in] mem_type the Level Zero memory type
 * @return the string representation (`[[nodiscard]]`)
 */
[[nodiscard]] std::string memory_module_to_name(zes_mem_type_t mem_type);

/**
 * @brief Convert a Level Zero memory location to a string representation.
 * @param[in] mem_loc the Level Zero memory location
 * @return the string representation (`[[nodiscard]]`)
 */
[[nodiscard]] std::string memory_location_to_name(zes_mem_loc_t mem_loc);

/**
 * @brief Initialize Level Zero and return the (single) GPU driver handle. In contrast to `HWS_LEVEL_ZERO_ERROR_CHECK`, the result of
 *        `zeInit`, `zeDriverGet` is **always** checked (independent of `HWS_ERROR_CHECKS_ENABLED`).
 * @details If Level Zero can't be initialized (e.g., broken driver/kernel state, `ZE_RESULT_ERROR_UNINITIALIZED`) or no GPU driver exists, a warning
 *          is printed to `std::cerr` (only for errors) and `std::nullopt` is returned, so that callers can skip the Intel backend instead of crashing.
 * @throws std::runtime_error if more than one GPU driver has been found
 * @return the GPU driver handle or `std::nullopt` if Level Zero is unusable (`[[nodiscard]]`)
 */
[[nodiscard]] std::optional<ze_driver_handle_t> get_gpu_driver();

/**
 * @brief Initialize Level Zero Sysman via `zesInit`, if available.
 * @details Level Zero loaders >= 1.19 require `zesInit` (and Sysman specific device handles) for all `zes*` calls. The function is looked up
 *          at runtime (`dlsym`) such that binaries built against newer Level Zero headers still work with older loaders that don't export `zesInit`.
 *          Must be called after `zeInit`. A failing `zesInit` only results in a warning.
 * @return `true` if Sysman has been initialized via `zesInit`, `false` otherwise (old loader/headers or failure)
 */
bool init_sysman();

/**
 * @brief Get the Sysman device handle (`zes_device_handle_t`) matching the core device handle @p core_device.
 * @details If Sysman has been initialized via init_sysman(), the handle is looked up using `zesDriverGet`/`zesDeviceGet` and matched by UUID (falling back to
 *          the index @p device_id with a warning). Otherwise (old loader/headers), the core handle is reused, which is the behavior of older Level Zero versions.
 * @param[in] core_device the core Level Zero device handle
 * @param[in] device_id the index of the device
 * @return the Sysman device handle (`[[nodiscard]]`)
 */
[[nodiscard]] zes_device_handle_t get_sysman_device(ze_device_handle_t core_device, std::size_t device_id);

/**
 * @brief Get the number of visible Intel GPU devices. Returns 0 (after a warning) if Level Zero is unusable, see get_gpu_driver().
 * @return the number of visible Intel GPU devices (`[[nodiscard]]`)
 */
[[nodiscard]] std::uint32_t get_gpu_device_count();

#if defined(HWS_MPI_SUPPORT_ENABLED)

/**
 * @brief creates a list of all visible Intel GPU devices
 *
 * @return a vector of all visible Intel GPU devices on the local node, each with its local index and physical ID
 */
[[nodiscard]] std::vector<visible_gpu_device> enumerate_local_intel_devices();

#endif

}  // namespace hws::detail

#endif  // HWS_GPU_INTEL_UTILITY_HPP_
