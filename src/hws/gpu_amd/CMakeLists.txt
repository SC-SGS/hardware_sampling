## Authors: Marcel Breyer
## Copyright (C): 2024-today All Rights Reserved
## License: This file is released under the MIT license.
##          See the LICENSE.md file in the project root for full license information.
########################################################################################################################

# select the library used to sample AMD GPUs: AMD SMI is preferred, ROCm SMI is only used as fallback (newer ROCm
# versions don't ship ROCm SMI anymore)
set(HWS_AMD_GPU_SMI_LIBRARY AUTO CACHE STRING "Library used to sample AMD GPUs: AUTO (AMD SMI if it can be found, otherwise ROCm SMI), AMD_SMI, or ROCM_SMI.")
set_property(CACHE HWS_AMD_GPU_SMI_LIBRARY PROPERTY STRINGS AUTO AMD_SMI ROCM_SMI)
if (NOT HWS_AMD_GPU_SMI_LIBRARY MATCHES "^(AUTO|AMD_SMI|ROCM_SMI)$")
    message(SEND_ERROR "HWS_AMD_GPU_SMI_LIBRARY must be AUTO, AMD_SMI, or ROCM_SMI, but is \"${HWS_AMD_GPU_SMI_LIBRARY}\"!")
    return()
endif ()

# the library that is actually used; stays empty if no suitable library could be found
set(HWS_AMD_GPU_SMI_LIBRARY_USED "")

# try finding AMD SMI
if (HWS_AMD_GPU_SMI_LIBRARY MATCHES "^(AUTO|AMD_SMI)$")
    find_package(amd_smi QUIET)
    if (amd_smi_FOUND)
        set(HWS_AMD_GPU_SMI_LIBRARY_USED "AMD_SMI")
    elseif (HWS_AMD_GPU_SMI_LIBRARY MATCHES "^AMD_SMI$")
        message(SEND_ERROR "Cannot find AMD SMI but it was explicitly requested via HWS_AMD_GPU_SMI_LIBRARY!")
        return()
    else ()
        message(STATUS "Cannot find AMD SMI. Trying ROCm SMI as fallback.")
    endif ()
endif ()

# try finding ROCm SMI (if explicitly requested or as fallback)
if (HWS_AMD_GPU_SMI_LIBRARY_USED STREQUAL "")
    find_package(rocm_smi QUIET)
    if (rocm_smi_FOUND)
        set(HWS_AMD_GPU_SMI_LIBRARY_USED "ROCM_SMI")
    elseif (HWS_AMD_GPU_SMI_LIBRARY MATCHES "^ROCM_SMI$")
        message(SEND_ERROR "Cannot find ROCm SMI but it was explicitly requested via HWS_AMD_GPU_SMI_LIBRARY!")
        return()
    elseif (HWS_ENABLE_GPU_AMD_SAMPLING MATCHES "ON")
        message(SEND_ERROR "Cannot find AMD SMI or ROCm SMI but AMD GPU sampling was explicitly requested!")
        return()
    else ()
        message(STATUS "Cannot find AMD SMI or ROCm SMI. Hardware sampling for AMD GPUs disabled.")
        return()
    endif ()
endif ()

# must also find HIP
find_package(HIP REQUIRED)
target_link_libraries(${HWS_LIBRARY_NAME} PRIVATE hip::host)

# add compile definition
target_compile_definitions(${HWS_LIBRARY_NAME} PUBLIC HWS_FOR_AMD_GPUS_ENABLED)

