cmake_minimum_required(VERSION 3.16)

# Hide Kconfig NOTEs about ESP-IDF's own Kconfig files (e.g. "'default 0' is not a
# valid bool value", hex literals without 0x). Errors are still reported.
# Set KCONFIG_REPORT_VERBOSITY=default or verbose in the environment to see them.
if(NOT DEFINED ENV{KCONFIG_REPORT_VERBOSITY})
    set(ENV{KCONFIG_REPORT_VERBOSITY} quiet)
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(meds_reminder)

# Build steps that parse Kconfig again (ldgen, the bootloader subproject) run outside
# this CMake process, so hand the setting to every custom command as well.
set_property(GLOBAL PROPERTY RULE_LAUNCH_CUSTOM
    "${CMAKE_COMMAND} -E env KCONFIG_REPORT_VERBOSITY=$ENV{KCONFIG_REPORT_VERBOSITY}")
