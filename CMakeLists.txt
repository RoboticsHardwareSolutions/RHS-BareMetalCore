cmake_minimum_required(VERSION 3.24)
project(rhs C)
set(CMAKE_C_STANDARD 11)

message("\n\n")
message("|--------------------------------------------------|")
message("|  Configuration ROBOTICS HARDWARE SOLUTIONS core  |")
message("|--------------------------------------------------|")

add_library(${PROJECT_NAME} STATIC
        rhs.c
        core/mutex.c
        core/memmgr.c
        core/kernel.c
        core/message_queue.c
        core/timer.c
        core/event_flag.c
        core/check.c
        core/log.c
        core/thread.c
        core/thread_list.c
        core/stream_buf.c
        core/semaphore.c
        core/record.c
        core/critical.c
        core/sysview.c
)

# link wrappers for getchar in log.c
target_link_options(${PROJECT_NAME} PUBLIC "-Wl,--wrap=getchar")
target_sources(${PROJECT_NAME} PUBLIC ${CMAKE_BINARY_DIR}/applications.c)

# core/memmgr.c's realloc() reaches into FreeRTOS's private per-block header to
# recover the old block size (heap_2/heap_4/heap_5 share one BlockLink_t layout;
# heap_1 and heap_3 have no such header at all). Surface the selected heap
# variant to memmgr.c so switching FREERTOS_HEAP to an incompatible value fails
# the build instead of silently corrupting memory at runtime.
if(NOT DEFINED FREERTOS_HEAP)
        message(FATAL_ERROR "FREERTOS_HEAP is not defined; required by core/memmgr.c's realloc() heap-header assumption")
endif()
# FREERTOS_HEAP is either a bare 1-5 digit or a path to a custom heap source
# file (thirdparty/freertos/CMakeLists.txt's own convention). A path isn't a
# valid integer token for memmgr.c's #if guard, so reject it here with a
# clear message instead of a cryptic preprocessor syntax error at compile time.
if(NOT FREERTOS_HEAP MATCHES "^[1-5]$")
        message(FATAL_ERROR "FREERTOS_HEAP='${FREERTOS_HEAP}' is not a bare 1-5 digit (looks like a custom heap source path) - core/memmgr.c's realloc() assumes heap_2/heap_4/heap_5's BlockLink_t layout and can't validate a custom heap at compile time")
endif()
target_compile_definitions(${PROJECT_NAME} PRIVATE RHS_MEMMGR_FREERTOS_HEAP=${FREERTOS_HEAP})

target_include_directories(
        ${PROJECT_NAME} PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
)

if(NOT TARGET freertos_kernel)
        message(FATAL_ERROR
                "freertos_kernel target is not found. Please add freertos_kernel as a submodule (https://github.com/FreeRTOS/FreeRTOS-Kernel.git) to thyrdparty directory.
In CMakeLists.txt of thirdparty directory add:
add_library(freertos_config INTERFACE)
target_include_directories(freertos_config SYSTEM
        INTERFACE
        ../Core/Inc
)
target_compile_definitions(freertos_config
        INTERFACE
        projCOVERAGE_TEST=0
)
set(FREERTOS_HEAP \"4\" CACHE STRING \"\" FORCE)
set(FREERTOS_PORT \"GCC_ARM_CM7\" CACHE STRING \"\" FORCE)
add_subdirectory(freertos)"
        )
endif()

if(NOT TARGET RTT)
        message(FATAL_ERROR
                "RTT target is not found. Please add RTT as a submodule (https://github.com/SEGGERMicro/RTT.git) to thyrdparty directory.
In CMakeLists.txt of thirdparty directory add:
add_library(RTT STATIC
        RTT/RTT/SEGGER_RTT_ASM_ARMv7M.S
        RTT/RTT/SEGGER_RTT_printf.c
        RTT/RTT/SEGGER_RTT.c
)

target_compile_definitions(RTT PUBLIC -DBUFFER_SIZE_DOWN=64)

target_include_directories(RTT
        PUBLIC
        $<BUILD_INTERFACE:\${CMAKE_CURRENT_SOURCE_DIR}/RTT/RTT>
        $<BUILD_INTERFACE:\${CMAKE_CURRENT_SOURCE_DIR}/RTT/Config>
)"
        )
endif()

if(NOT TARGET mlib)
        message(FATAL_ERROR
                "mlib target is not found. Please add mlib as a submodule (https://github.com/P-p-H-d/mlib.git) to thyrdparty directory.
In CMakeLists.txt of thirdparty directory add:
add_library(mlib INTERFACE)

target_include_directories(mlib
        INTERFACE
        ${CMAKE_CURRENT_SOURCE_DIR}/mlib
)
"
        )
endif()

target_link_libraries(${PROJECT_NAME}
        PUBLIC
        freertos_kernel
        RTT
        mlib
        PRIVATE
        rhs_hal_cortex
        rhs_hal_power
)

if(RHS_SYSVIEW)
        target_link_libraries(${PROJECT_NAME} PUBLIC SystemView)
        if(RHS_SYSVIEW_DEVICE_NAME)
                target_compile_definitions(${PROJECT_NAME} PRIVATE RHS_SYSVIEW_DEVICE_NAME="${RHS_SYSVIEW_DEVICE_NAME}")
        endif()
endif()

add_subdirectory(hal)
add_subdirectory(bsp)
add_subdirectory(applications)

if(TARGET rhs_hal_rtc)
        target_link_libraries(${PROJECT_NAME} PRIVATE rhs_hal_rtc)
        target_compile_definitions(${PROJECT_NAME} PUBLIC -DTIMESTAMPER_RTC)
endif()

#################### FORMAT SECTION #######################

if (NOT TARGET rlibhelper)
        include(FetchContent)
        FetchContent_Declare(
                rlibhelper
                GIT_REPOSITORY https://github.com/RoboticsHardwareSolutions/rlibhelper.git
                GIT_TAG main
        )
        FetchContent_MakeAvailable(rlibhelper)
endif ()

file(GLOB_RECURSE FILES
"${CMAKE_CURRENT_SOURCE_DIR}/*.c"
"${CMAKE_CURRENT_SOURCE_DIR}/*.h"
)

set(FILES_FOR_FORMATTING ${FILES})

if (EXISTS "${rlibhelper_SOURCE_DIR}/format.cmake")
        include(${rlibhelper_SOURCE_DIR}/format.cmake)
else ()
        message(WARNING "format.cmake file not found")
endif ()
format_files(${PROJECT_NAME} SOURCES ${FILES_FOR_FORMATTING})