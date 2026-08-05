cmake_minimum_required(VERSION 3.20)
project(sm_d3d11_proxy LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# 统一输出到项目根目录 bin/（多配置生成器默认会追加 Release/Debug，这里按配置覆盖）
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/bin)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/bin)
foreach(_cfg DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
  set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_${_cfg} ${CMAKE_SOURCE_DIR}/bin)
  set(CMAKE_LIBRARY_OUTPUT_DIRECTORY_${_cfg} ${CMAKE_SOURCE_DIR}/bin)
  set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY_${_cfg} ${CMAKE_SOURCE_DIR}/bin)
endforeach()

# ---- 代理 DLL：产物名为 d3d11.dll ----
add_library(d3d11 SHARED
  src/d3d11_proxy.cpp
  src/d3d11.def
)
set_target_properties(d3d11 PROPERTIES OUTPUT_NAME "d3d11")
target_link_libraries(d3d11 PRIVATE dxgi)
target_compile_definitions(d3d11 PRIVATE _CRT_SECURE_NO_WARNINGS)
# 源码含中文注释，强制按 UTF-8 编译（避免 GBK 代码页误解析）
target_compile_options(d3d11 PRIVATE /utf-8)
# 通过 .def 导出，避免自动导出
set_target_properties(d3d11 PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS OFF)

# ---- 测试工具：不链接 d3d11.lib/dxgi.lib，仅通过 LoadLibrary 加载代理 ----
add_executable(dxhook_test test/dxhook_test.cpp)
target_link_libraries(dxhook_test PRIVATE user32)
target_compile_definitions(dxhook_test PRIVATE _CRT_SECURE_NO_WARNINGS)
target_compile_options(dxhook_test PRIVATE /utf-8)
