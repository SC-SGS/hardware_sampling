/**
 * @author Marcel Breyer
 * @copyright 2024-today All Rights Reserved
 * @license This file is released under the MIT license.
 *          See the LICENSE.md file in the project root for full license information.
 */

#include "hws/gpu_intel/utility.hpp"

#include "fmt/format.h"          // fmt::format
#include "fmt/ranges.h"          // fmt::join
#include "level_zero/ze_api.h"   // Level Zero runtime functions
#include "level_zero/zes_api.h"  // Level Zero runtime functions

#include <atomic>       // std::atomic
#include <cstddef>      // std::size_t
#include <cstdint>      // std::uint32_t
#include <cstdio>       // snprintf
#include <cstring>      // std::memcmp
#include <iostream>     // std::cerr, std::endl
#include <optional>     // std::optional, std::nullopt
#include <stdexcept>    // std::runtime_error
#include <string>       // std::string
#include <string_view>  // std::string_view
#include <vector>       // std::vector

#if defined(HWS_HAS_ZES_INIT)
    #include <dlfcn.h>  // dlsym, RTLD_DEFAULT
#endif

#if defined(HWS_MPI_SUPPORT_ENABLED) && defined(HWS_FOR_INTEL_GPUS_ENABLED)
    #include "hws/visible_gpu_device.hpp"  // hws::detail::visible_gpu_device, hws::detail::device_backend_kind
#endif

