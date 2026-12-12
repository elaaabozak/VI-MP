# VI-MP dedicated server alone ("Launch Server.exe"). The VI-MP client is built by the
# VI-SP repository (github.com/elaaabozak/VI-SP), which includes this one as vi-mp/.
cmake_minimum_required(VERSION 3.20)
project(vi_mp_server LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Lua 5.4 (server/lua, MIT) for the resources' scripts.
file(GLOB VI_LUA_SOURCES CONFIGURE_DEPENDS server/lua/*.c)
add_library(vi_lua STATIC ${VI_LUA_SOURCES})
target_compile_definitions(vi_lua PRIVATE _CRT_SECURE_NO_WARNINGS)
add_executable(launch_server server/server.cpp server/scripting.cpp)
set_target_properties(launch_server PROPERTIES OUTPUT_NAME "Launch Server")
target_compile_definitions(launch_server PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(launch_server PRIVATE vi_lua ws2_32 winhttp bcrypt)
if(MSVC)
    target_compile_options(launch_server PRIVATE /utf-8 /W4)
endif()
# The example resources beside the exe (resources\VI-MPServer ...).
add_custom_command(TARGET launch_server POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/server/resources $<TARGET_FILE_DIR:launch_server>/resources)
