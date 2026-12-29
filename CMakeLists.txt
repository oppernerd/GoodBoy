cmake_minimum_required(VERSION 3.16)
# Keep this version equal to the intended release tag.
project(GoodBoy VERSION 1.2.0 LANGUAGES CXX)

# Enable solution folders even with older CMake releases.
set_property(GLOBAL PROPERTY USE_FOLDERS ON)

# Prefer an optimized build when a single-configuration generator is used
# without an explicit build type. Multi-config generators select the
# configuration at build time instead.
get_property(goodboy_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(NOT goodboy_multi_config AND "${CMAKE_BUILD_TYPE}" STREQUAL "")
	set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
	message(STATUS "No build type specified; defaulting to Release")
endif()

# Use any compatible installed SDL3 first. Otherwise, build the exact
# release tested with GoodBoy, as part of this same CMake build.
find_package(SDL3 3.2 CONFIG QUIET)
set(goodboy_sdl_fetched FALSE)
if(NOT TARGET SDL3::SDL3)
	set(goodboy_sdl_fetched TRUE)
	message(STATUS "Compatible SDL3 not found; fetching SDL3 3.4.0")
	include(FetchContent)
	if(POLICY CMP0135)
		cmake_policy(SET CMP0135 NEW)
	endif()
	set(SDL_TEST_LIBRARY OFF CACHE BOOL "Build SDL's test library")
	set(SDL_TESTS OFF CACHE BOOL "Build SDL's tests")
	set(SDL_EXAMPLES OFF CACHE BOOL "Build SDL's examples")
	FetchContent_Declare(SDL3
		URL https://www.libsdl.org/release/SDL3-3.4.0.tar.gz
		URL_HASH SHA256=082cbf5f429e0d80820f68dc2b507a94d4cc1b4e70817b119bbb8ec6a69584b8
		TLS_VERIFY TRUE
	)
	# Group all targets created by SDL3, without moving GoodBoy itself.
	set(goodboy_previous_folder "${CMAKE_FOLDER}")
	set(CMAKE_FOLDER SDL3)
	FetchContent_MakeAvailable(SDL3)
	set(CMAKE_FOLDER "${goodboy_previous_folder}")
	unset(goodboy_previous_folder)
else()
	message(STATUS "Using installed SDL3 ${SDL3_VERSION}")
endif()
# Keep the release renderer and its exact dependency pin unchanged by default.
# The experimental build also includes the SDL_GPU renderer and docking API.
option(GOODBOY_EXPERIMENTAL_SDL_GPU "Prototype SDL_GPU and independent Preferences window" OFF)
include(FetchContent)
if(POLICY CMP0135)
	cmake_policy(SET CMP0135 NEW)
endif()
if(GOODBOY_EXPERIMENTAL_SDL_GPU)
	# Pin the matching tagged docking release, not the moving docking branch.
	FetchContent_Declare(imgui
		GIT_REPOSITORY https://github.com/ocornut/imgui.git
		GIT_TAG 3912b3d9a9c1b3f17431aebafd86d2f40ee6e59c # v1.92.5-docking
		TLS_VERIFY TRUE
	)
else()
	FetchContent_Declare(imgui
		URL https://codeload.github.com/ocornut/imgui/tar.gz/refs/tags/v1.92.5
		URL_HASH SHA256=0eb50fe9aeba1a51f96b5843c7f630a32ed2e9362d693c61b87e4fa870cf826d
		TLS_VERIFY TRUE
	)
endif()
FetchContent_MakeAvailable(imgui)
add_library(goodboy_imgui STATIC
	"${imgui_SOURCE_DIR}/imgui.cpp"
	"${imgui_SOURCE_DIR}/imgui_draw.cpp"
	"${imgui_SOURCE_DIR}/imgui_tables.cpp"
	"${imgui_SOURCE_DIR}/imgui_widgets.cpp"
	"${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp"
	"${imgui_SOURCE_DIR}/backends/imgui_impl_sdlrenderer3.cpp")
if(GOODBOY_EXPERIMENTAL_SDL_GPU)
	target_sources(goodboy_imgui PRIVATE "${imgui_SOURCE_DIR}/backends/imgui_impl_sdlgpu3.cpp")
endif()
target_include_directories(goodboy_imgui PUBLIC
	"${imgui_SOURCE_DIR}" "${imgui_SOURCE_DIR}/backends")
target_link_libraries(goodboy_imgui PUBLIC SDL3::SDL3)
set_target_properties(goodboy_imgui PROPERTIES FOLDER "Dear ImGui")
find_package(Threads REQUIRED)

# Discover production source files and headers in src/. Recheck these globs
# at build time so adding or removing a file regenerates the project.
file(GLOB goodboy_sources LIST_DIRECTORIES false CONFIGURE_DEPENDS
	"${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")
file(GLOB goodboy_headers LIST_DIRECTORIES false CONFIGURE_DEPENDS
	"${CMAKE_CURRENT_SOURCE_DIR}/src/*.h")
add_executable(GoodBoy ${goodboy_sources} ${goodboy_headers})

# Match the filters in the original Visual Studio project.
source_group("Header Files" REGULAR_EXPRESSION "[.]h$")
source_group("Source Files" REGULAR_EXPRESSION "[.]cpp$")

# Select the emulator, not ALL_BUILD, in newly generated Visual Studio solutions.
set_property(DIRECTORY PROPERTY VS_STARTUP_PROJECT GoodBoy)

# Generate a shared version header for the About dialog on all platforms
# and the Windows VERSIONINFO resource. Three-part tags use revision zero.
set(goodboy_version_revision "${GoodBoy_VERSION_TWEAK}")
if(goodboy_version_revision STREQUAL "")
	set(goodboy_version_revision 0)
endif()
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/assets/icons/goodboy_version.h.in"
	"${CMAKE_CURRENT_BINARY_DIR}/goodboy_version.h" @ONLY)
