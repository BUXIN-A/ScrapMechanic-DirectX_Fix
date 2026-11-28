cmake_minimum_required(VERSION 3.20)
project(sm_d3d11_proxy LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 静态链接 CRT（/MT）。代理 DLL 要随游戏在本机加载，绝不能依赖目标机装有
# Visual C++ 运行库（VCRUNTIME140 / MSVCP140 / UCRT）。若动态链接，老机器上
# d3d11.dll 会加载失败，游戏转而报 "Unable to find a suitable graphics adapter"。
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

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
# 不链接 dxgi.lib：代理改为全路径 LoadLibrary(System32\dxgi.dll) + GetProcAddress
# 取 CreateDXGIFactory1，避免游戏目录里的第三方 dxgi.dll（DXVK 等）通过基名劫持，
# 也保证我们枚举到的是系统真实适配器。产物依赖只剩 KERNEL32.dll。
target_compile_definitions(d3d11 PRIVATE _CRT_SECURE_NO_WARNINGS)
# 通过 .def 导出，避免自动导出
set_target_properties(d3d11 PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS OFF)

# ---- 测试工具：不链接 d3d11.lib，仅通过 LoadLibrary 加载代理 ----
add_executable(dxhook_test test/dxhook_test.cpp)
target_link_libraries(dxhook_test PRIVATE user32 dxgi)
target_compile_definitions(dxhook_test PRIVATE _CRT_SECURE_NO_WARNINGS)

# ---- 工具链相关选项 ----
# 源码含中文注释，必须按 UTF-8 解析（MSVC 默认 GBK 代码页会误解析）。
# 两个产物都要能直接随游戏加载，因此任何工具链下都不得依赖外部运行库。
foreach(_tgt d3d11 dxhook_test)
  if(MSVC)
    target_compile_options(${_tgt} PRIVATE /utf-8)
  elseif(MINGW)
    # 源码 UTF-8；否则会依赖 libstdc++-6.dll / libgcc_s_*.dll / libwinpthread-1.dll
    target_compile_options(${_tgt} PRIVATE -finput-charset=UTF-8 -fexec-charset=UTF-8)
    target_link_options(${_tgt} PRIVATE -static -static-libgcc -static-libstdc++)
    # MinGW 默认给动态库加 lib 前缀（libd3d11.dll），游戏按 d3d11.dll 加载会找不到
    set_target_properties(${_tgt} PROPERTIES PREFIX "")
  endif()
endforeach()
