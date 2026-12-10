include_guard(GLOBAL)

# ALL preserves the native catalogue. Size-sensitive applications can name the
# Lex*.cxx stems, for example "CPP;Python;JSON;Cmake;Rust". Null is always kept
# so unknown file types have a real plain-text lexer. A parent-provided or
# installed Lexilla target already has its own catalogue and is used as-is.
set(SCINTILLAQUICK_LEXILLA_LEXERS "ALL" CACHE STRING
    "Lexilla lexer source names to build (ALL, or a semicolon-separated list)")

# Consumers opt in to Lexilla; the editor itself has no lexer dependency.
function(scintillaquick_add_lexilla)
    cmake_parse_arguments(PARSE_ARGV 0 lexilla "" "SOURCE_DIR" "")
    if(TARGET Lexilla::Lexilla)
        return()
    endif()
    if("${lexilla_SOURCE_DIR}" STREQUAL "")
        set(lexilla_SOURCE_DIR "${FETCHCONTENT_SOURCE_DIR_LEXILLA}")
    endif()
    if(NOT "${lexilla_SOURCE_DIR}" STREQUAL "" AND
            NOT EXISTS "${lexilla_SOURCE_DIR}/src/Lexilla.cxx")
        message(FATAL_ERROR "Lexilla source checkout is incomplete: ${lexilla_SOURCE_DIR}")
    endif()
    if("${lexilla_SOURCE_DIR}" STREQUAL "")
        find_package(Lexilla CONFIG QUIET)
        if(TARGET Lexilla::Lexilla)
            return()
        endif()
        include(FetchContent)
        FetchContent_Declare(lexilla
            GIT_REPOSITORY https://github.com/ScintillaOrg/lexilla.git
            GIT_TAG c7e25ae29a13382829463c4905a8a5c3874688ef # Lexilla 5.6.0
            GIT_SHALLOW FALSE)
        FetchContent_GetProperties(lexilla)
        if(NOT lexilla_POPULATED)
            FetchContent_Populate(lexilla)
        endif()
    endif()
    if(NOT EXISTS "${lexilla_SOURCE_DIR}/src/Lexilla.cxx")
        message(FATAL_ERROR "Lexilla source checkout is incomplete: ${lexilla_SOURCE_DIR}")
    endif()
    file(REAL_PATH "${lexilla_SOURCE_DIR}" lexilla_source_dir)

    # Patch a build-local copy so supplied source checkouts remain unchanged.
    set(lexilla_build_source_dir "${CMAKE_CURRENT_BINARY_DIR}/scintillaquick-lexilla")
    file(GLOB_RECURSE lexilla_stale_inputs LIST_DIRECTORIES FALSE
        "${lexilla_build_source_dir}/*")
    file(GLOB_RECURSE lexilla_inputs CONFIGURE_DEPENDS LIST_DIRECTORIES FALSE
        "${lexilla_source_dir}/include/*" "${lexilla_source_dir}/lexlib/*"
        "${lexilla_source_dir}/lexers/*" "${lexilla_source_dir}/src/*")
    foreach(lexilla_input IN LISTS lexilla_inputs)
        file(RELATIVE_PATH lexilla_relative_path "${lexilla_source_dir}" "${lexilla_input}")
        set(lexilla_build_input "${lexilla_build_source_dir}/${lexilla_relative_path}")
        list(REMOVE_ITEM lexilla_stale_inputs "${lexilla_build_input}")
        if(lexilla_relative_path STREQUAL "lexers/LexCPP.cxx")
            find_package(Git REQUIRED)
            set(lexilla_patch "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/lexilla-cpp-doc-comments.patch")
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${lexilla_patch}")
            set(lexilla_patch_dir "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/lexilla-cpp-patch")
            configure_file("${lexilla_input}" "${lexilla_patch_dir}/LexCPP.cxx" COPYONLY)
            # The build tree may itself be inside a Git checkout. Apply only to the scratch copy.
            set(lexilla_apply "${GIT_EXECUTABLE}" --git-dir=. --work-tree=. -c core.autocrlf=input apply -p2)
            execute_process(COMMAND ${lexilla_apply} "${lexilla_patch}"
                WORKING_DIRECTORY "${lexilla_patch_dir}" RESULT_VARIABLE patch_result ERROR_VARIABLE patch_error)
            if(NOT patch_result EQUAL 0)
                execute_process(COMMAND ${lexilla_apply} --reverse --check "${lexilla_patch}"
                    WORKING_DIRECTORY "${lexilla_patch_dir}" RESULT_VARIABLE reverse_result ERROR_QUIET)
                if(NOT reverse_result EQUAL 0)
                    message(FATAL_ERROR "Cannot apply the Lexilla C++ documentation comment fix: ${patch_error}")
                endif()
            endif()
            file(MAKE_DIRECTORY "${lexilla_build_source_dir}/lexers")
            file(COPY_FILE "${lexilla_patch_dir}/LexCPP.cxx" "${lexilla_build_input}" ONLY_IF_DIFFERENT)
        elseif(lexilla_relative_path STREQUAL "lexlib/OptionSet.h")
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${lexilla_input}")
            file(READ "${lexilla_input}" lexilla_optionset)
            # OptionSet must declare its conversions instead of relying on transitive includes.
            string(REGEX REPLACE "(^|[^A-Za-z0-9_:])atoi[ \t]*\\("
                "\\1std::atoi(" lexilla_optionset "${lexilla_optionset}")
            set(lexilla_optionset "#include <cstdlib>\n\n${lexilla_optionset}")
            set(lexilla_previous_optionset "")
            if(EXISTS "${lexilla_build_input}")
                file(READ "${lexilla_build_input}" lexilla_previous_optionset)
            endif()
            if(NOT lexilla_optionset STREQUAL lexilla_previous_optionset)
                file(WRITE "${lexilla_build_input}" "${lexilla_optionset}")
            endif()
        else()
            configure_file("${lexilla_input}" "${lexilla_build_input}" COPYONLY)
        endif()
    endforeach()
    if(lexilla_stale_inputs)
        file(REMOVE ${lexilla_stale_inputs})
    endif()
    file(GLOB lexilla_library_sources CONFIGURE_DEPENDS
        "${lexilla_build_source_dir}/lexlib/*.cxx")
    file(GLOB lexilla_all_lexer_sources CONFIGURE_DEPENDS
        "${lexilla_build_source_dir}/lexers/*.cxx")
    string(TOUPPER "${SCINTILLAQUICK_LEXILLA_LEXERS}" lexilla_requested)
    if(lexilla_requested STREQUAL "ALL")
        set(lexilla_lexer_sources ${lexilla_all_lexer_sources})
        set(lexilla_selected ALL)
    else()
        if(NOT lexilla_requested OR "ALL" IN_LIST lexilla_requested)
            message(FATAL_ERROR
                "SCINTILLAQUICK_LEXILLA_LEXERS must be ALL or a nonempty list of Lex*.cxx stems")
        endif()
        list(APPEND lexilla_requested NULL)
        list(REMOVE_DUPLICATES lexilla_requested)
        set(lexilla_selected "")
        set(lexilla_lexer_sources "")
        set(lexilla_selected_modules "")
        foreach(lexilla_source IN LISTS lexilla_all_lexer_sources)
            get_filename_component(lexilla_name "${lexilla_source}" NAME_WE)
            string(REGEX REPLACE "^Lex" "" lexilla_name "${lexilla_name}")
            string(TOUPPER "${lexilla_name}" lexilla_name_upper)
            if(lexilla_name_upper IN_LIST lexilla_requested)
                list(APPEND lexilla_selected "${lexilla_name_upper}")
                list(APPEND lexilla_lexer_sources "${lexilla_source}")
                file(READ "${lexilla_source}" lexilla_source_text)
                string(REGEX MATCHALL "LexerModule[ \t]+lm[A-Za-z0-9_]+[ \t]*\\("
                    lexilla_module_declarations "${lexilla_source_text}")
                if(NOT lexilla_module_declarations)
                    message(FATAL_ERROR "No Lexilla modules found in ${lexilla_source}")
                endif()
                foreach(lexilla_declaration IN LISTS lexilla_module_declarations)
                    string(REGEX MATCH "lm[A-Za-z0-9_]+" lexilla_module "${lexilla_declaration}")
                    list(APPEND lexilla_selected_modules "${lexilla_module}")
                endforeach()
            endif()
        endforeach()
        foreach(lexilla_name IN LISTS lexilla_requested)
            if(NOT lexilla_name IN_LIST lexilla_selected)
                message(FATAL_ERROR "Unknown Lexilla lexer source name: ${lexilla_name}")
            endif()
        endforeach()

        # Keep upstream's entry points and catalogue implementation. Only filter
        # its generated list, otherwise it retains every lexer in a static link.
        set(lexilla_catalogue_path "${lexilla_build_source_dir}/src/Lexilla.cxx")
        file(READ "${lexilla_catalogue_path}" lexilla_catalogue)
        string(REGEX MATCHALL "&lm[A-Za-z0-9_]+," lexilla_catalogue_entries "${lexilla_catalogue}")
        foreach(lexilla_entry IN LISTS lexilla_catalogue_entries)
            string(REGEX MATCH "lm[A-Za-z0-9_]+" lexilla_module "${lexilla_entry}")
            if(NOT lexilla_module IN_LIST lexilla_selected_modules)
                string(REPLACE "${lexilla_entry}" "" lexilla_catalogue "${lexilla_catalogue}")
            endif()
        endforeach()
        foreach(lexilla_module IN LISTS lexilla_selected_modules)
            if(NOT "&${lexilla_module}," IN_LIST lexilla_catalogue_entries)
                message(FATAL_ERROR "Selected module ${lexilla_module} is missing from Lexilla's catalogue")
            endif()
        endforeach()
        file(WRITE "${lexilla_catalogue_path}" "${lexilla_catalogue}")
        message(STATUS "ScintillaQuick Lexilla selection: ${lexilla_selected}")
    endif()
    add_library(scintillaquick_lexilla STATIC
        "${lexilla_build_source_dir}/src/Lexilla.cxx"
        ${lexilla_library_sources} ${lexilla_lexer_sources})
    add_library(Lexilla::Lexilla ALIAS scintillaquick_lexilla)
    set_target_properties(scintillaquick_lexilla PROPERTIES
        EXPORT_NAME Lexilla
        POSITION_INDEPENDENT_CODE ON
        SCINTILLAQUICK_LEXILLA_LEXERS "${lexilla_selected}"
        EXPORT_PROPERTIES SCINTILLAQUICK_LEXILLA_LEXERS
        SCINTILLAQUICK_LEXILLA_SOURCE_DIR "${lexilla_source_dir}")
    target_compile_features(scintillaquick_lexilla PUBLIC cxx_std_20)
    target_compile_definitions(scintillaquick_lexilla PRIVATE _CRT_SECURE_NO_DEPRECATE=1)
    target_include_directories(scintillaquick_lexilla
        PUBLIC
            $<BUILD_INTERFACE:${lexilla_build_source_dir}/include>
            $<INSTALL_INTERFACE:include/lexilla>
        PRIVATE "${lexilla_build_source_dir}/lexlib" "${lexilla_build_source_dir}/lexers")
    target_link_libraries(scintillaquick_lexilla PUBLIC ScintillaQuick::ScintillaQuick)
    if(MSVC)
        target_compile_options(scintillaquick_lexilla PRIVATE /W0)
    else()
        target_compile_options(scintillaquick_lexilla PRIVATE -w)
    endif()

    include(GNUInstallDirs)
    install(TARGETS scintillaquick_lexilla EXPORT ScintillaQuickLexillaTargets
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
    install(DIRECTORY "${lexilla_source_dir}/include/"
        DESTINATION include/lexilla FILES_MATCHING PATTERN "*.h")
    install(EXPORT ScintillaQuickLexillaTargets
        FILE LexillaTargets.cmake NAMESPACE Lexilla::
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Lexilla")
    configure_file("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/LexillaConfig.cmake.in"
        "${CMAKE_CURRENT_BINARY_DIR}/lexilla-package/LexillaConfig.cmake" COPYONLY)
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/lexilla-package/LexillaConfig.cmake"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Lexilla")
endfunction()