target_include_directories(GoodBoy PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

target_compile_features(GoodBoy PRIVATE cxx_std_20)
target_compile_definitions(GoodBoy PRIVATE $<$<CONFIG:Debug>:DEBUG>)
if(GOODBOY_EXPERIMENTAL_SDL_GPU)
	target_compile_definitions(GoodBoy PRIVATE GOODBOY_EXPERIMENTAL_SDL_GPU=1)
endif()
set_target_properties(GoodBoy PROPERTIES CXX_EXTENSIONS OFF)
target_link_libraries(GoodBoy PRIVATE SDL3::SDL3 Threads::Threads goodboy_imgui)
if(WIN32)
	# Embed the desktop/application and both ROM association icon groups.
	# Explicit resource include paths also work in out-of-source builds.
	enable_language(RC)
	set(goodboy_icon_dir "${CMAKE_CURRENT_SOURCE_DIR}/assets/icons")
	target_sources(GoodBoy PRIVATE "${goodboy_icon_dir}/goodboy.rc")
	target_include_directories(GoodBoy PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src"
		"${goodboy_icon_dir}")
	set_property(SOURCE "${goodboy_icon_dir}/goodboy.rc" PROPERTY OBJECT_DEPENDS
		"${goodboy_icon_dir}/goodboy.ico;${goodboy_icon_dir}/gb-rom.ico;${goodboy_icon_dir}/gbc-rom.ico;${CMAKE_CURRENT_BINARY_DIR}/goodboy_version.h")
	source_group("Resource Files" FILES "${goodboy_icon_dir}/goodboy.rc")

	# Debug keeps its development console. Other configurations start as
	# GUI applications (no console flash when launched from Explorer).
	set_target_properties(GoodBoy PROPERTIES WIN32_EXECUTABLE "$<NOT:$<CONFIG:Debug>>")
	target_compile_definitions(GoodBoy PRIVATE $<$<NOT:$<CONFIG:Debug>>:GOODBOY_GUI_SUBSYSTEM>)
	target_link_libraries(GoodBoy PRIVATE ws2_32 user32 advapi32 shell32)
	target_compile_definitions(GoodBoy PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

# Stage runtime dependencies and their licenses beside the executable,
# including each Visual Studio configuration's actual output directory.
if(WIN32)
	if(goodboy_sdl_fetched)
		set(goodboy_sdl_license "${sdl3_SOURCE_DIR}/LICENSE.txt")
	else()
		# Use the license supplied by the selected SDL3 installation.
		# Support the official SDK, CMake-installed SDL and vcpkg layouts.
		set(GOODBOY_SDL3_LICENSE_FILE "" CACHE FILEPATH
			"License file for a nonstandard installed SDL3 package")
		set(goodboy_sdl_license "${GOODBOY_SDL3_LICENSE_FILE}")
		if(NOT goodboy_sdl_license AND SDL3_DIR)
			foreach(candidate IN ITEMS
				"${SDL3_DIR}/copyright"
				"${SDL3_DIR}/LICENSE.txt"
				"${SDL3_DIR}/../LICENSE.txt"
				"${SDL3_DIR}/../licenses/SDL3/LICENSE.txt"
				"${SDL3_DIR}/../../licenses/SDL3/LICENSE.txt"
				"${SDL3_DIR}/../../../share/licenses/SDL3/LICENSE.txt")
				if(EXISTS "${candidate}" AND NOT IS_DIRECTORY "${candidate}")
					set(goodboy_sdl_license "${candidate}")
					break()
				endif()
			endforeach()
		endif()
	endif()
	if(NOT EXISTS "${goodboy_sdl_license}" OR IS_DIRECTORY "${goodboy_sdl_license}")
		message(FATAL_ERROR "SDL3 license not found. Set GOODBOY_SDL3_LICENSE_FILE "
			"to the license from your installed SDL3 package, or set "
			"CMAKE_DISABLE_FIND_PACKAGE_SDL3=ON to use the pinned SDL3 release.")
	endif()

	get_target_property(SDL3_TYPE SDL3::SDL3 TYPE)
	if(SDL3_TYPE STREQUAL "SHARED_LIBRARY")
		add_custom_command(TARGET GoodBoy POST_BUILD
			COMMAND ${CMAKE_COMMAND} -E copy_if_different
				"$<TARGET_FILE:SDL3::SDL3>" "$<TARGET_FILE_DIR:GoodBoy>"
			VERBATIM)
	endif()
	# Include the original license texts even when SDL3 is linked statically.
	# Distinct names prevent two dependency LICENSE.txt files from colliding.
	add_custom_command(TARGET GoodBoy POST_BUILD
		COMMAND ${CMAKE_COMMAND} -E copy_if_different
			"${goodboy_sdl_license}" "$<TARGET_FILE_DIR:GoodBoy>/SDL3-LICENSE.txt"
		COMMAND ${CMAKE_COMMAND} -E copy_if_different
			"${imgui_SOURCE_DIR}/LICENSE.txt" "$<TARGET_FILE_DIR:GoodBoy>/Dear-ImGui-LICENSE.txt"
		VERBATIM)
endif()

# Install the Linux executable and, if necessary, its privately built SDL3
# runtime. Use standard install directories and a relative runtime search
# path so the installation does not depend on the original build tree.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
	include(GNUInstallDirs)
	# Keep the desktop entry, hicolor icon name and SDL application ID
	# identical. No desktop metadata or resources are added to Windows.
	set(goodboy_linux_app_id "io.github.oppernerd.goodboy")
	target_compile_definitions(GoodBoy PRIVATE GOODBOY_LINUX_APP_ID="${goodboy_linux_app_id}")
	if(goodboy_sdl_fetched AND TARGET SDL3-shared)
		set(goodboy_sdl_install_dir "${CMAKE_INSTALL_LIBDIR}/goodboy")
		file(RELATIVE_PATH goodboy_sdl_from_bin
			"${CMAKE_INSTALL_FULL_BINDIR}"
			"${CMAKE_INSTALL_FULL_LIBDIR}/goodboy")
		set_target_properties(GoodBoy PROPERTIES
			INSTALL_RPATH "$ORIGIN/${goodboy_sdl_from_bin}")
		# Include the versioned shared object and its SONAME link, not the
		# development symlink, headers or system-wide SDL3 package files.
		install(TARGETS SDL3-shared LIBRARY
			DESTINATION "${goodboy_sdl_install_dir}" NAMELINK_SKIP)
		install(FILES "${sdl3_SOURCE_DIR}/LICENSE.txt"
			DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/GoodBoy"
			RENAME SDL3-LICENSE.txt)
	elseif(NOT goodboy_sdl_fetched)
		# A system SDL3 remains a system dependency. Retain non-system
		# library paths for explicitly selected SDL3 installation prefixes.
		set_target_properties(GoodBoy PROPERTIES INSTALL_RPATH_USE_LINK_PATH TRUE)
	endif()
	install(FILES "${imgui_SOURCE_DIR}/LICENSE.txt"
		DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/GoodBoy"
		RENAME Dear-ImGui-LICENSE.txt)
	install(TARGETS GoodBoy RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")

	# Desktop environments locate this entry by app ID and associate it with
	# the system's existing ROM MIME types. Do not overwrite MIME defaults.
	install(FILES "assets/linux/${goodboy_linux_app_id}.desktop"
		DESTINATION "${CMAKE_INSTALL_DATADIR}/applications")
	foreach(size IN ITEMS 16 32 48 64 128)
		install(FILES "assets/icons/linux/goodboy-${size}.png"
			DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/${size}x${size}/apps"
			RENAME "${goodboy_linux_app_id}.png")
	endforeach()
	install(FILES "assets/icons/goodboy.png"
		DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/256x256/apps"
		RENAME "${goodboy_linux_app_id}.png")

	# Use the shared-mime-info names in the fallback icon theme. These
	# icons describe ROM file types independently of their default handler.
	foreach(size IN ITEMS 16 32 48 64 128 256)
		install(FILES "assets/icons/linux/gb-rom-${size}.png"
			DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/${size}x${size}/mimetypes"
			RENAME "application-x-gameboy-rom.png")
		install(FILES "assets/icons/linux/gbc-rom-${size}.png"
			DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/${size}x${size}/mimetypes"
			RENAME "application-x-gameboy-color-rom.png")
	endforeach()
	# Keep GTK from selecting a generic executable icon before it reaches
	# the ROM-specific hicolor fallback. Only icon metadata is provided;
	# the system MIME types and default handlers remain unchanged.
	install(FILES "assets/linux/${goodboy_linux_app_id}-mime-icons.xml"
		DESTINATION "${CMAKE_INSTALL_DATADIR}/mime/packages")
	configure_file("assets/linux/refresh-desktop.cmake.in"
		"${CMAKE_CURRENT_BINARY_DIR}/goodboy-refresh-desktop.cmake" @ONLY)
	install(SCRIPT "${CMAKE_CURRENT_BINARY_DIR}/goodboy-refresh-desktop.cmake")
endif()
