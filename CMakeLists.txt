# The following lines of boilerplate have to be in your project's CMakeLists
# in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.5)

# (Not part of the boilerplate)
# This example uses an extra component for common functions such as Wi-Fi and Ethernet connection.
# set(EXTRA_COMPONENT_DIRS $ENV{IDF_PATH}/examples/common_components/protocol_examples_common)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# The JSON texts that this firmware reads have up to five levels. This is the limit of the parser.
idf_build_set_property(COMPILE_DEFINITIONS "CJSON_NESTING_LIMIT=16" APPEND)


project(esp-miner)

# The firmware holds a checksum of esp-miner.elf, and this file contains the debug information of all its parts. In the
# C++ library of the compiler, this information is not the same on Intel and on Arm computers, although the code is. So the
# link takes a copy of the library without it, and the firmware is the same on both.
if(CONFIG_APP_REPRODUCIBLE_BUILD)
    idf_build_get_property(link_options LINK_OPTIONS)
    execute_process(COMMAND ${CMAKE_CXX_COMPILER} ${link_options} -print-file-name=libstdc++.a
                    OUTPUT_VARIABLE cxx_library OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
    file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/cxx_library)
    execute_process(COMMAND ${CMAKE_OBJCOPY} --strip-debug ${cxx_library} ${CMAKE_BINARY_DIR}/cxx_library/libstdc++.a
                    COMMAND_ERROR_IS_FATAL ANY)
    target_link_directories(esp-miner.elf BEFORE PRIVATE ${CMAKE_BINARY_DIR}/cxx_library)
endif()
