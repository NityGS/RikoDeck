cmake_minimum_required(VERSION 3.20)

project(Nexoid VERSION 1.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)

find_package(Qt6 6.5 REQUIRED COMPONENTS Core Widgets Network)
find_package(KF6WidgetsAddons 6.0 REQUIRED)
find_package(KF6CoreAddons 6.0 REQUIRED)
find_package(KF6ColorScheme 6.0 REQUIRED)
find_package(KF6Notifications 6.0 REQUIRED)
find_package(KF6Config 6.0 REQUIRED)
find_path(ZSTD_INCLUDE_DIR NAMES zstd.h REQUIRED)
find_library(ZSTD_LIBRARY NAMES zstd REQUIRED)
find_package(Corrosion REQUIRED)
include(GNUInstallDirs)

corrosion_import_crate(
    MANIFEST_PATH "${CMAKE_CURRENT_SOURCE_DIR}/rust/Cargo.toml"
    CRATES "nexoid-ffi"
)
target_link_libraries(nexoid_ffi INTERFACE ${ZSTD_LIBRARY})

set(NEXOID_COMMON_COMPILE_FLAGS -Wall -Wextra -Wpedantic)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    list(APPEND NEXOID_COMMON_COMPILE_FLAGS
        $<$<CONFIG:Release,RelWithDebInfo>:-ffunction-sections -fdata-sections>
    )
    set(NEXOID_COMMON_LINK_FLAGS
        $<$<CONFIG:Release,RelWithDebInfo>:-Wl,--gc-sections -Wl,--as-needed>
    )
endif()

add_library(nexoid_core STATIC
    src/appinfo.h
    src/appimagemanager.cpp
    src/appimagemanager.h
    src/desktopappscanner.cpp
    src/desktopappscanner.h
    src/hostedappengine.cpp
    src/hostedappengine.h
    src/apppathresolver.cpp
    src/apppathresolver.h
    src/livestorageanalyzer.cpp
    src/livestorageanalyzer.h
    src/orphanscanner.cpp
    src/orphanscanner.h
    src/processmonitor.cpp
    src/processmonitor.h
    src/resetengine.cpp
    src/resetengine.h
    src/runitserviceengine.cpp
    src/runitserviceengine.h
    src/rustbridge.h
    src/uninstallengine.cpp
    src/uninstallengine.h
    src/kderefreshengine.cpp
    src/kderefreshengine.h
    src/maintenancedb.cpp
    src/maintenancedb.h
    src/maintenanceengine.cpp
    src/maintenanceengine.h
    src/selfupdateengine.cpp
    src/selfupdateengine.h
    src/singleinstance.cpp
    src/singleinstance.h
    src/translationengine.cpp
    src/translationengine.h
    src/uisound.cpp
    src/uisound.h
    src/xbpsinstallhistory.cpp
    src/xbpsinstallhistory.h
    src/xbpssecurityverifier.cpp
    src/xbpssecurityverifier.h
    src/xbpsrepoengine.cpp
    src/xbpsrepoengine.h
    assets/rules/rules.qrc
)

