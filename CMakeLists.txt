cmake_minimum_required(VERSION 3.22)
project(fleetops VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(ament_cmake REQUIRED)
find_package(rclcpp REQUIRED)
find_package(geometry_msgs REQUIRED)
find_package(sensor_msgs REQUIRED)
find_package(std_msgs REQUIRED)
find_package(nav_msgs REQUIRED)
find_package(Threads REQUIRED)

# ── Network core (TinyWebServer) ───────────────────────────────────
set(NET_SRC
    src/net/EventLoop.cpp
    src/net/TcpConnection.cpp
    src/net/HttpContext.cpp
    src/net/HttpServer.cpp
    src/net/WebSocketSession.cpp
)
set(NET_HDR
    src/net/EventLoop.h
    src/net/TcpConnection.h
    src/net/HttpContext.h
    src/net/HttpServer.h
    src/net/WebSocketSession.h
)

# ── Library ────────────────────────────────────────────────────────
add_library(fleetops_core
    ${NET_SRC}
    src/bridge/FleetOpsNode.cpp
    src/bridge/RosbagReplay.cpp
    src/control/RobotController.cpp
    src/perception/ObstacleDetector.cpp
    src/ai/InferenceEngine.cpp
    src/demo/DemoSimulation.cpp
)

# ── Optional TensorRT backend ──────────────────────────────────────
option(USE_TENSORRT "Build with TensorRT inference engine" OFF)
if(USE_TENSORRT)
    find_package(CUDA REQUIRED)
    find_library(TENSORRT_LIB nvinfer PATHS /usr/lib/x86_64-linux-gnu /usr/local/tensorrt/lib)
    find_path(TENSORRT_INCLUDE NvInfer.h PATHS /usr/include /usr/local/tensorrt/include)

    if(TENSORRT_LIB AND TENSORRT_INCLUDE)
        target_sources(fleetops_core PRIVATE src/ai/TensorRTEngine.cpp)
        target_include_directories(fleetops_core PRIVATE ${TENSORRT_INCLUDE} ${CUDA_INCLUDE_DIRS})
        target_link_libraries(fleetops_core PRIVATE ${TENSORRT_LIB} nvonnxparser ${CUDA_LIBRARIES})
        target_compile_definitions(fleetops_core PRIVATE WEBROBOT_USE_TENSORRT)
        message(STATUS "TensorRT enabled: ${TENSORRT_LIB}")
    else()
        message(WARNING "TensorRT not found, building without GPU inference")
    endif()
endif()

target_include_directories(fleetops_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
        $<INSTALL_INTERFACE:include>
)

find_package(OpenSSL REQUIRED)

target_link_libraries(fleetops_core
    Threads::Threads
    OpenSSL::SSL
    OpenSSL::Crypto
)
ament_target_dependencies(fleetops_core rclcpp geometry_msgs sensor_msgs std_msgs nav_msgs)

# 安装目录推导：用于查找静态文件
target_compile_definitions(fleetops_core PUBLIC
    WEBROBOT_WWW_DEFAULT="${CMAKE_CURRENT_SOURCE_DIR}/www"
)

# ── Executable (with ROS2) ─────────────────────────────────────────
add_executable(fleetops src/main.cpp)
target_link_libraries(fleetops fleetops_core)
ament_target_dependencies(fleetops rclcpp geometry_msgs sensor_msgs std_msgs nav_msgs)

# ── Tests ──────────────────────────────────────────────────────────
option(BUILD_TESTS "Build tests" OFF)
if(BUILD_TESTS)
    find_package(GTest REQUIRED)

    add_executable(test_fleetops
        tests/test_http_stress.cpp
    )
    target_link_libraries(test_fleetops
        PRIVATE fleetops_core GTest::GTest GTest::Main Threads::Threads
    )
    target_include_directories(test_fleetops PRIVATE src)
    add_test(NAME fleetops COMMAND test_fleetops)
endif()

# ── Install ────────────────────────────────────────────────────────
install(TARGETS fleetops fleetops_core
    RUNTIME DESTINATION lib/${PROJECT_NAME}
    LIBRARY DESTINATION lib
)
install(DIRECTORY www/ DESTINATION share/${PROJECT_NAME}/www)
install(DIRECTORY worlds/ DESTINATION share/${PROJECT_NAME}/worlds)
install(DIRECTORY launch/ DESTINATION share/${PROJECT_NAME}/launch)
install(PROGRAMS scripts/record.py scripts/replay.py DESTINATION lib/${PROJECT_NAME})

ament_package()
