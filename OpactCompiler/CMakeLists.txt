cmake_minimum_required(VERSION 3.10)
project(OpactProject C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Default to a Debug build so sanitizers are useful during development.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
	set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

option(OPACT_SANITIZE "Enable ASan/UBSan in Debug builds" ON)

find_package(LLVM REQUIRED CONFIG)

include_directories(include ${LLVM_INCLUDE_DIRS})
add_definitions(${LLVM_DEFINITIONS})

file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS "src/*.cpp")

add_executable(opact ${SOURCES})
target_include_directories(opact PRIVATE include)

# Sanitizers only in Debug builds.
if(OPACT_SANITIZE AND CMAKE_BUILD_TYPE MATCHES "^Debug$")
	target_compile_options(opact PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer -g)
	target_link_options(opact PRIVATE -fsanitize=address,undefined)
endif()

if(TARGET LLVM)
	target_link_libraries(opact PRIVATE LLVM)
else()
	llvm_map_components_to_libnames(OPACT_LLVM_LIBS core support)
	if(NOT OPACT_LLVM_LIBS)
		set(OPACT_LLVM_LIBS ${LLVM_LIBRARIES})
	endif()
	target_link_libraries(opact PRIVATE ${OPACT_LLVM_LIBS})
endif()
