include_guard(GLOBAL)

# Available to source consumers and users of the installed core package.
function(scintillaquick_add_syntax)
    if(TARGET ScintillaQuick::Syntax)
        return()
    endif()
    scintillaquick_add_lexilla()
    get_target_property(syntax_lexers Lexilla::Lexilla SCINTILLAQUICK_LEXILLA_LEXERS)
    if(syntax_lexers AND NOT syntax_lexers STREQUAL "ALL")
        foreach(syntax_required_lexer IN ITEMS CPP PYTHON JSON CMAKE RUST NULL)
            if(NOT syntax_required_lexer IN_LIST syntax_lexers)
                message(FATAL_ERROR
                    "ScintillaQuick::Syntax needs the ${syntax_required_lexer} Lexilla source; "
                    "add it to SCINTILLAQUICK_LEXILLA_LEXERS or use ALL")
            endif()
        endforeach()
    endif()

    set(syntax_source "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/scintillaquick_syntax.cpp")
    if(NOT EXISTS "${syntax_source}")
        set(syntax_source "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/syntax/scintillaquick_syntax.cpp")
    endif()
    add_library(scintillaquick_syntax STATIC "${syntax_source}")
    add_library(ScintillaQuick::Syntax ALIAS scintillaquick_syntax)
    set_target_properties(scintillaquick_syntax PROPERTIES
        EXPORT_NAME Syntax
        POSITION_INDEPENDENT_CODE ON)
    target_compile_features(scintillaquick_syntax PUBLIC cxx_std_20)
    target_link_libraries(scintillaquick_syntax
        PUBLIC ScintillaQuick::ScintillaQuick
        PRIVATE Lexilla::Lexilla)

    include(GNUInstallDirs)
    install(TARGETS scintillaquick_syntax EXPORT ScintillaQuickSyntaxTargets
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
    install(EXPORT ScintillaQuickSyntaxTargets
        FILE ScintillaQuickSyntaxTargets.cmake NAMESPACE ScintillaQuick::
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/ScintillaQuick")
endfunction()
