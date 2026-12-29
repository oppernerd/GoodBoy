# Included exclusively by the infrastructure workflow using
# CMAKE_PROJECT_GoodBoy_INCLUDE. The checked-out production tree is read-only
# as far as this hook is concerned; no source or CMakeLists.txt is patched.
if(NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
	message(FATAL_ERROR "GoodBoy regression hook must be loaded at the top level")
endif()
if(CMAKE_VERSION VERSION_LESS 3.19)
	message(FATAL_ERROR "The infrastructure regression hook requires CMake 3.19+")
endif()

enable_testing()
find_package(Python3 REQUIRED COMPONENTS Interpreter)

function(goodboy_infrastructure_add_regression)
	# Defer until GoodBoy and its actual dependencies have been declared.
	# Share production C++ files, not its GUI entry point or RC resources.
	get_target_property(goodboy_test_sources GoodBoy SOURCES)
	list(FILTER goodboy_test_sources INCLUDE REGEX "[.]cpp$")
	list(REMOVE_ITEM goodboy_test_sources
		"${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp"
		"${CMAKE_CURRENT_SOURCE_DIR}/src/emulator_core.cpp")
	add_executable(GoodBoyRegression
		"${CMAKE_CURRENT_FUNCTION_LIST_DIR}/headless.cpp" ${goodboy_test_sources})
	target_compile_features(GoodBoyRegression PRIVATE cxx_std_20)
	target_compile_definitions(GoodBoyRegression PRIVATE GOODBOY_EXTERNAL_SOURCE)
	target_include_directories(GoodBoyRegression PRIVATE
		"${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_CURRENT_BINARY_DIR}")
	set_target_properties(GoodBoyRegression PROPERTIES CXX_EXTENSIONS OFF FOLDER Tests)
	target_link_libraries(GoodBoyRegression PRIVATE SDL3::SDL3 Threads::Threads goodboy_imgui)
	if(WIN32)
		target_compile_definitions(GoodBoyRegression PRIVATE _CRT_SECURE_NO_WARNINGS)
		target_link_libraries(GoodBoyRegression PRIVATE ws2_32 user32 advapi32 shell32)
		# Use the same staged SDL runtime as the shipping executable.
		add_dependencies(GoodBoyRegression GoodBoy)
	endif()
	add_test(NAME rom-regression
		COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/run_regression.py"
			"$<TARGET_FILE:GoodBoyRegression>")
	set_tests_properties(rom-regression PROPERTIES TIMEOUT 900)
endfunction()

cmake_language(DEFER CALL goodboy_infrastructure_add_regression)
