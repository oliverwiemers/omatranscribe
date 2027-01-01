cmake_minimum_required(VERSION 3.24)
project(omatranscribe VERSION 0.10.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# The window is Omarchy's. A Mac gets the command line alone, for which Qt's
# Core and Network are enough.
if(APPLE)
  set(gui_by_default OFF)
else()
  set(gui_by_default ON)
endif()
option(OMATRANSCRIBE_GUI "Build the window, not only the command line" ${gui_by_default})

include(GNUInstallDirs)
if(OMATRANSCRIBE_GUI)
  find_package(Qt6 6.7 REQUIRED COMPONENTS Core Gui Network Qml Quick QuickControls2 DBus Test)
else()
  find_package(Qt6 6.7 REQUIRED COMPONENTS Core Network)
endif()
# Browsers keep their cookies in it.
find_package(SQLite3 REQUIRED)
# The libraries ffprobe is made of. Only their headers: the app loads them when
# it first reads a file, see localfiles.cpp.
find_package(PkgConfig REQUIRED)
pkg_check_modules(FFmpeg REQUIRED libavformat libavcodec libavutil)

# transcribe.cpp runs the speech models. Its release carries the libraries but
# no headers, so third_party has those, and both are pinned to one version: the
# C structs may change between releases. A package can pass its own unpacked
# release as TRANSCRIBE_DIR instead of having it downloaded.
set(TRANSCRIBE_DIR "" CACHE PATH "An unpacked transcribe.cpp release; downloaded when empty")
if(NOT TRANSCRIBE_DIR)
  if(APPLE)
    if(NOT CMAKE_SYSTEM_PROCESSOR STREQUAL "arm64")
      message(FATAL_ERROR "Only Apple Silicon is supported on a Mac")
    endif()
    set(transcribe_release macos-arm64-metal)
    set(transcribe_hash fd0449374270bf29e38669dbb503d9ab646b0ee6f04a6fff208f2e76c41bde2a)
  elseif(CMAKE_SYSTEM_PROCESSOR STREQUAL "aarch64")
    set(transcribe_release linux-aarch64-cpu-vulkan)
    set(transcribe_hash 22f68478b923c78cb3a9bd2e7a014dc3f978397db81cffc379d47c53299184f4)
  else()
    set(transcribe_release linux-x86_64-cpu-vulkan)
    set(transcribe_hash 6c5825c73f98f7413c66450fabb31e9c3213434f9491356aa78e09ea8964da6d)
  endif()
  include(FetchContent)
  FetchContent_Declare(transcribe
    URL https://github.com/handy-computer/transcribe.cpp/releases/download/v0.6.0/transcribe-native-0.6.0-${transcribe_release}.tar.gz
    URL_HASH SHA256=${transcribe_hash})
  FetchContent_MakeAvailable(transcribe)
  set(TRANSCRIBE_DIR ${transcribe_SOURCE_DIR})
endif()
file(READ ${TRANSCRIBE_DIR}/contract.json transcribe_contract)
string(JSON transcribe_built_for GET ${transcribe_contract} header_hash)
file(STRINGS third_party/transcribe/include/transcribe.abihash transcribe_expected LIMIT_COUNT 1)
if(NOT transcribe_built_for STREQUAL transcribe_expected)
  message(FATAL_ERROR "${TRANSCRIBE_DIR} doesn't match the headers in third_party/transcribe")
endif()
add_library(transcribe SHARED IMPORTED)
set_target_properties(transcribe PROPERTIES
  IMPORTED_LOCATION ${TRANSCRIBE_DIR}/libtranscribe${CMAKE_SHARED_LIBRARY_SUFFIX}
  INTERFACE_INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/third_party/transcribe/include)
if(APPLE)
  # Without it CMake doesn't see that the library is to be found by rpath.
  set_target_properties(transcribe PROPERTIES IMPORTED_SONAME @rpath/libtranscribe.dylib)
endif()

# Everything but main.cpp, shared by the app and the tests, so each source
# compiles once and a new file in src/ needs no line here.
file(GLOB omatranscribe_sources CONFIGURE_DEPENDS src/*.cpp src/*.h)
list(REMOVE_ITEM omatranscribe_sources ${CMAKE_SOURCE_DIR}/src/main.cpp)
if(NOT OMATRANSCRIBE_GUI)
  # What only the window uses.
  foreach(name backend background filepicker joiner languages portalfilepicker theme transcriptsearch translator unfinished videolist)
    list(REMOVE_ITEM omatranscribe_sources ${CMAKE_SOURCE_DIR}/src/${name}.cpp ${CMAKE_SOURCE_DIR}/src/${name}.h)
  endforeach()
endif()
add_library(omatranscribe_core STATIC ${omatranscribe_sources})
target_include_directories(omatranscribe_core PUBLIC src PRIVATE ${FFmpeg_INCLUDE_DIRS})
target_link_libraries(omatranscribe_core PUBLIC Qt6::Core Qt6::Network ${SQLite3_LIBRARIES} transcribe)
if(OMATRANSCRIBE_GUI)
  target_link_libraries(omatranscribe_core PUBLIC Qt6::Gui Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::DBus)
endif()
target_compile_options(omatranscribe_core PUBLIC -Wall -Wextra)
target_compile_definitions(omatranscribe_core PUBLIC OMATRANSCRIBE_VERSION="${PROJECT_VERSION}")
if(OMATRANSCRIBE_GUI)
  target_compile_definitions(omatranscribe_core PUBLIC OMATRANSCRIBE_GUI)
endif()
if(APPLE)
  # Where ffmpeg's libraries are, for a Homebrew that isn't in the usual place.
  target_compile_definitions(omatranscribe_core PRIVATE OMATRANSCRIBE_LIBAV_DIR="${FFmpeg_libavformat_LIBDIR}")
endif()

if(APPLE)
  set(installed_libraries "@loader_path/../${CMAKE_INSTALL_LIBDIR}/omatranscribe")
else()
  set(installed_libraries "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}/omatranscribe")
endif()
add_executable(omatranscribe src/main.cpp)
target_link_libraries(omatranscribe PRIVATE omatranscribe_core)
set_target_properties(omatranscribe PROPERTIES INSTALL_RPATH "${installed_libraries}")

if(OMATRANSCRIBE_GUI)
  target_sources(omatranscribe PRIVATE src/resources.qrc)
  # The tests load the real Main.qml, so they carry the resources too, and drive
  # the real binary for the command line.
  enable_testing()
  add_executable(omatranscribe_tests tests/omatranscribe_tests.cpp src/resources.qrc)
  target_link_libraries(omatranscribe_tests PRIVATE omatranscribe_core Qt6::Test)
  target_compile_definitions(omatranscribe_tests PRIVATE OMATRANSCRIBE_BINARY="$<TARGET_FILE:omatranscribe>")
  add_dependencies(omatranscribe_tests omatranscribe)
  add_test(NAME omatranscribe_tests COMMAND omatranscribe_tests)
  set_tests_properties(omatranscribe_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)
else()
  # The command line only needs the skill from the resources.
  set_source_files_properties(src/skill.md PROPERTIES QT_RESOURCE_ALIAS skill.md)
  qt_add_resources(omatranscribe skill PREFIX / FILES src/skill.md)
endif()

# `cmake --install build --prefix ~/.local` puts the app in the launcher
# before it is packaged; a package installs the same files under /usr.
install(TARGETS omatranscribe RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
# The engine loads its CPU and GPU backends from its own folder.
file(GLOB transcribe_libraries ${TRANSCRIBE_DIR}/*${CMAKE_SHARED_LIBRARY_SUFFIX})
install(FILES ${transcribe_libraries} DESTINATION ${CMAKE_INSTALL_LIBDIR}/omatranscribe)
if(OMATRANSCRIBE_GUI)
  install(FILES share/omatranscribe.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
  install(FILES share/omatranscribe.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
endif()
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/omatranscribe)
install(DIRECTORY ${TRANSCRIBE_DIR}/licenses/ DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/omatranscribe/transcribe.cpp)
