cmake_minimum_required(VERSION 3.20)
project(puke VERSION 0.1.0 LANGUAGES CXX)
include(GNUInstallDirs)

# Installed programs find puke's own libraries next to them ($ORIGIN/../lib,
# for bundles) and keep the paths of libraries found outside the system's
# (OpenColorIO built into ~/.local, say).
set(CMAKE_INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")
set(CMAKE_INSTALL_RPATH_USE_LINK_PATH ON)
# That leaves out folders inside the source tree, like packaging/deps.sh's
# build-deps/prefix, so add the CMAKE_PREFIX_PATH ones by name.
foreach(prefix IN LISTS CMAKE_PREFIX_PATH)
    list(APPEND CMAKE_INSTALL_RPATH "${prefix}/lib")
endforeach()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(OpenImageIO CONFIG REQUIRED)
find_package(Threads REQUIRED)
find_package(nlohmann_json 3.2 CONFIG REQUIRED)
# OpenColorIO: use its CMake package where it works (source builds, vcpkg,
# most distros). Ubuntu 24.04's libopencolorio-dev ships a broken one (wrong
# location and include path), so if no package was found, fall back to
# pkg-config. Don't let the broken package be picked up via a stale cache.
find_package(OpenColorIO 2.1 CONFIG QUIET)
if(NOT OpenColorIO_FOUND)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(OCIO REQUIRED IMPORTED_TARGET OpenColorIO>=2.1)
    add_library(OpenColorIO::OpenColorIO ALIAS PkgConfig::OCIO)
endif()

# OpenCV, for optical flow (MotionVectors): core, imgproc and video only.
# Ubuntu's split packages (libopencv-video-dev) have no CMake package, so
# look for the headers and libraries directly when there isn't one.
find_package(OpenCV 4 QUIET COMPONENTS core imgproc video)
add_library(puke_opencv INTERFACE)
if(OpenCV_FOUND)
    target_link_libraries(puke_opencv INTERFACE opencv_core opencv_imgproc opencv_video)
    target_include_directories(puke_opencv INTERFACE ${OpenCV_INCLUDE_DIRS})
else()
    find_path(PUKE_OPENCV_INCLUDE opencv2/video/tracking.hpp PATH_SUFFIXES opencv4)
    find_library(PUKE_OPENCV_CORE opencv_core)
    find_library(PUKE_OPENCV_IMGPROC opencv_imgproc)
    find_library(PUKE_OPENCV_VIDEO opencv_video)
    if(NOT PUKE_OPENCV_INCLUDE OR NOT PUKE_OPENCV_CORE OR NOT PUKE_OPENCV_IMGPROC OR NOT PUKE_OPENCV_VIDEO)
        message(FATAL_ERROR "OpenCV 4 (core, imgproc, video) not found: on Ubuntu, "
                            "sudo apt install libopencv-video-dev")
    endif()
    target_include_directories(puke_opencv INTERFACE ${PUKE_OPENCV_INCLUDE})
    target_link_libraries(puke_opencv INTERFACE ${PUKE_OPENCV_VIDEO} ${PUKE_OPENCV_IMGPROC} ${PUKE_OPENCV_CORE})
endif()

add_library(puke_core
    src/core/Downscale.cpp
    src/core/FramePattern.cpp
    src/core/Path.cpp
    src/graph/Node.cpp
    src/graph/Curve.cpp
    src/graph/Graph.cpp
    src/engine/Engine.cpp
    src/engine/ThreadPool.cpp
    src/engine/TileCache.cpp
    src/engine/Snapshot.cpp
    src/nodes/PremultNode.cpp
    src/nodes/ReadNode.cpp
    src/nodes/ReformatNode.cpp
    src/nodes/RotoNode.cpp
    src/nodes/ShuffleNode.cpp
    src/nodes/STMapNode.cpp
    src/nodes/LensDistortionNode.cpp
    src/nodes/CameraNodes.cpp
    src/nodes/MotionVectorsNode.cpp
    src/nodes/VectorBlurNode.cpp
    src/nodes/VectorWarpNode.cpp
    src/nodes/EdgeNodes.cpp
    src/nodes/PanoramaNodes.cpp
    src/nodes/TimeNodes.cpp
    src/nodes/TrackerNode.cpp
    src/nodes/PlanarTrackerNode.cpp
    src/nodes/WriteNode.cpp
    src/nodes/CornerPinNode.cpp
    src/nodes/DespillNode.cpp
    src/nodes/GrainNodes.cpp
    src/nodes/GradeNode.cpp
    src/nodes/KeyerNode.cpp
    src/nodes/MergeNode.cpp
    src/nodes/TransformNode.cpp
    src/nodes/Registry.cpp
    src/nodes/ColorSpaceNode.cpp
    src/nodes/ConstantNode.cpp
    src/nodes/CropNode.cpp
    src/nodes/BackdropNode.cpp
    src/nodes/BlurNode.cpp
    src/project/Project.cpp
    src/project/CameraFile.cpp
    src/color/ColorConfig.cpp
    src/color/Display.cpp
    src/ofx/OfxHost.cpp
    src/ofx/OfxNode.cpp
    src/ofx/Overlay.cpp
)
target_include_directories(puke_core PUBLIC include)
# The Python module links puke_core into a shared library.
set_target_properties(puke_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(puke_core PUBLIC OpenImageIO::OpenImageIO Threads::Threads)
# OpenFX plugin hosting: the vendored OFX headers stay private; plugins are
# loaded with dlopen.
target_include_directories(puke_core PRIVATE third_party/openfx/include)
target_link_libraries(puke_core PRIVATE ${CMAKE_DL_LIBS})
# JSON is an implementation detail of project files; it stays out of public headers.
target_link_libraries(puke_core PRIVATE nlohmann_json::nlohmann_json OpenColorIO::OpenColorIO puke_opencv)
if(MSVC)
    target_compile_options(puke_core PRIVATE /W4)
else()
    target_compile_options(puke_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(puke_render tools/puke_render.cpp)
target_link_libraries(puke_render PRIVATE puke_core)
target_compile_definitions(puke_render PRIVATE PUKE_VERSION="${PROJECT_VERSION}")

# The tests. Off for pip's builds (pyproject.toml), which only want the
# Python module.
option(PUKE_TESTS "Build the tests" ON)
enable_testing()
if(PUKE_TESTS)
    foreach(test read_write engine nodes more_nodes roto animation proxy cli golden project color ofx)
        add_executable(test_${test} tests/test_${test}.cpp)
        target_link_libraries(test_${test} PRIVATE puke_core)
        add_test(NAME ${test} COMMAND test_${test} WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
        # Tests use puke's built-in color config, whatever $OCIO says.
        set_tests_properties(${test} PROPERTIES ENVIRONMENT "OCIO=")
    endforeach()

    # Blender renders the tests read (tests/blender/make_fixtures.py makes them).
    target_compile_definitions(test_more_nodes PRIVATE PUKE_BLENDER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/blender")

    # The command-line test runs the real puke_render binary.
    target_compile_definitions(test_cli PRIVATE PUKE_RENDER_PATH="$<TARGET_FILE:puke_render>")
    add_dependencies(test_cli puke_render)

    # Reference images for the golden-image test live in the source tree.
    target_compile_definitions(test_golden PRIVATE PUKE_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/golden")

    # OFX test plugins (tests/ofx/TestPlugins.cpp), built as a bundle in
    # <build>/ofx_test, next to a deliberately broken one. The OFX and Python
    # tests find them through $OFX_PLUGIN_PATH.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
            set(PUKE_OFX_ARCH Linux-x86-64)
        elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
            set(PUKE_OFX_ARCH Linux-arm-64)
        else()
            set(PUKE_OFX_ARCH Linux-x86)
        endif()
        set(PUKE_OFX_TEST_DIR ${CMAKE_CURRENT_BINARY_DIR}/ofx_test)
        add_library(puke_test_ofx_plugins MODULE tests/ofx/TestPlugins.cpp)
        # The Point plugin's overlay draws with OpenGL, when there is one.
        find_package(OpenGL QUIET)
        if(OpenGL_FOUND)
            target_link_libraries(puke_test_ofx_plugins PRIVATE OpenGL::GL)
            target_compile_definitions(puke_test_ofx_plugins PRIVATE PUKE_TEST_GL=1)
        endif()
        target_include_directories(puke_test_ofx_plugins PRIVATE third_party/openfx/include)
        set_target_properties(puke_test_ofx_plugins PROPERTIES
            OUTPUT_NAME pukeTestPlugins PREFIX "" SUFFIX ".ofx"
            CXX_VISIBILITY_PRESET hidden
            LIBRARY_OUTPUT_DIRECTORY ${PUKE_OFX_TEST_DIR}/pukeTestPlugins.ofx.bundle/Contents/${PUKE_OFX_ARCH})
        file(WRITE ${PUKE_OFX_TEST_DIR}/Broken.ofx.bundle/Contents/${PUKE_OFX_ARCH}/Broken.ofx "not a plugin\n")
        add_dependencies(test_ofx puke_test_ofx_plugins)
        set_tests_properties(ofx PROPERTIES ENVIRONMENT "OCIO=;OFX_PLUGIN_PATH=${PUKE_OFX_TEST_DIR}")
    endif()

endif()
# The desktop GUI (puke_gui). Optional: needs Qt 6 Widgets.
option(PUKE_GUI "Build the GUI, if Qt 6 is available" ON)
if(PUKE_GUI)
    find_package(Qt6 6.2 COMPONENTS Widgets OpenGL Network QUIET)
    find_package(OpenGL QUIET)  # OFX overlays draw with it
    if(Qt6_FOUND AND OpenGL_FOUND)
        set(CMAKE_AUTOMOC ON)
        add_library(puke_gui_lib STATIC
            gui/AssistantServer.cpp
            gui/CornerPinTool.cpp
            gui/TransformTool.cpp
            gui/CurveEditor.cpp
            gui/Document.cpp
            gui/MainWindow.cpp
            gui/NodeGraphView.cpp
            gui/OverlayRenderer.cpp
            gui/ParamInteractWidget.cpp
            gui/ProjectSettingsDialog.cpp
            gui/PropertiesPanel.cpp
            gui/ReadWatcher.cpp
            gui/RenderDialog.cpp
            gui/RenderJob.cpp
            gui/RotoTool.cpp
            gui/Shortcuts.cpp
            gui/Timeline.cpp
            gui/TrackerTool.cpp
            gui/Viewer.cpp
            gui/ViewerTool.h)
        target_link_libraries(puke_gui_lib PUBLIC puke_core Qt6::Widgets Qt6::OpenGL Qt6::Network OpenGL::GL)
        target_link_libraries(puke_gui_lib PRIVATE nlohmann_json::nlohmann_json)
        target_include_directories(puke_gui_lib PUBLIC gui)
        if(NOT MSVC)
            target_compile_options(puke_gui_lib PRIVATE -Wall -Wextra -Wpedantic)
        endif()
        add_executable(puke_gui gui/main.cpp)
        target_link_libraries(puke_gui PRIVATE puke_gui_lib)
        # The window's icon (packaging/make_icons.py makes them).
        set(PUKE_ICON_SIZES 16 24 32 48 64 128 256 512)
        list(TRANSFORM PUKE_ICON_SIZES PREPEND packaging/icons/ OUTPUT_VARIABLE icon_files)
        list(TRANSFORM icon_files APPEND .png)
        qt_add_resources(puke_gui icons PREFIX /icons BASE packaging/icons FILES ${icon_files})
        target_compile_definitions(puke_gui PRIVATE PUKE_VERSION="${PROJECT_VERSION}")

        if(PUKE_TESTS)
            add_executable(test_gui tests/test_gui.cpp)
            target_link_libraries(test_gui PRIVATE puke_gui_lib nlohmann_json::nlohmann_json)
            target_include_directories(test_gui PRIVATE tests)
            add_test(NAME gui COMMAND test_gui WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
            # No display: with one, the offscreen platform still makes OpenGL
            # contexts on the machine's real GPU, so the test would depend on its
            # driver (NVIDIA's takes most of a minute to make one under ASan).
            # OpenGL overlays are overlay_gl's to test, on xvfb.
            set_tests_properties(gui PROPERTIES
                ENVIRONMENT "OCIO=;QT_QPA_PLATFORM=offscreen;OFX_PLUGIN_PATH=${PUKE_OFX_TEST_DIR};DISPLAY=;WAYLAND_DISPLAY=")
            # OFX overlays drawn with OpenGL: needs a display, so under xvfb-run
            # where it's installed (exit code 77: skipped, no OpenGL).
            if(TARGET puke_test_ofx_plugins)
                add_executable(test_overlay_gl tests/test_overlay_gl.cpp)
                target_link_libraries(test_overlay_gl PRIVATE puke_gui_lib)
                target_include_directories(test_overlay_gl PRIVATE tests)
                add_dependencies(test_overlay_gl puke_test_ofx_plugins)
                find_program(XVFB_RUN xvfb-run)
                if(XVFB_RUN)
                    add_test(NAME overlay_gl COMMAND ${XVFB_RUN} -a ${CMAKE_COMMAND} -E env QT_QPA_PLATFORM=xcb
                             $<TARGET_FILE:test_overlay_gl>)
                else()
                    add_test(NAME overlay_gl COMMAND test_overlay_gl)
                endif()
                set_tests_properties(overlay_gl PROPERTIES SKIP_RETURN_CODE 77
                    ENVIRONMENT "OCIO=;OFX_PLUGIN_PATH=${PUKE_OFX_TEST_DIR}")
            endif()
        endif()
        message(STATUS "GUI: building puke_gui with Qt ${Qt6_VERSION}")
    else()
        message(STATUS "GUI: skipped (needs Qt 6 Widgets and OpenGL, and OpenGL headers)")
    endif()
endif()

# Python module (import puke). Optional: needs pybind11 and Python's
# development headers. Built into <build>/python; add that to PYTHONPATH.
option(PUKE_PYTHON "Build the Python module, if pybind11 is available" ON)
if(PUKE_PYTHON)
    find_package(Python 3.8 COMPONENTS Interpreter Development.Module)
    set(PYBIND11_FINDPYTHON ON)
    # pybind11 from pip (pip's own build installs it so) says where it is.
    if(Python_FOUND)
        execute_process(COMMAND ${Python_EXECUTABLE} -m pybind11 --cmakedir
                        OUTPUT_VARIABLE pybind11_hint OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    endif()
    find_package(pybind11 2.6 CONFIG QUIET HINTS ${pybind11_hint})
    if(Python_FOUND AND pybind11_FOUND)
        pybind11_add_module(puke_python python/module.cpp)
        set_target_properties(puke_python PROPERTIES
            OUTPUT_NAME puke
            LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/python)
        target_link_libraries(puke_python PRIVATE puke_core)
        target_compile_definitions(puke_python PRIVATE PUKE_VERSION="${PROJECT_VERSION}")
        if(NOT MSVC)
            target_compile_options(puke_python PRIVATE -Wall -Wextra -Wpedantic)
        endif()

        if(PUKE_TESTS)
            # The MCP server, through a real MCP client (skipped without the MCP SDK).
            add_test(NAME mcp
                     COMMAND ${Python_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_mcp.py
                             ${CMAKE_CURRENT_SOURCE_DIR}/python/puke_mcp.py ${CMAKE_CURRENT_BINARY_DIR}/python
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
            set_tests_properties(mcp PROPERTIES ENVIRONMENT "OCIO=" SKIP_RETURN_CODE 77 TIMEOUT 120)
            if(TARGET puke_gui)
                # ... and working on the project open in a real puke_gui (offscreen).
                add_test(NAME mcp_gui
                         COMMAND ${Python_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_mcp_gui.py
                                 ${CMAKE_CURRENT_SOURCE_DIR}/python/puke_mcp.py ${CMAKE_CURRENT_BINARY_DIR}/python
                                 $<TARGET_FILE:puke_gui>
                         WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
                set_tests_properties(mcp_gui PROPERTIES ENVIRONMENT "OCIO=" SKIP_RETURN_CODE 77 TIMEOUT 180)
            endif()
            add_test(NAME python
                     COMMAND ${Python_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_python.py
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
            set_tests_properties(python PROPERTIES
                ENVIRONMENT "PYTHONPATH=${CMAKE_CURRENT_BINARY_DIR}/python;OCIO=;OFX_PLUGIN_PATH=${PUKE_OFX_TEST_DIR}")
            if(TARGET puke_test_ofx_plugins)
                add_dependencies(puke_python puke_test_ofx_plugins)
            endif()
            # The recipe book: recipes read, and example comps measure as they say (with the footage).
            add_test(NAME recipes
                     COMMAND ${Python_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_recipes.py
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
            set_tests_properties(recipes PROPERTIES
                ENVIRONMENT "PYTHONPATH=${CMAKE_CURRENT_BINARY_DIR}/python;OCIO=" TIMEOUT 300)
        endif()
        message(STATUS "Python module: building for ${Python_EXECUTABLE}")
    else()
        message(STATUS "Python module: skipped (needs pybind11 and Python development headers)")
    endif()
endif()

# --- Installing (cmake --install build --prefix DIR) ---
#
#   bin/                  puke_gui, puke_render, puke-mcp (the MCP server)
#   lib/puke/python/      the Python module (import puke), the MCP server
#                         and the recipe book's reader
#   share/puke/recipes/   the recipe book (get_footage.py downloads its
#                         footage next to it)
#   share/puke/blender/   the Blender add-ons
#   share/applications/, share/icons/   puke_gui's desktop entry and icon
#
# The Python files find each other, and the recipes, by these relative
# places: keep them together.
#
# pip (scikit-build-core, pyproject.toml) installs only the Python side,
# into site-packages: the module, the MCP server, the recipe reader and the
# recipe book (as puke_recipe_book).
if(SKBUILD)
    install(TARGETS puke_python LIBRARY DESTINATION .)
    install(FILES python/puke_mcp.py python/puke_recipes.py DESTINATION .)
    install(DIRECTORY recipes/ DESTINATION puke_recipe_book
            PATTERN footage EXCLUDE PATTERN __pycache__ EXCLUDE)
    return()
endif()
set(PUKE_INSTALL_PYTHONDIR lib/puke/python)
install(TARGETS puke_render RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
if(TARGET puke_gui)
    install(TARGETS puke_gui RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    install(FILES packaging/puke.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
    foreach(size ${PUKE_ICON_SIZES})
        install(FILES packaging/icons/${size}.png DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/${size}x${size}/apps
                RENAME puke.png)
    endforeach()
endif()
if(TARGET puke_python)
    install(TARGETS puke_python LIBRARY DESTINATION ${PUKE_INSTALL_PYTHONDIR})
    install(FILES python/puke_mcp.py python/puke_recipes.py DESTINATION ${PUKE_INSTALL_PYTHONDIR})
    # puke-mcp runs the MCP server with the Python the module was built for
    # (PUKE_PYTHON overrides it).
    configure_file(packaging/puke-mcp.in ${CMAKE_CURRENT_BINARY_DIR}/puke-mcp @ONLY)
    install(PROGRAMS ${CMAKE_CURRENT_BINARY_DIR}/puke-mcp DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
install(DIRECTORY recipes/ DESTINATION ${CMAKE_INSTALL_DATADIR}/puke/recipes
        PATTERN footage EXCLUDE PATTERN __pycache__ EXCLUDE)
install(FILES tools/blender/puke_export_camera.py tools/blender/puke_set_extension.py
        DESTINATION ${CMAKE_INSTALL_DATADIR}/puke/blender)
install(FILES README.md LICENSE DESTINATION ${CMAKE_INSTALL_DOCDIR})

if(PUKE_TESTS)
    # Installs into a temporary folder and runs what's installed from there.
    if(TARGET puke_python)
        add_test(NAME install
                 COMMAND ${Python_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_install.py
                         ${CMAKE_COMMAND} ${CMAKE_CURRENT_BINARY_DIR}
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
        set_tests_properties(install PROPERTIES ENVIRONMENT "OCIO=;PYTHONPATH=;QT_QPA_PLATFORM=offscreen" TIMEOUT 300)
    endif()
endif()
