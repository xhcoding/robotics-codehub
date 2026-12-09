# 主机端单元测试：用 mock CMSIS（TIM/RCC/NVIC）在 PC 上跑
# stm32::Tim / TimBase / TimEtr 的寄存器编程与中断派发（不参与交叉编译）
# 用法：
#   cmake -S embedded/stm32/tests/host_tim -B build/host_tim
#   cmake --build build/host_tim && ctest --test-dir build/host_tim --output-on-failure
cmake_minimum_required(VERSION 3.22)
project(tim_host_test CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(tim_host_test
  test_tim.cpp
  mock_tim.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/../../common/peripheral/tim.cpp
)

target_include_directories(tim_host_test PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/include           # mock stm32f103xb.h 必须在真实 CMSIS 之前
  ${CMAKE_CURRENT_SOURCE_DIR}/../../common
)

target_compile_options(tim_host_test PRIVATE -Wall -Wextra -fsanitize=address,undefined -fno-omit-frame-pointer)
target_link_options(tim_host_test PRIVATE -fsanitize=address,undefined)

enable_testing()
add_test(NAME tim_host_test COMMAND tim_host_test)
