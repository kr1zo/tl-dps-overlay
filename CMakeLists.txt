cmake_minimum_required(VERSION 3.21)
project(tl-dps-overlay LANGUAGES CXX)

if(NOT WIN32 OR NOT MSVC)
	message(FATAL_ERROR "tl-dps-overlay requires Windows and MSVC.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_compile_options(/W4 /WX /permissive- /utf-8)
add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)

add_library(packet src/packet.cpp)
target_include_directories(packet PUBLIC src)

set(catalog_generator "${CMAKE_CURRENT_SOURCE_DIR}/cmake/catalog.cmake")
foreach(kind IN ITEMS skill npc)
	set(catalog "${CMAKE_CURRENT_SOURCE_DIR}/resources/${kind}s.json")
	set(index "${CMAKE_CURRENT_BINARY_DIR}/${kind}_index.inc")
	add_custom_command(
		OUTPUT "${index}"
		COMMAND "${CMAKE_COMMAND}" "-DKIND=${kind}" "-DINPUT=${catalog}" "-DOUTPUT=${index}" -P "${catalog_generator}"
		DEPENDS "${catalog}" "${catalog_generator}"
		COMMENT "Building ${kind} index from ${kind}s.json"
		VERBATIM)
	list(APPEND catalog_indexes "${index}")
endforeach()

add_library(decoder
	${catalog_indexes}
	src/protobuf.cpp
	src/stream.cpp
	src/framing.cpp
	src/protocol.cpp
	src/discovery.cpp
	src/dot_recovery.cpp
	src/npc_names.cpp
	src/skills.cpp
	src/decode.cpp)
target_include_directories(decoder PUBLIC src PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(decoder PUBLIC packet)

add_executable(tl-dps-overlay WIN32 src/main.cpp src/overlay.cpp src/firewall.cpp src/npcap.cpp resources/resources.rc resources/overlay.manifest)
target_include_directories(tl-dps-overlay PRIVATE resources)
target_link_libraries(tl-dps-overlay PRIVATE packet decoder ws2_32 iphlpapi advapi32 user32 gdi32 gdiplus shell32 ole32 oleaut32 windowscodecs)

target_link_options(tl-dps-overlay PRIVATE "/MANIFESTUAC:level='requireAdministrator' uiAccess='false'")

# Build the executable straight into the project root (no per-config subfolder),
# so `tl-dps-overlay.exe` lands next to CMakeLists.txt.
set_target_properties(tl-dps-overlay PROPERTIES
	RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_SOURCE_DIR}"
	RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_SOURCE_DIR}"
	RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${CMAKE_SOURCE_DIR}"
	RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${CMAKE_SOURCE_DIR}")

install(TARGETS tl-dps-overlay RUNTIME DESTINATION .)
