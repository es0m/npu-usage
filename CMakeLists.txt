cmake_minimum_required(VERSION 3.15)

project(npu-usage VERSION 0.1.0 LANGUAGES CXX)

add_executable(npu-usage
    src\\npuusage\\main.cpp
)

target_compile_features(npu-usage PRIVATE cxx_std_17)

if(WIN32)
    target_compile_definitions(npu-usage PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        UNICODE
        _UNICODE
    )
    target_link_libraries(npu-usage PRIVATE pdh setupapi)
else()
    message(FATAL_ERROR "npu-usage requires Windows because it uses Windows SetupAPI and PDH counters.")
endif()
