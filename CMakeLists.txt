cmake_minimum_required(VERSION 3.20)
project(FoxPlay VERSION 0.10.0 LANGUAGES C CXX)
# privacy: source paths (e.g. from __FILE__ in log/assert macros) become relative, so no build-PC folders ship
add_compile_options("-ffile-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}/=" "-fmacro-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}/=")

# ---- libchiaki (PS5 Remote Play protocol), vendored in chiaki/, library only ----
set(CHIAKI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/chiaki)
foreach(opt CHIAKI_ENABLE_TESTS CHIAKI_ENABLE_CLI CHIAKI_ENABLE_GUI CHIAKI_ENABLE_ANDROID
            CHIAKI_ENABLE_BOREALIS CHIAKI_ENABLE_STEAM_SHORTCUT CHIAKI_GUI_ENABLE_SDL_GAMECONTROLLER)
	set(${opt} OFF CACHE BOOL "" FORCE)
endforeach()
foreach(opt CHIAKI_ENABLE_SETSU CHIAKI_ENABLE_STEAMDECK_NATIVE CHIAKI_ENABLE_FFMPEG_DECODER
            CHIAKI_ENABLE_PI_DECODER CHIAKI_ENABLE_SPEEX)
	set(${opt} OFF CACHE STRING "" FORCE)
endforeach()
# libcurl (PSN sign-in/pairing) only needs HTTPS + WebSockets: leave out SSH, HTTP/2, IDN, PSL and compression
foreach(opt CURL_USE_LIBSSH2 CURL_USE_LIBSSH CURL_USE_LIBPSL USE_LIBIDN2 USE_NGHTTP2 CURL_ZLIB CURL_BROTLI CURL_ZSTD USE_WIN32_IDN)
	set(${opt} OFF CACHE BOOL "" FORCE)
endforeach()
add_subdirectory(${CHIAKI_DIR} chiaki EXCLUDE_FROM_ALL)

find_package(PkgConfig REQUIRED)
# slim FFmpeg (tools/build_ffmpeg.sh: H.264/H.265 + D3D11VA only) when present, instead of MSYS2's full build
set(FFMPEG_SLIM ${CMAKE_CURRENT_SOURCE_DIR}/third-party/ffmpeg-slim)
if(EXISTS ${FFMPEG_SLIM}/lib/pkgconfig/libavcodec.pc)
	set(ENV{PKG_CONFIG_PATH} "${FFMPEG_SLIM}/lib/pkgconfig")
	message(STATUS "FoxPlay: using slim FFmpeg from ${FFMPEG_SLIM}")
endif()
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavcodec libavformat libavutil)
find_package(SDL3 REQUIRED CONFIG)