if (HWS_AMD_GPU_SMI_LIBRARY_USED STREQUAL "AMD_SMI")
    message(STATUS "Enable sampling of AMD GPU information using AMD SMI (${amd_smi_VERSION}).")

    # link against necessary libraries
    target_link_libraries(${HWS_LIBRARY_NAME} PRIVATE amd_smi)
    target_include_directories(${HWS_LIBRARY_NAME} PRIVATE ${AMD_SMI_INCLUDE_DIR})

    # add source file to source file list
    target_sources(${HWS_LIBRARY_NAME} PRIVATE
            $<BUILD_INTERFACE:
            ${CMAKE_CURRENT_SOURCE_DIR}/hardware_sampler_amd_smi.cpp;
            ${CMAKE_CURRENT_SOURCE_DIR}/amd_smi_samples.cpp;
            ${CMAKE_CURRENT_SOURCE_DIR}/utility.cpp
            >)

    # add compile definition (public, since the sample types returned by the AMD GPU hardware sampler depend on it)
    target_compile_definitions(${HWS_LIBRARY_NAME} PUBLIC HWS_FOR_AMD_GPUS_VIA_AMD_SMI)

    # the energy source selection is currently only supported for ROCm SMI
    if (DEFINED HWS_AMD_GPU_ENERGY_SOURCE AND NOT HWS_AMD_GPU_ENERGY_SOURCE MATCHES "^AUTO$")
        message(WARNING "HWS_AMD_GPU_ENERGY_SOURCE=${HWS_AMD_GPU_ENERGY_SOURCE} is ignored when using AMD SMI!")
    endif ()
else ()
    message(STATUS "Enable sampling of AMD GPU information using ROCm SMI (${rocm_smi_VERSION}).")

    # link against necessary libraries
    target_link_libraries(${HWS_LIBRARY_NAME} PRIVATE rocm_smi64)
    target_include_directories(${HWS_LIBRARY_NAME} PRIVATE ${ROCM_SMI_INCLUDE_DIR})

    # add source file to source file list
    target_sources(${HWS_LIBRARY_NAME} PRIVATE
            $<BUILD_INTERFACE:
            ${CMAKE_CURRENT_SOURCE_DIR}/hardware_sampler.cpp;
            ${CMAKE_CURRENT_SOURCE_DIR}/rocm_smi_samples.cpp;
            ${CMAKE_CURRENT_SOURCE_DIR}/utility.cpp
            >)

    # add compile definition (public, since the sample types returned by the AMD GPU hardware sampler depend on it)
    target_compile_definitions(${HWS_LIBRARY_NAME} PUBLIC HWS_FOR_AMD_GPUS_VIA_ROCM_SMI)

    # select the source of the total energy consumption: ROCm SMI's energy counter can't be queried in parallel by multiple
    # AMD GPU samplers, so AUTO integrates the energy from the power usage if more than one AMD GPU sampler exists (or always
    # in MPI builds, since multiple MPI ranks on the same node may each own AMD GPU samplers)
    set(HWS_AMD_GPU_ENERGY_SOURCE AUTO CACHE STRING "Source of the AMD GPU total energy consumption (ROCm SMI only): AUTO (integrate from power if more than one AMD GPU sampler exists or MPI support is enabled, otherwise use the ROCm SMI energy counter), COUNTER, or INTEGRATED.")
    set_property(CACHE HWS_AMD_GPU_ENERGY_SOURCE PROPERTY STRINGS AUTO COUNTER INTEGRATED)
    if (HWS_AMD_GPU_ENERGY_SOURCE MATCHES "^COUNTER$")
        target_compile_definitions(${HWS_LIBRARY_NAME} PRIVATE HWS_AMD_GPU_ENERGY_SOURCE_COUNTER)
    elseif (HWS_AMD_GPU_ENERGY_SOURCE MATCHES "^INTEGRATED$")
        target_compile_definitions(${HWS_LIBRARY_NAME} PRIVATE HWS_AMD_GPU_ENERGY_SOURCE_INTEGRATED)
    elseif (NOT HWS_AMD_GPU_ENERGY_SOURCE MATCHES "^AUTO$")
        message(SEND_ERROR "HWS_AMD_GPU_ENERGY_SOURCE must be AUTO, COUNTER, or INTEGRATED, but is \"${HWS_AMD_GPU_ENERGY_SOURCE}\"!")
    endif ()
    message(STATUS "AMD GPU energy source: ${HWS_AMD_GPU_ENERGY_SOURCE}")
endif ()
