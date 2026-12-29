cmake_minimum_required(VERSION 3.24)
project(libglass-kde VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)
list(APPEND CMAKE_AUTOMOC_MACRO_NAMES
    KWIN_EFFECT_FACTORY
    KWIN_EFFECT_FACTORY_ENABLED
    KWIN_EFFECT_FACTORY_SUPPORTED
    KWIN_EFFECT_FACTORY_SUPPORTED_ENABLED
)

find_package(ECM 6.0.0 REQUIRED NO_MODULE)
set(CMAKE_MODULE_PATH ${ECM_MODULE_PATH})

include(KDEInstallDirs)
include(KDECMakeSettings)
include(KDECompilerSettings NO_POLICY_SCOPE)
include(FeatureSummary)

find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets DBus OpenGL)
find_package(KF6 REQUIRED COMPONENTS Config CoreAddons I18n WindowSystem ColorScheme)
find_package(KWin REQUIRED)
find_package(KDecoration3 REQUIRED)
find_package(epoxy REQUIRED)

# libglass C/C++ SHM header from parent repo
set(LIBGLASS_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../include")
if(NOT EXISTS "${LIBGLASS_INCLUDE_DIR}/libglass.h")
    message(FATAL_ERROR "libglass.h not found at ${LIBGLASS_INCLUDE_DIR}/libglass.h")
endif()

# ==============================================================================
# 1. KWin 6 Liquid Glass Compositor Effect (`kwin/effects/plugins/libglass.so`)
# ==============================================================================
add_library(kwin_effect_libglass MODULE
    effect/libglass_effect.cpp
)
set_target_properties(kwin_effect_libglass PROPERTIES
    OUTPUT_NAME "libglass"
    PREFIX ""
)
target_include_directories(kwin_effect_libglass PRIVATE
    "${LIBGLASS_INCLUDE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/effect"
)
target_link_libraries(kwin_effect_libglass PRIVATE
    KWin::kwin
    Qt6::Core
    Qt6::Gui
    Qt6::DBus
    KF6::ConfigCore
    KF6::CoreAddons
    KF6::WindowSystem
    epoxy::epoxy
    rt
)
install(TARGETS kwin_effect_libglass
    DESTINATION "${KDE_INSTALL_PLUGINDIR}/kwin/effects/plugins"
)

# ==============================================================================
# 2. KDecoration3 macOS Unified Liquid Glass Window Decoration
#    (`org.kde.kdecoration3/org.kde.libglass.so`)
# ==============================================================================
add_library(kdecoration3_libglass MODULE
    decoration/glass_decoration.cpp
    decoration/traffic_light_button.cpp
)
set_target_properties(kdecoration3_libglass PROPERTIES
    OUTPUT_NAME "org.kde.libglass"
    PREFIX ""
)
target_include_directories(kdecoration3_libglass PRIVATE
    "${LIBGLASS_INCLUDE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/decoration"
)
target_link_libraries(kdecoration3_libglass PRIVATE
    KDecoration3::KDecoration
    Qt6::Core
    Qt6::Gui
    KF6::ConfigCore
    KF6::CoreAddons
    KF6::I18n
    rt
)
install(TARGETS kdecoration3_libglass
    DESTINATION "${KDE_INSTALL_PLUGINDIR}/org.kde.kdecoration3"
)

# ==============================================================================
# 3. Plasma 6 Desktop Theme (`libglass-aurora`) & KWin Window Rules
# ==============================================================================
install(DIRECTORY plasma-theme/libglass-aurora
    DESTINATION "${KDE_INSTALL_DATADIR}/plasma/desktoptheme"
)
install(FILES config/libglass-kwinrulesrc
    DESTINATION "${KDE_INSTALL_DATADIR}/libglass-kde"
)
install(PROGRAMS libglass-kde-apply
    DESTINATION "${KDE_INSTALL_BINDIR}"
)

feature_summary(WHAT ALL FATAL_ON_MISSING_REQUIRED_PACKAGES)