# ---- Dear ImGui (UI drawn into the same D3D11 swapchain as the video) ----
set(IMGUI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third-party/imgui)
add_library(imgui STATIC
	${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp
	${IMGUI_DIR}/imgui_widgets.cpp
	${IMGUI_DIR}/backends/imgui_impl_sdl3.cpp ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp)
target_include_directories(imgui PUBLIC ${IMGUI_DIR} ${IMGUI_DIR}/backends)
target_link_libraries(imgui PUBLIC SDL3::SDL3 d3d11 dxgi d3dcompiler)

# ---- FoxPlay ----
add_executable(FoxPlay WIN32
	src/main.cpp
	src/app.cpp
	src/updater.cpp
	src/capture.cpp
	src/applog.cpp
	src/settings.cpp
	src/consoles.cpp
	src/discovery.cpp
	src/renderer.cpp
	src/decoder.cpp
	src/audio.cpp
	src/gamepad.cpp
	src/stream.cpp
	src/theme.cpp
	src/textures.cpp
	src/psn.cpp
	src/ui.cpp
	src/foxplay.rc)
target_include_directories(FoxPlay PRIVATE src ${CMAKE_CURRENT_SOURCE_DIR}/third-party ${CMAKE_CURRENT_SOURCE_DIR}/third-party/webview2/include)
target_link_libraries(FoxPlay PRIVATE chiaki-lib imgui PkgConfig::FFMPEG SDL3::SDL3
	d3d11 dxgi d3dcompiler dwmapi iphlpapi ws2_32 avrt winmm ole32 shell32 crypt32 uuid windowscodecs shlwapi winhttp bcrypt)
set_target_properties(FoxPlay PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
# Release/installer builds: -DFOXPLAY_TEST_HOOKS=OFF compiles all developer test hooks out
option(FOXPLAY_TEST_HOOKS "Developer test hooks (env vars) in the exe" ON)
target_compile_definitions(FoxPlay PRIVATE FOXPLAY_TEST_HOOKS=$<IF:$<BOOL:${FOXPLAY_TEST_HOOKS}>,1,0>)
# the .rc embeds these; make sure edits to them rebuild the resource
set_source_files_properties(src/foxplay.rc PROPERTIES OBJECT_DEPENDS
	"${CMAKE_CURRENT_SOURCE_DIR}/src/foxplay.ico;${CMAKE_CURRENT_SOURCE_DIR}/src/res/logo_96.png;${CMAKE_CURRENT_SOURCE_DIR}/src/res/logo_256.png;${CMAKE_CURRENT_SOURCE_DIR}/src/res/controller.png")
target_link_options(FoxPlay PRIVATE -municode -static-libgcc -static-libstdc++)
target_compile_definitions(FoxPlay PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
	FOXPLAY_VERSION="${PROJECT_VERSION}")

# ---------------------------------------------------------------- setup program (installer + uninstaller)
# tools/make_release.sh packs the release folder with FoxPlayPack, then builds FoxPlaySetup with
# -DFOXPLAY_PAYLOAD=<packed app>. One self-contained exe: no DLLs, styled like the app.
add_executable(FoxPlayPack tools/pack.cpp)
set_target_properties(FoxPlayPack PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_link_libraries(FoxPlayPack PRIVATE cabinet)
target_compile_definitions(FoxPlayPack PRIVATE _WIN32_WINNT=0x0A00 UNICODE _UNICODE)
target_link_options(FoxPlayPack PRIVATE -municode -static)

set(FOXPLAY_PAYLOAD "" CACHE FILEPATH "Packed app for the setup program (made by FoxPlayPack)")
if(FOXPLAY_PAYLOAD)
	add_library(imgui_win32 STATIC
		${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp
		${IMGUI_DIR}/imgui_widgets.cpp
		${IMGUI_DIR}/backends/imgui_impl_win32.cpp ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp)
	target_include_directories(imgui_win32 PUBLIC ${IMGUI_DIR} ${IMGUI_DIR}/backends)
	set(FOXPLAY_WEBVIEW2_SETUP ${CMAKE_CURRENT_SOURCE_DIR}/installer/MicrosoftEdgeWebview2Setup.exe)
	set(FOXPLAY_SRC ${CMAKE_CURRENT_SOURCE_DIR}/src)
	configure_file(src/setup/setup.rc.in ${CMAKE_CURRENT_BINARY_DIR}/setup.rc @ONLY)
	add_executable(FoxPlaySetup WIN32
		src/setup/setup_main.cpp src/setup/setup_core.cpp src/theme.cpp src/textures.cpp
		${CMAKE_CURRENT_BINARY_DIR}/setup.rc)
	set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/setup.rc PROPERTIES OBJECT_DEPENDS
		"${FOXPLAY_PAYLOAD};${FOXPLAY_WEBVIEW2_SETUP};${CMAKE_CURRENT_SOURCE_DIR}/src/setup/setup.manifest;${CMAKE_CURRENT_SOURCE_DIR}/src/foxplay.ico")
	target_include_directories(FoxPlaySetup PRIVATE src ${CHIAKI_DIR}/lib/include)
	set_target_properties(FoxPlaySetup PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON OUTPUT_NAME "FoxPlay-Setup")
	target_link_libraries(FoxPlaySetup PRIVATE imgui_win32 d3d11 dxgi d3dcompiler dwmapi cabinet ole32 shell32 uuid
		windowscodecs shlwapi imm32 gdi32)
	target_link_options(FoxPlaySetup PRIVATE -municode -static -s)
	target_compile_definitions(FoxPlaySetup PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00
		FOXPLAY_VERSION="${PROJECT_VERSION}")
endif()
