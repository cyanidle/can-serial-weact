cmake_minimum_required(VERSION 3.16)
project(qtserialcan-weact VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# radapter-sdk comes from a superproject (`add_subdirectory(radapter)` before
# this one) or from a checkout next to this repository.
if (NOT TARGET radapter-sdk)
    set(RADAPTER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../radapter" CACHE PATH
        "radapter checkout to build the SDK from")
    if (NOT EXISTS "${RADAPTER_DIR}/CMakeLists.txt")
        message(FATAL_ERROR "radapter-sdk is not a target and RADAPTER_DIR (${RADAPTER_DIR}) "
            "does not look like a radapter checkout; pass -DRADAPTER_DIR=<path>")
    endif()
    add_subdirectory("${RADAPTER_DIR}" radapter)
endif()

# The plugin is loaded with load_plugin("serialcan-weact") (metadata name) and
# registers the CAN backend of the same name.
create_radapter_plugin(radapter_can_weact
    FILES
        src/plugin.cpp
        src/serialcanbackend.cpp
        src/slcan.cpp
)
target_include_directories(radapter_can_weact PRIVATE src)

set_target_properties(radapter_can_weact PROPERTIES
    BUILD_RPATH   "$ORIGIN/../bin"
    INSTALL_RPATH "$ORIGIN/../.."
)

install(TARGETS radapter_can_weact
    LIBRARY DESTINATION lib/radapter/plugins
    COMPONENT radapter_can_weact
)

option(SERIALCAN_BUILD_TESTS "Build the protocol codec and plugin tests" ON)
if (SERIALCAN_BUILD_TESTS)
    enable_testing()
    add_executable(slcan_codec_test tests/codec_test.cpp src/slcan.cpp)
    target_include_directories(slcan_codec_test PRIVATE src)
    add_test(NAME slcan_codec COMMAND slcan_codec_test)

    # The plugin end to end against a pseudo-terminal speaking the SLCAN
    # firmware's replies; needs the radapter executable, which a superproject
    # or the sibling checkout above provides.
    if (TARGET radapter)
        add_test(NAME serialcan_pty
            COMMAND $<TARGET_FILE:radapter> ${CMAKE_CURRENT_SOURCE_DIR}/tests/serialcan_pty.lua
                $<TARGET_FILE:radapter_can_weact>)
        set_tests_properties(serialcan_pty PROPERTIES TIMEOUT 30)
    endif()
endif()
