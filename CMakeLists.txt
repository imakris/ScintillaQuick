cmake_minimum_required(VERSION 3.24)

project(
    ScintillaQuick
    VERSION 0.1.0
    LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
include(cmake/ScintillaQuickLexilla.cmake)
include(cmake/ScintillaQuickSyntax.cmake)
include(CTest)

# Project-level options.
option(SCINTILLAQUICK_BUILD_EXAMPLES
    "Build the example applications (scintillaquick_minimal_editor)" OFF)
option(SCINTILLAQUICK_BUILD_BENCHMARKS
    "Build the embedded-editor and source-preview benchmark applications" OFF)
set(scintillaquick_default_native_tests ON)
if(EMSCRIPTEN)
    set(scintillaquick_default_native_tests OFF)
endif()
option(SCINTILLAQUICK_BUILD_TESTS
    "Build the native test suite (gated on BUILD_TESTING as well)" ${scintillaquick_default_native_tests})
option(SCINTILLAQUICK_BUILD_SYNTAX
    "Build the optional default syntax companion" OFF)
option(SCINTILLAQUICK_BUILD_BROWSER_DEMO
    "Build the standalone Qt Quick editor used by the browser demo" OFF)
option(SCINTILLAQUICK_BUILD_BROWSER_TESTS
    "Build asynchronous tests for execution in a WebAssembly browser" OFF)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
# CMAKE_AUTOUIC is intentionally NOT enabled: the project contains no .ui
# files, so running `uic` on every build is pure overhead.

# Keep source builds and installed consumers on the same Qt baseline.
set(scintillaquick_qt6_minimum_version 6.12)

find_package(
    Qt6 ${scintillaquick_qt6_minimum_version} REQUIRED
    COMPONENTS
        Core
        Gui
        Qml
        Quick)

set(scintillaquick_scintilla_sources
    third_party/scintilla/src/AutoComplete.cxx
    third_party/scintilla/src/CallTip.cxx
    third_party/scintilla/src/CaseConvert.cxx
    third_party/scintilla/src/CaseFolder.cxx
    third_party/scintilla/src/CellBuffer.cxx
    third_party/scintilla/src/ChangeHistory.cxx
    third_party/scintilla/src/CharClassify.cxx
    third_party/scintilla/src/CharacterCategoryMap.cxx
    third_party/scintilla/src/CharacterType.cxx
    third_party/scintilla/src/ContractionState.cxx
    third_party/scintilla/src/DBCS.cxx
    third_party/scintilla/src/Decoration.cxx
    third_party/scintilla/src/Document.cxx
    third_party/scintilla/src/EditModel.cxx
    third_party/scintilla/src/EditView.cxx
    third_party/scintilla/src/Editor.cxx
    third_party/scintilla/src/Geometry.cxx
    third_party/scintilla/src/Indicator.cxx
    third_party/scintilla/src/KeyMap.cxx
    third_party/scintilla/src/LineMarker.cxx
    third_party/scintilla/src/MarginView.cxx
    third_party/scintilla/src/PerLine.cxx
    third_party/scintilla/src/PositionCache.cxx
    third_party/scintilla/src/RESearch.cxx
    third_party/scintilla/src/RunStyles.cxx
    third_party/scintilla/src/ScintillaBase.cxx
    third_party/scintilla/src/Selection.cxx
    third_party/scintilla/src/Style.cxx
    third_party/scintilla/src/UndoHistory.cxx
    third_party/scintilla/src/UniConversion.cxx
    third_party/scintilla/src/UniqueString.cxx
    third_party/scintilla/src/ViewStyle.cxx
    third_party/scintilla/src/XPM.cxx)

add_library(scintillaquick_scintilla_objects OBJECT
    ${scintillaquick_scintilla_sources})
if(BUILD_SHARED_LIBS)
    set_target_properties(scintillaquick_scintilla_objects PROPERTIES
        POSITION_INDEPENDENT_CODE ON)
endif()
target_compile_features(scintillaquick_scintilla_objects PUBLIC cxx_std_20)
target_include_directories(
    scintillaquick_scintilla_objects
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/scintilla/include
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/scintilla/src)
target_compile_definitions(
    scintillaquick_scintilla_objects
    PRIVATE
        SCINTILLA_QT_QML=1
        MAKING_LIBRARY=1
        _CRT_SECURE_NO_DEPRECATE=1)
target_link_libraries(scintillaquick_scintilla_objects
    PUBLIC Qt6::Core Qt6::Gui)
if(EMSCRIPTEN)
    # wasm32 has 32-bit int and ptrdiff_t, but ptrdiff_t is long, not int.
    # Use Scintilla's existing switch for the additional RunStyles instances.
    target_compile_definitions(scintillaquick_scintilla_objects PRIVATE
        PTRDIFF_DOESNT_ALIAS_INT=1)
endif()
if(MSVC)
    target_compile_options(scintillaquick_scintilla_objects PRIVATE /FS)
endif()

# BUILD_SHARED_LIBS (CMake built-in) switches the library between static
# and shared. Default to static.
if(NOT DEFINED BUILD_SHARED_LIBS)
    set(BUILD_SHARED_LIBS OFF)
endif()

set(scintillaquick_sources
    include/scintillaquick/scintillaquick_item.h
    include/scintillaquick/scintillaquick_occurrences.h
    src/public/scintillaquick_occurrences.cpp
    src/public/scintillaquick_find_range_p.h
    src/public/scintillaquick_find_range_p.cpp
    include/scintillaquick/scintillaquick_source_preview.h
    src/public/scintillaquick_source_preview.cpp
    src/render/scintillaquick_source_preview_raster_p.h
    src/render/scintillaquick_source_preview_raster.cpp
    src/core/scintillaquick_core.cpp
    src/core/scintillaquick_dispatch_table.h
    src/core/scintillaquick_core.h
    src/core/scintillaquick_text_encoding.h
    src/platform/scintillaquick_platqt.cpp
    src/platform/scintillaquick_platqt.h
    src/render/scintillaquick_scene_graph_renderer.cpp
    src/render/scintillaquick_scene_graph_renderer.h
    src/public/scintillaquick_find_panel.cpp
    src/public/scintillaquick_item.cpp
    $<TARGET_OBJECTS:scintillaquick_scintilla_objects>)

add_library(ScintillaQuick ${scintillaquick_sources})
add_library(ScintillaQuick::ScintillaQuick ALIAS ScintillaQuick)

# Private implementation tests must not turn internal classes into DLL exports.
# Public tests still link ScintillaQuick; only internal tests use this static copy.
set(scintillaquick_library_targets ScintillaQuick)
if(BUILD_SHARED_LIBS AND BUILD_TESTING AND SCINTILLAQUICK_BUILD_TESTS)
    add_library(scintillaquick_test_implementation STATIC ${scintillaquick_sources})
    list(APPEND scintillaquick_library_targets scintillaquick_test_implementation)
endif()

foreach(scintillaquick_library_target IN LISTS scintillaquick_library_targets)

    target_compile_features(${scintillaquick_library_target} PUBLIC cxx_std_20)

    if(MSVC)
        target_compile_options(${scintillaquick_library_target} PRIVATE /FS)
    endif()

    target_compile_definitions(
        ${scintillaquick_library_target}
        PRIVATE
            SCINTILLA_QT_QML=1
            MAKING_LIBRARY=1
            _CRT_SECURE_NO_DEPRECATE=1)

    # When building as a static library the SCINTILLAQUICK_EXPORT macro needs
    # to resolve to an empty expansion on Windows. When building shared, the
    # macro must expand to dllexport/dllimport on the library/consumer side
    # respectively; the header already handles that via MAKING_LIBRARY.
    get_target_property(scintillaquick_library_type ${scintillaquick_library_target} TYPE)
    if(scintillaquick_library_type STREQUAL "STATIC_LIBRARY")
        target_compile_definitions(
            ${scintillaquick_library_target}
            PUBLIC
                SCINTILLAQUICK_STATIC_DEFINE=1)
    endif()

    target_include_directories(
        ${scintillaquick_library_target}
        PUBLIC
            # Consumers get the main header and the Scintilla *public* API
            # (Scintilla.h, ScintillaTypes.h, ScintillaMessages.h,
            # ScintillaStructures.h) which the public header references.
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/third_party/scintilla/include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/scintillaquick/third_party/scintilla/include>
            # Scintilla's *internal* src/ headers (Debugging.h, Geometry.h,
            # Platform.h, Editor.h, ...) are only needed by in-tree TUs that
            # include scintillaquick_core.h (the core .cpp itself and the
            # test-support validation access). Expose them on the
            # BUILD_INTERFACE so those in-tree consumers compile, but deliberately
            # do NOT expose them on the INSTALL_INTERFACE: downstream consumers
            # should not need to know about Scintilla's internals to link the
            # installed package.
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/third_party/scintilla/src>
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src/core
            ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
            ${CMAKE_CURRENT_SOURCE_DIR}/src/render
            ${CMAKE_CURRENT_SOURCE_DIR}/third_party/scintilla/include
            ${CMAKE_CURRENT_SOURCE_DIR}/third_party/scintilla/src)

    target_link_libraries(
        ${scintillaquick_library_target}
        PUBLIC
            Qt6::Core
            Qt6::Gui
            Qt6::Quick
        PRIVATE
            Qt6::Qml)

endforeach()

set(scintillaquick_example_common_include_dir
    ${CMAKE_CURRENT_SOURCE_DIR}/examples/common)

if(SCINTILLAQUICK_BUILD_EXAMPLES)
    find_package(
        Qt6 ${scintillaquick_qt6_minimum_version} REQUIRED
        COMPONENTS QuickControls2)

    qt_add_executable(
        scintillaquick_minimal_editor
        examples/minimal_editor/main.cpp)

    if(EMSCRIPTEN)
        qt_add_resources(scintillaquick_minimal_editor minimal_font
            PREFIX "/" FILES fonts/Cousine/Cousine-Regular.ttf)
        qt_import_plugins(scintillaquick_minimal_editor
            EXCLUDE_BY_TYPE imageformats iconengines)
    endif()

    target_include_directories(
        scintillaquick_minimal_editor
        PRIVATE
            ${scintillaquick_example_common_include_dir})

    target_link_libraries(
        scintillaquick_minimal_editor
        PRIVATE
            ScintillaQuick::ScintillaQuick
            Qt6::Core
            Qt6::Gui
            Qt6::Quick)

endif()

if(SCINTILLAQUICK_BUILD_BENCHMARKS)
    add_executable(
        scintillaquick_embedded_benchmark
        benchmarks/embedded_editor/main.cpp)

    target_include_directories(
        scintillaquick_embedded_benchmark
        PRIVATE
            ${scintillaquick_example_common_include_dir}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/support)

    target_link_libraries(
        scintillaquick_embedded_benchmark
        PRIVATE
            ScintillaQuick::ScintillaQuick
            Qt6::Core
            Qt6::Gui
            Qt6::Quick)

    add_executable(scintillaquick_source_preview_benchmark
        benchmarks/source_preview/main.cpp)
    target_include_directories(scintillaquick_source_preview_benchmark PRIVATE
        ${scintillaquick_example_common_include_dir})
    target_link_libraries(scintillaquick_source_preview_benchmark PRIVATE
        ScintillaQuick::ScintillaQuick Qt6::Core Qt6::Gui Qt6::Quick)
endif()

if(SCINTILLAQUICK_BUILD_SYNTAX)
    scintillaquick_add_syntax()
endif()

if(SCINTILLAQUICK_BUILD_BROWSER_DEMO)
    find_package(Qt6 ${scintillaquick_qt6_minimum_version} REQUIRED COMPONENTS QuickControls2)
    qt_add_executable(scintillaquick_browser_editor
        examples/browser_editor/main.cpp)
    target_link_libraries(scintillaquick_browser_editor PRIVATE
        ScintillaQuick::ScintillaQuick Qt6::Quick Qt6::Qml Qt6::QuickControls2)
    # Hosts can supply their existing horizontal Qt Quick control directly.
    # Standalone builds use Qt's Basic ScrollBar. Both use the same C++ preview.
    set(SCINTILLAQUICK_BROWSER_SCROLLBAR_QML "" CACHE FILEPATH
        "Optional host EditorScrollBar.qml for the demo's horizontal scrollbar")
    set(demo_scrollbar "${SCINTILLAQUICK_BROWSER_SCROLLBAR_QML}")
    if(NOT demo_scrollbar)
        set(demo_scrollbar "${CMAKE_CURRENT_SOURCE_DIR}/examples/browser_editor/BasicScrollBar.qml")
    elseif(NOT EXISTS "${demo_scrollbar}")
        message(FATAL_ERROR "Cannot find SCINTILLAQUICK_BROWSER_SCROLLBAR_QML: ${demo_scrollbar}")
    endif()
    set_source_files_properties("${demo_scrollbar}" PROPERTIES QT_RESOURCE_ALIAS "EditorScrollBar.qml")
    set_source_files_properties(examples/browser_editor/EditorView.qml PROPERTIES QT_RESOURCE_ALIAS "EditorView.qml")
    qt_add_resources(scintillaquick_browser_editor demo_view PREFIX "/editor"
        FILES examples/browser_editor/EditorView.qml "${demo_scrollbar}")
    if(SCINTILLAQUICK_BUILD_SYNTAX)
        target_link_libraries(scintillaquick_browser_editor PRIVATE ScintillaQuick::Syntax)
        target_compile_definitions(scintillaquick_browser_editor PRIVATE
            SCINTILLAQUICK_DEMO_SYNTAX=1)
    endif()
    set(SCINTILLAQUICK_BROWSER_TEXT_PROVIDER "" CACHE PATH
        "Optional host source directory providing BrowserText and browser_text.h")
    if(SCINTILLAQUICK_BROWSER_TEXT_PROVIDER)
        if(NOT SCINTILLAQUICK_BUILD_SYNTAX)
            message(FATAL_ERROR "The browser text provider requires SCINTILLAQUICK_BUILD_SYNTAX")
        endif()
        add_subdirectory("${SCINTILLAQUICK_BROWSER_TEXT_PROVIDER}" browser_text)
        target_link_libraries(scintillaquick_browser_editor PRIVATE BrowserText)
        target_compile_definitions(scintillaquick_browser_editor PRIVATE SCINTILLAQUICK_DEMO_HOST_TEXT=1)
    endif()
    set(SCINTILLAQUICK_BROWSER_COMBO_PROVIDER "" CACHE FILEPATH
        "Optional host CMake file supplying BrowserCombo.qml to the demo")
    if(SCINTILLAQUICK_BROWSER_COMBO_PROVIDER)
        include("${SCINTILLAQUICK_BROWSER_COMBO_PROVIDER}")
        browser_add_combo(scintillaquick_browser_editor)
    else()
        set_source_files_properties(examples/browser_editor/BasicCombo.qml PROPERTIES QT_RESOURCE_ALIAS "BrowserCombo.qml")
        qt_add_resources(scintillaquick_browser_editor demo_combo PREFIX "/editor"
            FILES examples/browser_editor/BasicCombo.qml)
    endif()
    # Match Logonomic's code and UI fonts. These resources belong only to the
    # standalone demo; consumers remain free to provide their own fonts.
    qt_add_resources(scintillaquick_browser_editor demo_font
        PREFIX "/" FILES
            fonts/Logonomic/UbuntuSansMonoDerivativeVnm-Regular.ttf
            fonts/Logonomic/RobotoCondensed-Regular.ttf)
    if(EMSCRIPTEN)
        # Only the Basic style is used. Auto-scanning generic Controls imports
        # otherwise brings in every optional platform style.
        set_target_properties(scintillaquick_browser_editor PROPERTIES QT_QML_MODULE_NO_IMPORT_SCAN TRUE)
        target_link_libraries(scintillaquick_browser_editor PRIVATE
            Qt6::qtquick2plugin Qt6::qtquickcontrols2plugin Qt6::qtquickcontrols2basicstyleplugin)
        # These text-only examples do not decode images. Keep application
        # plugin selection out of the embeddable component target.
        qt_import_plugins(scintillaquick_browser_editor
            EXCLUDE_BY_TYPE imageformats iconengines)
    endif()
endif()

if(EMSCRIPTEN AND SCINTILLAQUICK_BUILD_BROWSER_TESTS)
    qt_add_executable(scintillaquick_wasm_preview_test tests/wasm_preview/main.cpp)
    target_include_directories(scintillaquick_wasm_preview_test PRIVATE
        tests/support examples/common src/core src/platform src/render)
    target_link_libraries(scintillaquick_wasm_preview_test PRIVATE
        ScintillaQuick::ScintillaQuick Qt6::Quick)
    qt_add_resources(scintillaquick_wasm_preview_test preview_font
        PREFIX "/" FILES fonts/Cousine/Cousine-Regular.ttf)
endif()

if(BUILD_TESTING AND SCINTILLAQUICK_BUILD_TESTS)
    add_subdirectory(tests)
endif()

install(
    TARGETS ScintillaQuick
    EXPORT ScintillaQuickTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

install(
    DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    FILES_MATCHING
        PATTERN "*.h")

install(
    FILES
        third_party/scintilla/include/Scintilla.h
        third_party/scintilla/include/ScintillaTypes.h
        third_party/scintilla/include/ScintillaMessages.h
        third_party/scintilla/include/ScintillaStructures.h
        third_party/scintilla/include/Sci_Position.h
        third_party/scintilla/include/ILexer.h
        third_party/scintilla/include/ILoader.h
        third_party/scintilla/include/SciLexer.h
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/scintillaquick/third_party/scintilla/include)

# Note: third_party/scintilla/src/ headers are deliberately NOT installed.
# They are Scintilla's internal implementation and should not be visible to
# downstream consumers of the installed package. See target_include_directories
# above for the BUILD_INTERFACE-only exposure used by in-tree tests.

set(scintillaquick_package_install_dir
    ${CMAKE_INSTALL_LIBDIR}/cmake/ScintillaQuick)

configure_package_config_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/ScintillaQuickConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/ScintillaQuickConfig.cmake
    INSTALL_DESTINATION ${scintillaquick_package_install_dir})

write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/ScintillaQuickConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)

install(
    EXPORT ScintillaQuickTargets
    FILE ScintillaQuickTargets.cmake
    NAMESPACE ScintillaQuick::
    DESTINATION ${scintillaquick_package_install_dir})

install(
    FILES
        ${CMAKE_CURRENT_BINARY_DIR}/ScintillaQuickConfig.cmake
        ${CMAKE_CURRENT_BINARY_DIR}/ScintillaQuickConfigVersion.cmake
        ${CMAKE_CURRENT_SOURCE_DIR}/cmake/ScintillaQuickLexilla.cmake
        ${CMAKE_CURRENT_SOURCE_DIR}/cmake/lexilla-cpp-doc-comments.patch
        ${CMAKE_CURRENT_SOURCE_DIR}/cmake/ScintillaQuickSyntax.cmake
        ${CMAKE_CURRENT_SOURCE_DIR}/src/syntax/scintillaquick_syntax.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/cmake/LexillaConfig.cmake.in
    DESTINATION ${scintillaquick_package_install_dir})
