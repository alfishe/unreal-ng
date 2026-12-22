# DependencyCheck.cmake - Automatic dependency detection and installation
# This module checks for required dependencies and offers to install them

# ========================================
# vcpkg Integration (for MSVC builds)
# ========================================
function(setup_vcpkg)
    if(NOT WIN32 OR NOT MSVC)
        return()
    endif()
    
    # Check if vcpkg toolchain is already set
    if(DEFINED CMAKE_TOOLCHAIN_FILE AND CMAKE_TOOLCHAIN_FILE MATCHES "vcpkg")
        message(STATUS "[DependencyCheck] vcpkg toolchain already configured")
        return()
    endif()
    
    # Try to find vcpkg
    set(VCPKG_SEARCH_PATHS
        "$ENV{VCPKG_ROOT}"
        "C:/vcpkg"
        "C:/tools/vcpkg"
        "$ENV{USERPROFILE}/vcpkg"
    )
    
    foreach(VCPKG_PATH ${VCPKG_SEARCH_PATHS})
        if(EXISTS "${VCPKG_PATH}/scripts/buildsystems/vcpkg.cmake")
            set(VCPKG_ROOT "${VCPKG_PATH}" CACHE PATH "vcpkg root directory" FORCE)
            message(STATUS "[DependencyCheck] Found vcpkg at: ${VCPKG_ROOT}")
            
            return()
        endif()
    endforeach()
    
    message(WARNING "[DependencyCheck] vcpkg not found. For MSVC builds with WebAPI, install vcpkg from https://github.com/microsoft/vcpkg")
endfunction()

# ========================================
# CMake Version Check
# ========================================
function(check_cmake_version)
    if(CMAKE_VERSION VERSION_LESS "3.16")
        message(FATAL_ERROR 
            "[DependencyCheck] CMake 3.16+ required, found ${CMAKE_VERSION}\n"
            "Download from: https://cmake.org/download/"
        )
    endif()
endfunction()

# ========================================
# Python Detection with Auto-install Hints
# ========================================
function(check_python_dependency)
    if(WIN32 AND MINGW)
        # MinGW uses dynamic Python from MSYS2 (static not feasible)
        if(Python3_FOUND)
            message(STATUS "[DependencyCheck] MinGW: Found MSYS2 Python ${Python3_VERSION} at ${Python3_EXECUTABLE}")
        else()
            message(WARNING "[DependencyCheck] MinGW: MSYS2 Python NOT found!")
            message(STATUS "[DependencyCheck] Install: pacman -S mingw-w64-x86_64-python")
        endif()
    elseif(WIN32 AND MSVC)
        # MSVC uses system Python
        message(STATUS "[DependencyCheck] MSVC: Using system Python (dynamic)")
    else()
        # Unix builds static Python from source
        message(STATUS "[DependencyCheck] Python will be built from source (static)")
        message(STATUS "[DependencyCheck] Using autotools for Unix")
        message(STATUS "[DependencyCheck] Build requirements: C compiler, make, autotools")
    endif()
endfunction()

# ========================================
# Run All Checks
# ========================================
macro(run_dependency_checks)
    check_cmake_version()
    
    if(WIN32 AND MSVC)
        setup_vcpkg()
    endif()
    
    if(ENABLE_PYTHON_AUTOMATION)
        check_python_dependency()
    endif()
endmacro()
