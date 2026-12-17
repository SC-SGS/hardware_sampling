## Authors: Tim Thüring
## Copyright (C): 2024-today All Rights Reserved
## License: This file is released under the MIT license.
##          See the LICENSE.md file in the project root for full license information.
########################################################################################################################

# only build this backend's tests if it was actually compiled into ${HWS_LIBRARY_NAME}
get_target_property(HWS_COMPILE_DEFINITIONS ${HWS_LIBRARY_NAME} COMPILE_DEFINITIONS)

if ("HWS_FOR_AMD_GPUS_ENABLED" IN_LIST HWS_COMPILE_DEFINITIONS)
    add_executable(hws_test_gpu_amd_sampling test.cpp)
    target_link_libraries(hws_test_gpu_amd_sampling PRIVATE ${HWS_LIBRARY_NAME})
    add_test(NAME gpu_amd_sampling COMMAND hws_test_gpu_amd_sampling)
    # the test returns 77 if no AMD GPU can be sampled on the current machine
    set_tests_properties(gpu_amd_sampling PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77)
endif ()
