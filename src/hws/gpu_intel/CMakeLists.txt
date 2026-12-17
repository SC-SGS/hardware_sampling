## Authors: Marcel Breyer
## Copyright (C): 2024-today All Rights Reserved
## License: This file is released under the MIT license.
##          See the LICENSE.md file in the project root for full license information.
########################################################################################################################

# set the CMAKE_MODULE_PATH to the cmake directory
list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")

# try finding Level Zero
find_package(level_zero QUIET)

# check if NVML could be found
if (NOT level_zero_FOUND)
    if (HWS_ENABLE_GPU_INTEL_SAMPLING MATCHES "ON")
        message(SEND_ERROR "Cannot find Level Zero but Intel GPU sampling was explicitly requested!")
    else ()
        message(STATUS "Cannot find Level Zero. Hardware sampling for Intel GPUs disabled.")
    endif ()
    return()
endif ()
message(STATUS "Enable sampling of Intel GPU information using Level Zero.")

# zesInit (Level Zero Sysman initialization, required by loaders >= 1.19) only exists in sufficiently new Level Zero headers;
# the functions are looked up at runtime (dlsym), so that binaries also work with older loaders that don't export zesInit
include(CheckSymbolExists)
get_target_property(HWS_LEVEL_ZERO_INCLUDE_DIRS level_zero INTERFACE_INCLUDE_DIRECTORIES)
set(CMAKE_REQUIRED_INCLUDES ${HWS_LEVEL_ZERO_INCLUDE_DIRS})
set(CMAKE_REQUIRED_LIBRARIES level_zero)
check_symbol_exists(zesInit "level_zero/zes_api.h" HWS_HAS_ZES_INIT)
unset(CMAKE_REQUIRED_INCLUDES)
unset(CMAKE_REQUIRED_LIBRARIES)
if (HWS_HAS_ZES_INIT)
    target_compile_definitions(${HWS_LIBRARY_NAME} PRIVATE HWS_HAS_ZES_INIT)
else ()
    message(WARNING "The Level Zero headers don't provide zesInit. Sysman metrics of Intel GPUs may be unavailable with Level Zero loaders >= 1.19!")
endif ()

# link against necessary libraries
target_link_libraries(${HWS_LIBRARY_NAME} PRIVATE level_zero ${CMAKE_DL_LIBS})

# add source file to source file list
target_sources(${HWS_LIBRARY_NAME} PRIVATE
        $<BUILD_INTERFACE:
        ${CMAKE_CURRENT_SOURCE_DIR}/hardware_sampler.cpp;
        ${CMAKE_CURRENT_SOURCE_DIR}/level_zero_samples.cpp;
        ${CMAKE_CURRENT_SOURCE_DIR}/utility.cpp
        >)

# add compile definition
target_compile_definitions(${HWS_LIBRARY_NAME} PUBLIC HWS_FOR_INTEL_GPUS_ENABLED)