namespace hws::detail {

#if defined(HWS_HAS_ZES_INIT)
namespace {

// the Sysman functions are resolved at runtime: referencing them directly would add undefined symbols that make loading fail with older loaders
using zes_init_fn = ze_result_t (*)(zes_init_flags_t);
using zes_driver_get_fn = ze_result_t (*)(std::uint32_t *, zes_driver_handle_t *);
using zes_device_get_fn = ze_result_t (*)(zes_driver_handle_t, std::uint32_t *, zes_device_handle_t *);

template <typename Fn>
Fn lookup_loader_function(const char *name) {
    return reinterpret_cast<Fn>(dlsym(RTLD_DEFAULT, name));
}

/// `true` if zesInit succeeded, i.e., Sysman specific device handles must be used.
std::atomic<bool> sysman_initialized{ false };

}  // namespace
#endif

bool init_sysman() {
#if defined(HWS_HAS_ZES_INIT)
    const zes_init_fn zes_init = lookup_loader_function<zes_init_fn>("zesInit");
    if (zes_init == nullptr) {
        // old loader: Sysman doesn't have to be initialized separately, the core device handles can be used
        return false;
    }
    if (const ze_result_t errc = zes_init(0); errc != ZE_RESULT_SUCCESS) {
        std::cerr << fmt::format("Warning: Level Zero function \"zesInit\" failed: {}. Sysman metrics (power, clocks, temperature, memory) may be unavailable.", to_result_string(errc)) << std::endl;
        return false;
    }
    sysman_initialized = true;
    return true;
#else
    return false;
#endif
}

zes_device_handle_t get_sysman_device(const ze_device_handle_t core_device, const std::size_t device_id) {
    // fallback (old loader/headers or failing zesInit): the core handle is used for Sysman calls
    zes_device_handle_t sysman_device = reinterpret_cast<zes_device_handle_t>(core_device);
#if defined(HWS_HAS_ZES_INIT)
    if (!sysman_initialized) {
        return sysman_device;
    }
    const zes_driver_get_fn zes_driver_get = lookup_loader_function<zes_driver_get_fn>("zesDriverGet");
    const zes_device_get_fn zes_device_get = lookup_loader_function<zes_device_get_fn>("zesDeviceGet");
    if (zes_driver_get == nullptr || zes_device_get == nullptr) {
        return sysman_device;
    }

    std::uint32_t zes_driver_count{ 0 };
    if (zes_driver_get(&zes_driver_count, nullptr) != ZE_RESULT_SUCCESS || zes_driver_count == 0) {
        return sysman_device;
    }
    std::vector<zes_driver_handle_t> zes_drivers(zes_driver_count);
    if (zes_driver_get(&zes_driver_count, zes_drivers.data()) != ZE_RESULT_SUCCESS) {
        return sysman_device;
    }

    ze_device_properties_t core_prop{};
    core_prop.stype = ZE_STRUCTURE_TYPE_DEVICE_PROPERTIES;
    const bool have_core_prop = zeDeviceGetProperties(core_device, &core_prop) == ZE_RESULT_SUCCESS;

    for (zes_driver_handle_t zes_driver : zes_drivers) {
        std::uint32_t zes_device_count{ 0 };
        if (zes_device_get(zes_driver, &zes_device_count, nullptr) != ZE_RESULT_SUCCESS || zes_device_count == 0) {
            continue;
        }
        std::vector<zes_device_handle_t> zes_devices(zes_device_count);
        if (zes_device_get(zes_driver, &zes_device_count, zes_devices.data()) != ZE_RESULT_SUCCESS) {
            continue;
        }
        // prefer matching by UUID, fall back to the same index
        for (zes_device_handle_t zes_dev : zes_devices) {
            zes_device_properties_t zes_prop{};
            zes_prop.stype = ZES_STRUCTURE_TYPE_DEVICE_PROPERTIES;
            if (have_core_prop && zesDeviceGetProperties(zes_dev, &zes_prop) == ZE_RESULT_SUCCESS
                && std::memcmp(zes_prop.core.uuid.id, core_prop.uuid.id, ZE_MAX_DEVICE_UUID_SIZE) == 0) {
                return zes_dev;
            }
        }
        if (device_id < zes_devices.size()) {
            if (zes_devices.size() > 1) {
                std::cerr << fmt::format("Warning: Couldn't match the Sysman handle of GPU {} by UUID; falling back to the Sysman device with the same index.", device_id) << std::endl;
            }
            return zes_devices[device_id];
        }
        break;
    }
#else
    static_cast<void>(device_id);
#endif
    return sysman_device;
}

std::optional<ze_driver_handle_t> get_gpu_driver() {
    // init level zero driver; always checked, a failing zeInit would otherwise lead to a null driver handle and a crash in zeDeviceGet
    if (const ze_result_t errc = zeInit(ZE_INIT_FLAG_GPU_ONLY); errc != ZE_RESULT_SUCCESS) {
        std::cerr << fmt::format("Warning: Level Zero initialization failed ({}), skipping Intel GPU sampling!", to_result_string(errc)) << std::endl;
        return std::nullopt;
    }

    // discover the number of drivers
    std::uint32_t driver_count{ 0 };
    if (const ze_result_t errc = zeDriverGet(&driver_count, nullptr); errc != ZE_RESULT_SUCCESS) {
        std::cerr << fmt::format("Warning: Level Zero driver discovery failed ({}), skipping Intel GPU sampling!", to_result_string(errc)) << std::endl;
        return std::nullopt;
    }
    if (driver_count == 0) {
        return std::nullopt;  // no GPU driver -> no Intel GPUs
    }

    // check if only the single GPU driver has been found
    if (driver_count > 1) {
        throw std::runtime_error{ fmt::format("Found too many GPU drivers ({})!", driver_count) };
    }

    // get the GPU driver
    ze_driver_handle_t driver{};
    if (const ze_result_t errc = zeDriverGet(&driver_count, &driver); errc != ZE_RESULT_SUCCESS || driver == nullptr) {
        std::cerr << fmt::format("Warning: Level Zero driver query failed ({}), skipping Intel GPU sampling!", to_result_string(errc)) << std::endl;
        return std::nullopt;
    }
    return driver;
}

std::uint32_t get_gpu_device_count() {
    const std::optional<ze_driver_handle_t> driver = get_gpu_driver();
    if (!driver.has_value()) {
        return 0;
    }
    std::uint32_t device_count{ 0 };
    if (const ze_result_t errc = zeDeviceGet(driver.value(), &device_count, nullptr); errc != ZE_RESULT_SUCCESS) {
        std::cerr << fmt::format("Warning: Level Zero device discovery failed ({}), skipping Intel GPU sampling!", to_result_string(errc)) << std::endl;
        return 0;
    }
    return device_count;
}

std::vector<std::string> property_flags_to_vector(const ze_device_property_flags_t flags) {
    std::vector<std::string> string_flags{};

    if ((flags & ze_device_property_flag_t::ZE_DEVICE_PROPERTY_FLAG_INTEGRATED) != 0) {
        string_flags.emplace_back("integrated_gpu");
    }
    if ((flags & ze_device_property_flag_t::ZE_DEVICE_PROPERTY_FLAG_SUBDEVICE) != 0) {
        string_flags.emplace_back("sub-device");
    }
    if ((flags & ze_device_property_flag_t::ZE_DEVICE_PROPERTY_FLAG_ECC) != 0) {
        string_flags.emplace_back("ecc");
    }
    if ((flags & ze_device_property_flag_t::ZE_DEVICE_PROPERTY_FLAG_ONDEMANDPAGING) != 0) {
        string_flags.emplace_back("on-demand_page-faulting");
    }

    return string_flags;
}

std::string throttle_reason_to_string(const zes_freq_throttle_reason_flags_t reasons) {
    if (reasons == 0) {
        return "None";
    } else {
        std::vector<std::string> string_reasons{};
        if ((reasons & zes_freq_throttle_reason_flag_t::ZES_FREQ_THROTTLE_REASON_FLAG_AVE_PWR_CAP) != 0) {
            string_reasons.emplace_back("average_power");
        }
        if ((reasons & zes_freq_throttle_reason_flag_t::ZES_FREQ_THROTTLE_REASON_FLAG_BURST_PWR_CAP) != 0) {
            string_reasons.emplace_back("burst_power");
        }
        if ((reasons & zes_freq_throttle_reason_flag_t::ZES_FREQ_THROTTLE_REASON_FLAG_CURRENT_LIMIT) != 0) {
            string_reasons.emplace_back("current_limit");
        }
        if ((reasons & zes_freq_throttle_reason_flag_t::ZES_FREQ_THROTTLE_REASON_FLAG_THERMAL_LIMIT) != 0) {
            string_reasons.emplace_back("thermal_limit");
        }
        if ((reasons & zes_freq_throttle_reason_flag_t::ZES_FREQ_THROTTLE_REASON_FLAG_PSU_ALERT) != 0) {
            string_reasons.emplace_back("psu_assertion");
        }
        if ((reasons & zes_freq_throttle_reason_flag_t::ZES_FREQ_THROTTLE_REASON_FLAG_SW_RANGE) != 0) {
            string_reasons.emplace_back("software_frequency_range");
        }
        if ((reasons & zes_freq_throttle_reason_flag_t::ZES_FREQ_THROTTLE_REASON_FLAG_HW_RANGE) != 0) {
            string_reasons.emplace_back("hardware_frequency_range");
        }
        return fmt::format("{}", fmt::join(string_reasons, "|"));
    }
}

std::string_view to_result_string(const ze_result_t errc) {
    switch (errc) {
        case ZE_RESULT_SUCCESS:
            return "ZE_RESULT_SUCCESS: success [core]";
        case ZE_RESULT_NOT_READY:
            return "ZE_RESULT_NOT_READY: synchronization primitive not signaled [core]";
        case ZE_RESULT_ERROR_DEVICE_LOST:
            return "ZE_RESULT_ERROR_DEVICE_LOST: device hung, reset, was removed, or driver update occurred [core]";
        case ZE_RESULT_ERROR_OUT_OF_HOST_MEMORY:
            return "ZE_RESULT_ERROR_OUT_OF_HOST_MEMORY: insufficient host memory to satisfy call [core]";
        case ZE_RESULT_ERROR_OUT_OF_DEVICE_MEMORY:
            return "ZE_RESULT_ERROR_OUT_OF_DEVICE_MEMORY: insufficient device memory to satisfy call [core]";
        case ZE_RESULT_ERROR_MODULE_BUILD_FAILURE:
            return "ZE_RESULT_ERROR_MODULE_BUILD_FAILURE: error occurred when building module, see build log for details [core]";
        case ZE_RESULT_ERROR_MODULE_LINK_FAILURE:
            return "ZE_RESULT_ERROR_MODULE_LINK_FAILURE: error occurred when linking modules, see build log for details [core]";
        case ZE_RESULT_ERROR_DEVICE_REQUIRES_RESET:
            return "ZE_RESULT_ERROR_DEVICE_REQUIRES_RESET: device requires a reset [core]";
        case ZE_RESULT_ERROR_DEVICE_IN_LOW_POWER_STATE:
            return "ZE_RESULT_ERROR_DEVICE_IN_LOW_POWER_STATE: device currently in low power state [core]";
        case ZE_RESULT_EXP_ERROR_DEVICE_IS_NOT_VERTEX:
            return "ZE_RESULT_EXP_ERROR_DEVICE_IS_NOT_VERTEX: device is not represented by a fabric vertex [core, experimental]";
        case ZE_RESULT_EXP_ERROR_VERTEX_IS_NOT_DEVICE:
            return "ZE_RESULT_EXP_ERROR_VERTEX_IS_NOT_DEVICE: fabric vertex does not represent a device [core, experimental]";
        case ZE_RESULT_EXP_ERROR_REMOTE_DEVICE:
            return "ZE_RESULT_EXP_ERROR_REMOTE_DEVICE: fabric vertex represents a remote device or subdevice [core, experimental]";
        // case ZE_RESULT_EXP_ERROR_OPERANDS_INCOMPATIBLE:
        //     return "ZE_RESULT_EXP_ERROR_OPERANDS_INCOMPATIBLE: operands of comparison are not compatible [core, experimental]";
        // case ZE_RESULT_EXP_RTAS_BUILD_RETRY:
        //     return "ZE_RESULT_EXP_RTAS_BUILD_RETRY: ray tracing acceleration structure build operation failed due to insufficient resources, retry with a larger acceleration structure buffer allocation [core, experimental]";
        // case ZE_RESULT_EXP_RTAS_BUILD_DEFERRED:
        //     return "ZE_RESULT_EXP_RTAS_BUILD_DEFERRED: ray tracing acceleration structure build operation deferred to parallel operation join [core, experimental]";
        case ZE_RESULT_ERROR_INSUFFICIENT_PERMISSIONS:
            return "ZE_RESULT_ERROR_INSUFFICIENT_PERMISSIONS: access denied due to permission level [sysman]";
        case ZE_RESULT_ERROR_NOT_AVAILABLE:
            return "ZE_RESULT_ERROR_NOT_AVAILABLE: resource already in use and simultaneous access not allowed or resource was removed [sysman]";
        case ZE_RESULT_ERROR_DEPENDENCY_UNAVAILABLE:
            return "ZE_RESULT_ERROR_DEPENDENCY_UNAVAILABLE: external required dependency is unavailable or missing [common]";
        case ZE_RESULT_WARNING_DROPPED_DATA:
            return "ZE_RESULT_WARNING_DROPPED_DATA: data may have been dropped [tools]";
        case ZE_RESULT_ERROR_UNINITIALIZED:
            return "ZE_RESULT_ERROR_UNINITIALIZED: driver is not initialized [validation]";
        case ZE_RESULT_ERROR_UNSUPPORTED_VERSION:
            return "ZE_RESULT_ERROR_UNSUPPORTED_VERSION: generic error code for unsupported versions [validation]";
        case ZE_RESULT_ERROR_UNSUPPORTED_FEATURE:
            return "ZE_RESULT_ERROR_UNSUPPORTED_FEATURE: generic error code for unsupported features [validation]";
        case ZE_RESULT_ERROR_INVALID_ARGUMENT:
            return "ZE_RESULT_ERROR_INVALID_ARGUMENT: generic error code for invalid arguments [validation]";
        case ZE_RESULT_ERROR_INVALID_NULL_HANDLE:
            return "ZE_RESULT_ERROR_INVALID_NULL_HANDLE: handle argument is not valid [validation]";
        case ZE_RESULT_ERROR_HANDLE_OBJECT_IN_USE:
            return "ZE_RESULT_ERROR_HANDLE_OBJECT_IN_USE: object pointed to by handle still in-use by device [validation]";
        case ZE_RESULT_ERROR_INVALID_NULL_POINTER:
            return "ZE_RESULT_ERROR_INVALID_NULL_POINTER: pointer argument may not be nullptr [validation]";
        case ZE_RESULT_ERROR_INVALID_SIZE:
            return "ZE_RESULT_ERROR_INVALID_SIZE: size argument is invalid (e.g., must not be zero) [validation]";
        case ZE_RESULT_ERROR_UNSUPPORTED_SIZE:
            return "ZE_RESULT_ERROR_UNSUPPORTED_SIZE: size argument is not supported by the device (e.g., too large) [validation]";
        case ZE_RESULT_ERROR_UNSUPPORTED_ALIGNMENT:
            return "ZE_RESULT_ERROR_UNSUPPORTED_ALIGNMENT: alignment argument is not supported by the device (e.g., too small) [validation]";
        case ZE_RESULT_ERROR_INVALID_SYNCHRONIZATION_OBJECT:
            return "ZE_RESULT_ERROR_INVALID_SYNCHRONIZATION_OBJECT: synchronization object in invalid state [validation]";
        case ZE_RESULT_ERROR_INVALID_ENUMERATION:
            return "ZE_RESULT_ERROR_INVALID_ENUMERATION: enumerator argument is not valid [validation]";
        case ZE_RESULT_ERROR_UNSUPPORTED_ENUMERATION:
            return "ZE_RESULT_ERROR_UNSUPPORTED_ENUMERATION: enumerator argument is not supported by the device [validation]";
        case ZE_RESULT_ERROR_UNSUPPORTED_IMAGE_FORMAT:
            return "ZE_RESULT_ERROR_UNSUPPORTED_IMAGE_FORMAT: image format is not supported by the device [validation]";
        case ZE_RESULT_ERROR_INVALID_NATIVE_BINARY:
            return "ZE_RESULT_ERROR_INVALID_NATIVE_BINARY: native binary is not supported by the device [validation]";
        case ZE_RESULT_ERROR_INVALID_GLOBAL_NAME:
            return "ZE_RESULT_ERROR_INVALID_GLOBAL_NAME: global variable is not found in the module [validation]";
        case ZE_RESULT_ERROR_INVALID_KERNEL_NAME:
            return "ZE_RESULT_ERROR_INVALID_KERNEL_NAME: kernel name is not found in the module [validation]";
        case ZE_RESULT_ERROR_INVALID_FUNCTION_NAME:
            return "ZE_RESULT_ERROR_INVALID_FUNCTION_NAME: function name is not found in the module [validation]";
        case ZE_RESULT_ERROR_INVALID_GROUP_SIZE_DIMENSION:
            return "ZE_RESULT_ERROR_INVALID_GROUP_SIZE_DIMENSION: group size dimension is not valid for the kernel or device [validation]";
        case ZE_RESULT_ERROR_INVALID_GLOBAL_WIDTH_DIMENSION:
            return "ZE_RESULT_ERROR_INVALID_GLOBAL_WIDTH_DIMENSION: global width dimension is not valid for the kernel or device [validation]";
        case ZE_RESULT_ERROR_INVALID_KERNEL_ARGUMENT_INDEX:
            return "ZE_RESULT_ERROR_INVALID_KERNEL_ARGUMENT_INDEX: kernel argument index is not valid for kernel [validation]";
        case ZE_RESULT_ERROR_INVALID_KERNEL_ARGUMENT_SIZE:
            return "ZE_RESULT_ERROR_INVALID_KERNEL_ARGUMENT_SIZE: kernel argument size does not match kernel [validation]";
        case ZE_RESULT_ERROR_INVALID_KERNEL_ATTRIBUTE_VALUE:
            return "ZE_RESULT_ERROR_INVALID_KERNEL_ATTRIBUTE_VALUE: value of kernel attribute is not valid for the kernel or device [validation]";
        case ZE_RESULT_ERROR_INVALID_MODULE_UNLINKED:
            return "ZE_RESULT_ERROR_INVALID_MODULE_UNLINKED: module with imports needs to be linked before kernels can be created from it [validation]";
        case ZE_RESULT_ERROR_INVALID_COMMAND_LIST_TYPE:
            return "ZE_RESULT_ERROR_INVALID_COMMAND_LIST_TYPE: command list type does not match command queue type [validation]";
        case ZE_RESULT_ERROR_OVERLAPPING_REGIONS:
            return "ZE_RESULT_ERROR_OVERLAPPING_REGIONS: copy operations do not support overlapping regions of memory [validation]";
        case ZE_RESULT_WARNING_ACTION_REQUIRED:
            return "ZE_RESULT_WARNING_ACTION_REQUIRED: an action is required to complete the desired operation [sysman]";
        case ZE_RESULT_ERROR_UNKNOWN:
            return "ZE_RESULT_ERROR_UNKNOWN: unknown or internal error [core]";
        case ZE_RESULT_FORCE_UINT32:
            return "ZE_RESULT_FORCE_UINT32";
        default:
            return "unknown level zero error";
    }
}

std::string memory_module_to_name(const zes_mem_type_t mem_type) {
    switch (mem_type) {
        case ZES_MEM_TYPE_HBM:
            return "hbm";
        case ZES_MEM_TYPE_DDR:
            return "ddr";
        case ZES_MEM_TYPE_DDR3:
            return "ddr3";
        case ZES_MEM_TYPE_DDR4:
            return "ddr4";
        case ZES_MEM_TYPE_DDR5:
            return "ddr5";
        case ZES_MEM_TYPE_LPDDR:
            return "lpddr";
        case ZES_MEM_TYPE_LPDDR3:
            return "lpddr3";
        case ZES_MEM_TYPE_LPDDR4:
            return "lpddr4";
        case ZES_MEM_TYPE_LPDDR5:
            return "lpddr5";
        case ZES_MEM_TYPE_SRAM:
            return "sram";
        case ZES_MEM_TYPE_L1:
            return "l1";
        case ZES_MEM_TYPE_L3:
            return "l3";
        case ZES_MEM_TYPE_GRF:
            return "grf";
        case ZES_MEM_TYPE_SLM:
            return "slm";
        case ZES_MEM_TYPE_GDDR4:
            return "gddr4";
        case ZES_MEM_TYPE_GDDR5:
            return "gddr5";
        case ZES_MEM_TYPE_GDDR5X:
            return "gddr5x";
        case ZES_MEM_TYPE_GDDR6:
            return "gddr6";
        case ZES_MEM_TYPE_GDDR6X:
            return "gddr6x";
        case ZES_MEM_TYPE_GDDR7:
            return "gddr7";
        default: return "";
    }
}

std::string memory_location_to_name(const zes_mem_loc_t mem_loc) {
    switch (mem_loc) {
        case ZES_MEM_LOC_SYSTEM:
            return "system";
        case ZES_MEM_LOC_DEVICE:
            return "device";
        default:
            return "";
    }
}

#if defined(HWS_MPI_SUPPORT_ENABLED) && defined(HWS_FOR_INTEL_GPUS_ENABLED)

namespace {

/**
 * @brief returns a stable physical ID for the Intel GPU @p device
 * The ID is at least unique per node and can be used to identify the same device across different MPI ranks on the same node.
 *
 * @param device the Level Zero device handle of the Intel GPU device
 * @return the physical ID of the Intel GPU device
 */
[[nodiscard]] std::string intel_physical_id(const ze_device_handle_t device) {
    ze_device_properties_t props{};
    props.stype = ZE_STRUCTURE_TYPE_DEVICE_PROPERTIES;
    props.pNext = nullptr;
    HWS_LEVEL_ZERO_ERROR_CHECK(zeDeviceGetProperties(device, &props));

    char buf[2 * ZE_MAX_DEVICE_UUID_SIZE + 1] = {};
    for (std::size_t i = 0; i < ZE_MAX_DEVICE_UUID_SIZE; ++i) {
        snprintf(buf + 2 * i, 3, "%02x", props.uuid.id[i]);
    }

    return std::string{ "intel:" } + buf;
}

}  // namespace

[[nodiscard]] std::vector<visible_gpu_device> enumerate_local_intel_devices() {
    std::vector<visible_gpu_device> out;

    // get the GPU driver (empty if Level Zero is unusable -> no Intel GPUs visible)
    const std::optional<ze_driver_handle_t> maybe_driver = get_gpu_driver();
    if (!maybe_driver.has_value()) {
        return out;
    }
    const ze_driver_handle_t driver = maybe_driver.value();

    // Discover devices for this driver
    std::uint32_t device_count = 0;
    HWS_LEVEL_ZERO_ERROR_CHECK(zeDeviceGet(driver, &device_count, nullptr));
    if (device_count == 0) {
        return out;  // no Intel GPUs visible
    }

    std::vector<ze_device_handle_t> devices(device_count);
    HWS_LEVEL_ZERO_ERROR_CHECK(zeDeviceGet(driver, &device_count, devices.data()));

    // Fill visible_gpu_device list
    for (std::uint32_t i = 0; i < device_count; ++i) {
        ze_device_handle_t dev = devices[i];

        visible_gpu_device d;
        d.backend = device_backend_kind::intel;
        d.local_index = static_cast<int>(i);
        d.physical_id = intel_physical_id(dev);

        out.push_back(std::move(d));
    }

    return out;
}

#endif

}  // namespace hws::detail
