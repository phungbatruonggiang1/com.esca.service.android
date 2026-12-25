cmake_minimum_required(VERSION 3.16)
project(esca-android VERSION 0.1.0 LANGUAGES CXX)

# esca-androidd (SDD-81): the Android guest (Waydroid), vn.sparc.esca.Android1.

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
include(GNUInstallDirs)
find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(ESCACORE REQUIRED IMPORTED_TARGET esca-core)
add_compile_options(-Wall -Wextra)

add_library(android-logic STATIC src/lifecycle.cpp)
target_include_directories(android-logic PUBLIC src)
add_executable(esca-androidd src/main.cpp)
target_link_libraries(esca-androidd PRIVATE android-logic PkgConfig::ESCACORE Threads::Threads)
install(TARGETS esca-androidd RUNTIME DESTINATION ${CMAKE_INSTALL_SBINDIR})
install(DIRECTORY data/systemd/ DESTINATION ${CMAKE_INSTALL_LIBDIR}/systemd/system)
install(DIRECTORY data/dbus/ DESTINATION ${CMAKE_INSTALL_DATADIR}/dbus-1/system.d)
install(DIRECTORY data/defaults/ DESTINATION ${CMAKE_INSTALL_DATADIR}/esca)
install(DIRECTORY data/applications/ DESTINATION ${CMAKE_INSTALL_DATADIR}/esca/applications)
install(PROGRAMS data/libexec/esca-android-as-user data/libexec/esca-android-audio
        DESTINATION ${CMAKE_INSTALL_LIBEXECDIR}/esca)

option(ESCA_ANDROID_TESTS "Build the tests" ON)
if(ESCA_ANDROID_TESTS)
    add_executable(android-test test/android_test.cpp)
    target_link_libraries(android-test PRIVATE android-logic)
    target_include_directories(android-test PRIVATE test)
endif()
