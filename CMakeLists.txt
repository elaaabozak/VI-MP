# VI-MP dedicated server alone ("Launch Server.exe"). The VI-MP client is built by the
# VI-SP repository (github.com/elaaabozak/VI-SP), which includes this one as vi-mp/.
cmake_minimum_required(VERSION 3.20)
project(vi_mp_server LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_executable(launch_server server/server.cpp)
set_target_properties(launch_server PROPERTIES OUTPUT_NAME "Launch Server")
target_compile_definitions(launch_server PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(launch_server PRIVATE ws2_32 winhttp bcrypt)
if(MSVC)
    target_compile_options(launch_server PRIVATE /utf-8 /W4)
endif()
