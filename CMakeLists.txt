cmake_minimum_required(VERSION 3.10)
project(edge_gateway VERSION 1.0.0 LANGUAGES C)

# C 标准
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wall -Wextra")

# 查找依赖
find_package(PkgConfig QUIET)

if(PkgConfig_FOUND)
    pkg_check_modules(MODBUS  libmodbus  REQUIRED)
    pkg_check_modules(MOSQUITTO mosquitto REQUIRED)
    pkg_check_modules(SQLITE3 sqlite3    REQUIRED)
endif()

find_package(Threads REQUIRED)

# 源文件
set(SOURCES
    src/common.c
    src/modbus_module.c
    src/mqtt_module.c
    src/cache_module.c
    src/thread_manager.c
    src/monitor_module.c
    src/gui_interface.c
    src/edge_gateway.c
    src/main.c
)

# 可执行文件
add_executable(edge_gateway ${SOURCES})

# 头文件目录
target_include_directories(edge_gateway PRIVATE
    include/
    ${MODBUS_INCLUDE_DIRS}
    ${MOSQUITTO_INCLUDE_DIRS}
    ${SQLITE3_INCLUDE_DIRS}
)

# 链接库
target_link_libraries(edge_gateway PRIVATE
    ${MODBUS_LIBRARIES}
    ${MOSQUITTO_LIBRARIES}
    ${SQLITE3_LIBRARIES}
    Threads::Threads
    rt
)

# 链接选项
target_link_directories(edge_gateway PRIVATE
    ${MODBUS_LIBRARY_DIRS}
    ${MOSQUITTO_LIBRARY_DIRS}
    ${SQLITE3_LIBRARY_DIRS}
)

# 安装 (可选)
install(TARGETS edge_gateway DESTINATION bin)
install(DIRECTORY include/ DESTINATION include/edge_gateway)

# 编译选项
option(BUILD_DEBUG "Build with debug symbols" OFF)
if(BUILD_DEBUG)
    target_compile_definitions(edge_gateway PRIVATE DEBUG)
    target_compile_options(edge_gateway PRIVATE -O0 -ggdb3)
endif()

# 打印配置摘要
message(STATUS "Edge Gateway v${PROJECT_VERSION}")
message(STATUS "  C Compiler:  ${CMAKE_C_COMPILER}")
message(STATUS "  Build type:  ${CMAKE_BUILD_TYPE}")
message(STATUS "  Debug:       ${BUILD_DEBUG}")
