cmake_minimum_required(VERSION 3.21)

project(BatCode
    VERSION 0.2.0
    DESCRIPTION "Editor de texto con Git integrado"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Tipo de compilación" FORCE)
endif()

# --- Qt 6 -------------------------------------------------------------------
find_package(Qt6 6.2 REQUIRED COMPONENTS Core Gui Widgets Network OpenGL OpenGLWidgets)
# Módulos opcionales de los visores: sin ellos BatCode compila igual y el visor lo explica
#   Svg                        → SVG vectorial (si falta, se usa el plugin de imagen)
#   Multimedia + Widgets       → vídeo y audio
#   Pdf + PdfWidgets (≥ 6.4)   → PDF
find_package(Qt6 QUIET OPTIONAL_COMPONENTS Svg Multimedia MultimediaWidgets Pdf PdfWidgets)

# --- libgit2 ----------------------------------------------------------------
# 1) vcpkg (Windows/Linux)  2) pkg-config (Linux)  3) búsqueda manual
set(BATCODE_GIT_TARGET "")

find_package(unofficial-libgit2 CONFIG QUIET)
if(TARGET unofficial::libgit2::libgit2)
    set(BATCODE_GIT_TARGET unofficial::libgit2::libgit2)
endif()

if(NOT BATCODE_GIT_TARGET)
    find_package(libgit2 CONFIG QUIET)
    if(TARGET libgit2::libgit2package)
        set(BATCODE_GIT_TARGET libgit2::libgit2package)
    elseif(TARGET libgit2::libgit2)
        set(BATCODE_GIT_TARGET libgit2::libgit2)
    endif()
endif()

if(NOT BATCODE_GIT_TARGET)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(LIBGIT2 QUIET IMPORTED_TARGET libgit2)
        if(LIBGIT2_FOUND)
            set(BATCODE_GIT_TARGET PkgConfig::LIBGIT2)
        endif()
    endif()
endif()

if(NOT BATCODE_GIT_TARGET)
    find_path(LIBGIT2_INCLUDE_DIR git2.h)
    find_library(LIBGIT2_LIBRARY NAMES git2 libgit2)
    if(LIBGIT2_INCLUDE_DIR AND LIBGIT2_LIBRARY)
        add_library(batcode_libgit2 UNKNOWN IMPORTED)
        set_target_properties(batcode_libgit2 PROPERTIES
            IMPORTED_LOCATION "${LIBGIT2_LIBRARY}"
            INTERFACE_INCLUDE_DIRECTORIES "${LIBGIT2_INCLUDE_DIR}")
        set(BATCODE_GIT_TARGET batcode_libgit2)
    endif()
endif()

if(NOT BATCODE_GIT_TARGET)
    message(FATAL_ERROR
        "No se encontró libgit2.\n"
        "  Linux:   sudo apt install libgit2-dev   (o el paquete de tu distribución)\n"
        "  Windows: vcpkg install libgit2  y configura con -DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake")
endif()
message(STATUS "libgit2: ${BATCODE_GIT_TARGET}")

# --- Ejecutable -------------------------------------------------------------
set(BATCODE_SOURCES
    src/main.cpp
    src/Theme.h                src/Theme.cpp
    src/LanguageDefinitions.h  src/LanguageDefinitions.cpp
    src/SyntaxHighlighter.h    src/SyntaxHighlighter.cpp
    src/DiffHighlighter.h      src/DiffHighlighter.cpp
    src/CodeEditor.h           src/CodeEditor.cpp
    src/CodeFolding.h          src/CodeFolding.cpp
    src/Minimap.h              src/Minimap.cpp
    src/WordIndex.h            src/WordIndex.cpp
    src/SingleInstance.h       src/SingleInstance.cpp
    src/ShellIntegration.h     src/ShellIntegration.cpp
    src/Profile.h              src/Profile.cpp
    src/FbxLoader.h            src/FbxLoader.cpp
    src/ImageDecoders.h        src/ImageDecoders.cpp
    src/FileViewer.h           src/FileViewer.cpp
    src/ImageViewer.h          src/ImageViewer.cpp
    src/ModelViewer.h          src/ModelViewer.cpp
    src/EditorTab.h            src/EditorTab.cpp
    src/FindBar.h              src/FindBar.cpp
    src/QuickOpenDialog.h      src/QuickOpenDialog.cpp
    src/GitRepository.h        src/GitRepository.cpp
    src/RebaseHelper.h         src/RebaseHelper.cpp
    src/CommitGraph.h          src/CommitGraph.cpp
    src/FileDiffWidget.h       src/FileDiffWidget.cpp
    src/RepositoryView.h       src/RepositoryView.cpp
    src/RepositoryHome.h       src/RepositoryHome.cpp
    src/GitWorkspace.h         src/GitWorkspace.cpp
    src/GitCommandPalette.h    src/GitCommandPalette.cpp
    src/FindInFiles.h          src/FindInFiles.cpp
    src/FindInFilesPanel.h     src/FindInFilesPanel.cpp
    src/I18n.h                 src/I18n.cpp               src/I18nTable.cpp
    src/PreferencesDialog.h    src/PreferencesDialog.cpp
    src/ModeSwitch.h           src/ModeSwitch.cpp
    src/ClaudeCli.h            src/ClaudeCli.cpp
    src/ClaudeSession.h        src/ClaudeSession.cpp
    src/BatCodeMcpServer.h     src/BatCodeMcpServer.cpp
    src/ChatPanel.h            src/ChatPanel.cpp
    src/MainWindow.h           src/MainWindow.cpp
)

# Icono: recurso Qt para la ventana y, en Windows, icono del propio .exe
list(APPEND BATCODE_SOURCES assets/batcode.qrc)
if(WIN32)
    list(APPEND BATCODE_SOURCES assets/batcode.rc)
endif()

add_executable(BatCode ${BATCODE_SOURCES})

set_target_properties(BatCode PROPERTIES
    WIN32_EXECUTABLE ON
    MACOSX_BUNDLE ON)

target_compile_definitions(BatCode PRIVATE
    BATCODE_VERSION="${PROJECT_VERSION}"
    QT_NO_KEYWORDS)

target_link_libraries(BatCode PRIVATE
    Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::OpenGL Qt6::OpenGLWidgets
    ${BATCODE_GIT_TARGET})

if(TARGET Qt6::Svg)
    target_link_libraries(BatCode PRIVATE Qt6::Svg)
    target_compile_definitions(BatCode PRIVATE BATCODE_HAS_SVG)
endif()

if(TARGET Qt6::Multimedia AND TARGET Qt6::MultimediaWidgets)
    target_sources(BatCode PRIVATE src/MediaViewer.h src/MediaViewer.cpp)
    target_link_libraries(BatCode PRIVATE Qt6::Multimedia Qt6::MultimediaWidgets)
    target_compile_definitions(BatCode PRIVATE BATCODE_HAS_MULTIMEDIA)
    message(STATUS "Visor de vídeo y audio: sí (Qt Multimedia)")
else()
    message(STATUS "Visor de vídeo y audio: no (falta Qt Multimedia)")
endif()

if(TARGET Qt6::Pdf AND TARGET Qt6::PdfWidgets AND Qt6Pdf_VERSION VERSION_GREATER_EQUAL 6.4)
    target_sources(BatCode PRIVATE src/PdfViewer.h src/PdfViewer.cpp)
    target_link_libraries(BatCode PRIVATE Qt6::Pdf Qt6::PdfWidgets)
    target_compile_definitions(BatCode PRIVATE BATCODE_HAS_PDF)
    message(STATUS "Visor de PDF: sí (Qt PDF)")
else()
    message(STATUS "Visor de PDF: no (falta Qt PDF 6.4 o posterior)")
endif()

if(MSVC)
    target_compile_options(BatCode PRIVATE /W4 /utf-8 /permissive-)
else()
    target_compile_options(BatCode PRIVATE -Wall -Wextra)
endif()

install(TARGETS BatCode
    RUNTIME DESTINATION bin
    BUNDLE DESTINATION .)

if(UNIX AND NOT APPLE)
    install(FILES assets/batcode.desktop DESTINATION share/applications)
    install(FILES assets/logo.png
        DESTINATION share/icons/hicolor/256x256/apps
        RENAME batcode.png)
endif()
