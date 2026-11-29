cmake_minimum_required(VERSION 3.21)

project(Vela VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

include(CTest)

find_package(Qt6 6.8 REQUIRED COMPONENTS Core DBus Gui Network NetworkAuth Quick QuickControls2 Sql Widgets)
find_package(PkgConfig REQUIRED)
pkg_check_modules(SECRET REQUIRED IMPORTED_TARGET libsecret-1)
pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl>=7.85)
if(BUILD_TESTING)
    find_package(Qt6 6.8 REQUIRED COMPONENTS Test)
endif()

qt_standard_project_setup(REQUIRES 6.8)
qt_policy(SET QTP0001 NEW)
qt_policy(SET QTP0004 NEW)
include(GNUInstallDirs)

qt_add_executable(vela
    src/accountmanager.cpp
    src/accountmanager.h
    src/main.cpp
    src/app_paths.cpp
    src/app_paths.h
    src/credentialvault.cpp
    src/credentialvault.h
    src/gmailidentityverifier.cpp
    src/gmailidentityverifier.h
    src/gmailoauthsession.cpp
    src/gmailoauthsession.h
    src/mailstore.cpp
    src/mailstore.h
    src/mailmodel.cpp
    src/mailmodel.h
    src/daemonlink.cpp
    src/daemonlink.h
    src/trayicon.cpp
    src/trayicon.h
    src/trustedsenders.cpp
    src/trustedsenders.h
    src/rulebook.cpp
    src/rulebook.h
    src/composeformatter.cpp
    src/composeformatter.h
    src/unsubscriber.cpp
    src/unsubscriber.h
    src/synccontroller.h
)

# Headless background process: no Gui/Quick/QML.
qt_add_executable(veladaemon
    src/daemonmain.cpp
    src/daemonserver.cpp
    src/daemonserver.h
    src/app_paths.cpp
    src/app_paths.h
    src/credentialvault.cpp
    src/credentialvault.h
    src/mailstore.cpp
    src/mailstore.h
    src/imapconnection.cpp
    src/imapconnection.h
    src/imapidlewatcher.cpp
    src/imapidlewatcher.h
    src/htmlsandbox.cpp
    src/htmlsandbox.h
    src/htmlsanitizer.cpp
    src/htmlsanitizer.h
    src/mimeparser.cpp
    src/mimeparser.h
    src/mimebuilder.cpp
    src/mimebuilder.h
    src/smtpclient.cpp
    src/smtpclient.h
    src/notifier.cpp
    src/notifier.h
    src/syncclient.cpp
    src/syncclient.h
    src/rulebook.cpp
    src/rulebook.h
    src/syncmanager.cpp
    src/syncmanager.h
    src/synccontroller.h
)
target_link_libraries(veladaemon PRIVATE
    Qt6::Core
    Qt6::DBus
    Qt6::Network
    Qt6::Sql
    PkgConfig::SECRET
    PkgConfig::CURL
)
target_compile_definitions(veladaemon PRIVATE VELA_VERSION="${PROJECT_VERSION}")
target_compile_options(veladaemon PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall;-Wextra;-Wpedantic>
)

qt_add_executable(velarender
    src/renderermain.cpp
    src/htmlsanitizer.cpp
    src/htmlsanitizer.h
)
target_link_libraries(velarender PRIVATE Qt6::Core)
target_compile_options(velarender PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall;-Wextra;-Wpedantic>
)

qt_add_qml_module(vela
    URI Vela
    VERSION 1.0
    QML_FILES
        qml/Main.qml
)

target_link_libraries(vela PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::NetworkAuth
    Qt6::Quick
    Qt6::QuickControls2
    Qt6::Sql
    Qt6::Network
    PkgConfig::SECRET
)
target_compile_definitions(vela PRIVATE VELA_VERSION="${PROJECT_VERSION}")

target_compile_options(vela PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall;-Wextra;-Wpedantic>
)

if(BUILD_TESTING)
    qt_add_executable(tst_mailmodel
        src/accountmanager.cpp
        src/accountmanager.h
        tests/tst_mailmodel.cpp
        src/trustedsenders.cpp
        src/trustedsenders.h
        src/rulebook.cpp
        src/rulebook.h
        src/composeformatter.cpp
        src/composeformatter.h
        src/app_paths.cpp
        src/app_paths.h
        src/credentialvault.cpp
        src/credentialvault.h
        src/gmailidentityverifier.cpp
        src/gmailidentityverifier.h
        src/gmailoauthsession.cpp
        src/gmailoauthsession.h
        src/mailstore.cpp
        src/mailstore.h
        src/mailmodel.cpp
        src/mailmodel.h
        src/imapconnection.cpp
        src/imapconnection.h
        src/imapidlewatcher.cpp
        src/imapidlewatcher.h
        src/htmlsandbox.cpp
        src/htmlsandbox.h
        src/htmlsanitizer.cpp
        src/htmlsanitizer.h
        src/mimeparser.cpp
        src/mimeparser.h
        src/mimebuilder.cpp
        src/mimebuilder.h
        src/smtpclient.cpp
        src/smtpclient.h
        src/syncclient.cpp
        src/syncclient.h
        src/syncmanager.cpp
        src/syncmanager.h
    )
    target_include_directories(tst_mailmodel PRIVATE src)
    target_link_libraries(tst_mailmodel PRIVATE
        Qt6::Core
        Qt6::Quick
        Qt6::Gui
        Qt6::Network
        Qt6::NetworkAuth
        Qt6::Sql
        Qt6::Test
        PkgConfig::SECRET
        PkgConfig::CURL
    )
    add_test(NAME mailmodel COMMAND tst_mailmodel)
endif()

configure_file(assets/vela.desktop.in "${CMAKE_CURRENT_BINARY_DIR}/vela.desktop" @ONLY)

install(TARGETS vela veladaemon velarender RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/vela.desktop"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/applications")
install(FILES assets/vela.svg
    DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps")

configure_file(cmake/cmake_uninstall.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/cmake_uninstall.cmake" @ONLY)
add_custom_target(uninstall
    COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_BINARY_DIR}/cmake_uninstall.cmake")