target_include_directories(nexoid_core PUBLIC src ${ZSTD_INCLUDE_DIR})
target_include_directories(nexoid_core PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/rust/include")
target_link_libraries(nexoid_core PRIVATE nexoid_ffi)
target_link_libraries(nexoid_core PUBLIC Qt6::Core Qt6::Network ${ZSTD_LIBRARY})
target_compile_definitions(nexoid_core PUBLIC
    NEXOID_VERSION="${PROJECT_VERSION}"
)
target_compile_definitions(nexoid_core PRIVATE
    NEXOID_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    NEXOID_INSTALL_PREFIX="${CMAKE_INSTALL_PREFIX}"
)
target_compile_options(nexoid_core PRIVATE ${NEXOID_COMMON_COMPILE_FLAGS})
target_precompile_headers(nexoid_core PRIVATE
    <QByteArray>
    <QCoreApplication>
    <QDateTime>
    <QDir>
    <QDirIterator>
    <QElapsedTimer>
    <QFile>
    <QFileInfo>
    <QHash>
    <QJsonArray>
    <QJsonDocument>
    <QJsonObject>
    <QProcess>
    <QRegularExpression>
    <QSaveFile>
    <QSet>
    <QStandardPaths>
    <QString>
    <QStringList>
    <QTextStream>
    <QUrl>
    <QVector>
    <algorithm>
    <utility>
)

find_program(QT6_LRELEASE NAMES lrelease6 lrelease PATHS /usr/lib/qt6/bin REQUIRED)
set(NEXOID_ES_TS "${CMAKE_CURRENT_SOURCE_DIR}/assets/i18n/nexoid_es_ES.ts")
set(NEXOID_ES_QM "${CMAKE_CURRENT_BINARY_DIR}/nexoid_es_ES.qm")
add_custom_command(
    OUTPUT "${NEXOID_ES_QM}"
    COMMAND "${QT6_LRELEASE}" -silent "${NEXOID_ES_TS}" -qm "${NEXOID_ES_QM}"
    DEPENDS "${NEXOID_ES_TS}"
    COMMENT "Compiling Spanish (Spain) translation"
    VERBATIM
)
add_custom_target(nexoid_i18n DEPENDS "${NEXOID_ES_QM}")

set(NEXOID_I18N_QRC "${CMAKE_CURRENT_BINARY_DIR}/i18n.qrc")
set(NEXOID_I18N_QRC_CONTENT
    "<RCC>\n  <qresource prefix=\"/i18n\">\n    <file alias=\"nexoid_es_ES.qm\">${NEXOID_ES_QM}</file>\n  </qresource>\n</RCC>\n")
if(EXISTS "${NEXOID_I18N_QRC}")
    file(READ "${NEXOID_I18N_QRC}" _existing_i18n_qrc)
else()
    set(_existing_i18n_qrc "")
endif()
if(NOT _existing_i18n_qrc STREQUAL "${NEXOID_I18N_QRC_CONTENT}")
    file(WRITE "${NEXOID_I18N_QRC}" "${NEXOID_I18N_QRC_CONTENT}")
endif()

add_executable(nexoid
    src/main.cpp
    src/uihelpers.cpp
    src/uihelpers.h
    src/mainwindow.cpp
    src/mainwindow_xbps.cpp
    src/mainwindow_dialogs.cpp
    src/mainwindow_appimages.cpp
    src/mainwindow.h
    src/maintenancepanel.cpp
    src/maintenancepanel.h
    src/runitservicespanel.cpp
    src/runitservicespanel.h
    src/xbpscatalogmodel.cpp
    src/xbpscatalogmodel.h
    assets/appicon-small/resources.qrc
    assets/fonts/resources.qrc
    assets/i18n/resources.qrc
    "${NEXOID_I18N_QRC}"
)
add_dependencies(nexoid nexoid_i18n)
set_source_files_properties(src/xbpscatalogmodel.cpp PROPERTIES SKIP_PRECOMPILE_HEADERS ON)

target_link_libraries(nexoid PRIVATE
    nexoid_core
    Qt6::Core
    Qt6::Widgets
    KF6::WidgetsAddons
    KF6::CoreAddons
    KF6::ColorScheme
    KF6::Notifications
    KF6::ConfigCore
)

target_compile_options(nexoid PRIVATE ${NEXOID_COMMON_COMPILE_FLAGS})
target_link_options(nexoid PRIVATE
    ${NEXOID_COMMON_LINK_FLAGS}
    $<$<CONFIG:Release>:-Wl,-s>
)
target_precompile_headers(nexoid PRIVATE
    <QAbstractItemView>
    <QAction>
    <QApplication>
    <QCheckBox>
    <QColor>
    <QComboBox>
    <QDialog>
    <QDir>
    <QFile>
    <QFileDialog>
    <QFileInfo>
    <QFontDatabase>
    <QFontMetrics>
    <QFrame>
    <QGroupBox>
    <QGuiApplication>
    <QHBoxLayout>
    <QHash>
    <QHeaderView>
    <QIcon>
    <QLabel>
    <QLineEdit>
    <QMenu>
    <QPainter>
    <QPushButton>
    <QScreen>
    <QScrollArea>
    <QScrollBar>
    <QSet>
    <QSignalBlocker>
    <QSplitter>
    <QStackedWidget>
    <QString>
    <QStringList>
    <QStyledItemDelegate>
    <QTabBar>
    <QTabWidget>
    <QTextCursor>
    <QTextEdit>
    <QTextStream>
    <QThread>
    <QTimer>
    <QToolButton>
    <QTreeWidget>
    <QVBoxLayout>
    <QVector>
    <QWidget>
    <KConfigGroup>
    <KMessageWidget>
    <algorithm>
    <utility>
)

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/assets/nexoid.desktop.in"
    "${CMAKE_CURRENT_BINARY_DIR}/nexoid.desktop"
    @ONLY
)

