cmake_minimum_required(VERSION 3.20)
project(DoorVisor LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)


# --- Иконка .exe через ресурсный файл ---
enable_language(RC)
set(CMAKE_RC_COMPILER_INIT windres)
set(CMAKE_RC_COMPILE_OBJECT
    "<CMAKE_RC_COMPILER> -O coff <SOURCE> <OBJECT>")


set(IMGUI_DIR ${CMAKE_SOURCE_DIR}/ThirdParty/imgui)

set(IMGUI_SOURCES
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/imgui_demo.cpp
    ${IMGUI_DIR}/backends/imgui_impl_win32.cpp
    ${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp
)	

set(ENGINE_SOURCES
    MainBase/main.cpp
    MainBase/resources.rc
	Systems/MapProject.cpp
	Systems/NetworkServer.cpp
)

add_executable(DoorVisor
    ${ENGINE_SOURCES}
    ${IMGUI_SOURCES}
)

# --- Всё, что ссылается на цель DoorVisor, идёт ТОЛЬКО после add_executable ---

target_include_directories(DoorVisor PRIVATE
    ${IMGUI_DIR}
    ${IMGUI_DIR}/backends
    ${CMAKE_SOURCE_DIR}/ThirdParty/glm
)


add_custom_command(TARGET DoorVisor POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    "${CMAKE_SOURCE_DIR}/Assets"
    "$<TARGET_FILE_DIR:DoorVisor>/Assets"
)

add_custom_command(TARGET DoorVisor POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    "${CMAKE_SOURCE_DIR}/Maps"
    "$<TARGET_FILE_DIR:DoorVisor>/Maps"
)

add_custom_command(TARGET DoorVisor POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy
    "${CMAKE_SOURCE_DIR}/test_start.cmd"
    "$<TARGET_FILE_DIR:DoorVisor>/test_start.cmd"
)

target_link_libraries(DoorVisor PRIVATE opengl32 gdi32 user32 dwmapi shell32  ws2_32)
target_link_options(DoorVisor PRIVATE -static -static-libgcc -static-libstdc++)
