## Authors: Alexander Van Craen
## Copyright (C): 2024-today All Rights Reserved
## License: This file is released under the MIT license.
##          See the LICENSE.md file in the project root for full license information.
########################################################################################################################

# only build this backend's tests if it was actually compiled into ${HWS_LIBRARY_NAME}
get_target_property(HWS_COMPILE_DEFINITIONS ${HWS_LIBRARY_NAME} COMPILE_DEFINITIONS)

if ("HWS_FOR_INTEL_GPUS_ENABLED" IN_LIST HWS_COMPILE_DEFINITIONS)
    add_executable(hws_test_intel_level_zero_init test.cpp)
    target_link_libraries(hws_test_intel_level_zero_init PRIVATE ${HWS_LIBRARY_NAME})
    add_test(NAME intel_level_zero_init COMMAND hws_test_intel_level_zero_init)
    set_tests_properties(intel_level_zero_init PROPERTIES TIMEOUT 60)
endif ()