install(TARGETS nexoid RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/nexoid.desktop" DESTINATION "${CMAKE_INSTALL_DATADIR}/applications")
install(DIRECTORY assets/icons/hicolor DESTINATION "${CMAKE_INSTALL_DATADIR}/icons")
install(FILES assets/nexoid.notifyrc DESTINATION "${CMAKE_INSTALL_DATADIR}/knotifications6")

include(CTest)
if(BUILD_TESTING)
    find_package(Qt6 6.5 REQUIRED COMPONENTS Test)
    set(NEXOID_TEST_PCH_ANCHOR "")
    function(nexoid_add_test name source)
        add_executable(${name} ${source})
        target_link_libraries(${name} PRIVATE nexoid_core Qt6::Test)
        target_compile_options(${name} PRIVATE ${NEXOID_COMMON_COMPILE_FLAGS})
        target_link_options(${name} PRIVATE ${NEXOID_COMMON_LINK_FLAGS})
        if(NOT NEXOID_TEST_PCH_ANCHOR)
            target_precompile_headers(${name} PRIVATE
                <QtTest/QTest>
                <QtTest/QSignalSpy>
                <QDir>
                <QFile>
                <QString>
                <QStringList>
                <QTemporaryDir>
                <QVector>
            )
            set(NEXOID_TEST_PCH_ANCHOR ${name} PARENT_SCOPE)
        else()
            target_precompile_headers(${name} REUSE_FROM ${NEXOID_TEST_PCH_ANCHOR})
        endif()
        add_test(NAME ${name} COMMAND ${name})
    endfunction()

    nexoid_add_test(tst_desktopscanner tests/tst_desktopscanner.cpp)
    nexoid_add_test(tst_pathresolver tests/tst_pathresolver.cpp)
    nexoid_add_test(tst_resetengine tests/tst_resetengine.cpp)
    nexoid_add_test(tst_liveanalyzer tests/tst_liveanalyzer.cpp)
    nexoid_add_test(tst_orphanscanner tests/tst_orphanscanner.cpp)
    nexoid_add_test(tst_uninstallengine tests/tst_uninstallengine.cpp)
    nexoid_add_test(tst_xbpsrepoengine tests/tst_xbpsrepoengine.cpp)
    nexoid_add_test(tst_selfupdateengine tests/tst_selfupdateengine.cpp)
    nexoid_add_test(tst_uisound tests/tst_uisound.cpp)
    nexoid_add_test(tst_singleinstance tests/tst_singleinstance.cpp)
    nexoid_add_test(tst_xbpsinstallhistory tests/tst_xbpsinstallhistory.cpp)
    nexoid_add_test(tst_appimagemanager tests/tst_appimagemanager.cpp)
    nexoid_add_test(tst_maintenancedb tests/tst_maintenancedb.cpp)
    nexoid_add_test(tst_maintenanceengine tests/tst_maintenanceengine.cpp)
    nexoid_add_test(tst_runitserviceengine tests/tst_runitserviceengine.cpp)
    nexoid_add_test(tst_translationengine tests/tst_translationengine.cpp)
    nexoid_add_test(tst_hostedappengine tests/tst_hostedappengine.cpp)
endif()
