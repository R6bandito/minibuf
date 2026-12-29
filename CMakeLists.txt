cmake_minimum_required(VERSION 3.16)
project(minibuf C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)

set(MB_PORT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/ports/host" CACHE PATH "Directory containing mb_port.h")

add_library(minibuf STATIC
    src/mb_pool.c
    src/mb_desc.c
    src/mb_buf.c
    src/mb_chain.c
    src/mb_share.c
    src/mb_access.c
    src/mb_ext.c
    src/mb_diag.c
)

target_include_directories(minibuf PUBLIC "${MB_PORT_DIR}" include)
target_compile_options(minibuf PRIVATE -Wall -Wextra)

add_executable(test_m1 tests/test_m1.c)
target_link_libraries(test_m1 PRIVATE minibuf)
target_compile_options(test_m1 PRIVATE -Wall -Wextra)

add_executable(test_m2_chain tests/test_m2_chain.c)
target_link_libraries(test_m2_chain PRIVATE minibuf)
target_compile_options(test_m2_chain PRIVATE -Wall -Wextra)

add_executable(test_m2_share tests/test_m2_share.c)
target_link_libraries(test_m2_share PRIVATE minibuf)
target_compile_options(test_m2_share PRIVATE -Wall -Wextra)

add_executable(test_m2_access tests/test_m2_access.c)
target_link_libraries(test_m2_access PRIVATE minibuf)
target_compile_options(test_m2_access PRIVATE -Wall -Wextra)

add_executable(test_m2_diff tests/test_m2_diff.c)
target_link_libraries(test_m2_diff PRIVATE minibuf)
target_compile_options(test_m2_diff PRIVATE -Wall -Wextra)

add_executable(test_m3_ext tests/test_m3_ext.c
    src/mb_pool.c src/mb_desc.c src/mb_buf.c src/mb_chain.c src/mb_share.c src/mb_access.c src/mb_ext.c)
target_include_directories(test_m3_ext PRIVATE "${MB_PORT_DIR}" include)
target_compile_definitions(test_m3_ext PRIVATE MB_HOST_SIM_ISR)
target_compile_options(test_m3_ext PRIVATE -Wall -Wextra)

add_executable(test_m3_diag tests/test_m3_diag.c
    src/mb_pool.c src/mb_desc.c src/mb_buf.c src/mb_chain.c src/mb_share.c src/mb_access.c src/mb_ext.c src/mb_diag.c)
target_include_directories(test_m3_diag PRIVATE "${MB_PORT_DIR}" include)
target_compile_definitions(test_m3_diag PRIVATE MB_HOST_SIM_ISR)
target_compile_options(test_m3_diag PRIVATE -Wall -Wextra)

add_executable(test_m3_e2e tests/test_m3_e2e.c
    src/mb_pool.c src/mb_desc.c src/mb_buf.c src/mb_chain.c src/mb_share.c src/mb_access.c src/mb_ext.c src/mb_diag.c)
target_include_directories(test_m3_e2e PRIVATE "${MB_PORT_DIR}" include)
target_compile_definitions(test_m3_e2e PRIVATE MB_HOST_SIM_ISR)
target_compile_options(test_m3_e2e PRIVATE -Wall -Wextra)

add_executable(test_easy tests/test_easy.c src/mb_easy.c)
target_link_libraries(test_easy PRIVATE minibuf)
target_compile_options(test_easy PRIVATE -Wall -Wextra)

add_executable(test_dma_align tests/test_dma_align.c
    src/mb_pool.c src/mb_desc.c src/mb_buf.c src/mb_chain.c src/mb_share.c
    src/mb_access.c src/mb_ext.c src/mb_diag.c src/mb_easy.c)
target_include_directories(test_dma_align PRIVATE "${MB_PORT_DIR}" include)
target_compile_definitions(test_dma_align PRIVATE MB_DMA_CACHE_LINE=32)
target_compile_options(test_dma_align PRIVATE -Wall -Wextra)

find_package(Threads REQUIRED)
add_executable(test_m3_mt tests/test_m3_mt.c
    src/mb_pool.c src/mb_desc.c src/mb_buf.c src/mb_chain.c src/mb_share.c src/mb_access.c src/mb_ext.c)
target_include_directories(test_m3_mt PRIVATE "${MB_PORT_DIR}" include)
target_compile_definitions(test_m3_mt PRIVATE MB_HOST_PTHREAD MB_HOST_SIM_ISR)
target_compile_options(test_m3_mt PRIVATE -Wall -Wextra)
target_link_libraries(test_m3_mt PRIVATE Threads::Threads)

# Standalone host examples. The queue needs the pthread port in every translation unit.
if(MB_PORT_DIR STREQUAL "${CMAKE_CURRENT_SOURCE_DIR}/ports/host")
    foreach(name baremetal dma_rx)
        add_executable(example_${name} examples/${name}.c src/mb_easy.c)
        target_link_libraries(example_${name} PRIVATE minibuf)
        target_compile_options(example_${name} PRIVATE -Wall -Wextra)
    endforeach()

    get_target_property(example_core_sources minibuf SOURCES)
    add_executable(example_rtos_queue examples/rtos_queue.c src/mb_easy.c ${example_core_sources})
    target_include_directories(example_rtos_queue PRIVATE "${MB_PORT_DIR}" include)
    target_compile_definitions(example_rtos_queue PRIVATE MB_HOST_PTHREAD)
    target_link_libraries(example_rtos_queue PRIVATE Threads::Threads)
    target_compile_options(example_rtos_queue PRIVATE -Wall -Wextra)
endif()
