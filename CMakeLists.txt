# =============================================================================
# MONTH 1 / WEEK 1 — Build system
# -----------------------------------------------------------------------------
# This file is NOT C++ code. It's input to a separate tool called CMake, which
# reads it and GENERATES the actual build files (Makefiles on Linux) for your
# platform. `make` then reads those generated files and runs the real compiler
# (g++) with the right flags, in the right order.
#
# Why not just call g++ directly? Because real projects have many .cpp files,
# header search paths, compiler flags, and (later) test binaries — manually
# typing one giant g++ command that lists every file gets unmanageable fast,
# and it would be a completely different command on Windows/macOS. CMake is
# the layer that manages "which files, which flags, what order" once, in a way
# that works the same everywhere.
# =============================================================================

# Minimum CMake version this file requires, and the project's name + language.
cmake_minimum_required(VERSION 3.16)
project(pulse CXX)

# Month 1 / Week 1 note: this is the C++ standard version — C++17, matching
# the "TECHNICAL CONSTRAINTS" section of the project spec (C++17 or newer).
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)   # fail loudly if the compiler can't do C++17, instead of silently using an older standard

# Generates compile_commands.json — a file some editors/tools (clangd, VS Code
# IntelliSense) read to understand your project's include paths and flags for
# things like autocomplete and jump-to-definition. Not required to build.
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# -Wall -Wextra turns on extra compiler warnings beyond the bare minimum —
# e.g. an unused variable, a comparison that's always true. These are not
# errors, but on a learning project you want the compiler to point out every
# suspicious thing it notices, not stay silent.
add_compile_options(-Wall -Wextra)

# The actual thing being built: an executable named "pulse", made by compiling
# these .cpp files together and linking them into one binary. Each .cpp
# is compiled to an object file independently (see Part 1 of the Week 1 doc —
# "Compilation and linking"), then the linker combines them here.
#
# MONTH 1 / WEEK 2: http_response.cpp, http_parser.cpp, and router.cpp are
# new this week. http_request.hpp has no matching .cpp (it's header-only —
# see the comment at the top of that file for why) so it doesn't need
# listing here; headers never do, only the .cpp files that need compiling.
add_executable(pulse
    src/main.cpp
    src/socket.cpp
    src/tcp_server.cpp
    src/http_response.cpp
    src/http_parser.cpp
    src/router.cpp
    src/logger.cpp        # MONTH 2 / WEEK 3: thread-safe log_line()/log_error()
    src/server_stats.cpp  # MONTH 2 / WEEK 3: the shared counters (3 build modes, below)
    src/event_loop_server.cpp # MONTH 3 / WEEK 2: one thread, non-blocking sockets, a Connection per client (`./pulse 8080 loop`)
)

# Tells the compiler to also look in include/ when a .cpp file writes
# #include "socket.hpp" — otherwise it would only look in the same folder
# as the .cpp file doing the including.
target_include_directories(pulse PRIVATE include)

# MONTH 2 / WEEK 2 — link the threads library.
# std::thread is built on the POSIX threads library ("pthreads") — compiling
# by hand that's the -pthread flag (Month 2 / Week 1 doc, Part 7). In CMake:
#   find_package(Threads REQUIRED)  -> find this platform's threads library
#                                      (REQUIRED = stop with an error if missing)
#   Threads::Threads                -> the name CMake gives that library
#   PRIVATE                         -> pulse uses it internally (same keyword
#                                      as target_include_directories above)
# See Part 8 of the Month 2 / Week 2 doc.
find_package(Threads REQUIRED)
target_link_libraries(pulse PRIVATE Threads::Threads)

# MONTH 2 / WEEK 3 — which ServerStats implementation to build.
# The spec's Week 3 path is: unsafe counter -> mutex -> atomic, compared.
# Instead of editing code to switch, pick one when configuring:
#
#   cmake -S . -B build-unsafe -DPULSE_STATS_MODE=unsafe
#   cmake -S . -B build-mutex  -DPULSE_STATS_MODE=mutex
#   cmake -S . -B build-atomic -DPULSE_STATS_MODE=atomic
#
# and you get three separate Pulse binaries side by side. Plain `cmake ..`
# in build/ gets the default, mutex.
#
#   set(... CACHE STRING "...")  -> a user-settable option with a default.
#                                   "CACHE" = CMake remembers it in that build
#                                   folder, so you only pass -D once.
#   target_compile_definitions   -> passes -DPULSE_STATS_MUTEX (etc.) to the
#                                   compiler, which is exactly what the #if
#                                   blocks in server_stats.hpp/.cpp test for.
set(PULSE_STATS_MODE "mutex" CACHE STRING "ServerStats implementation: unsafe | mutex | atomic")
if(PULSE_STATS_MODE STREQUAL "unsafe")
    target_compile_definitions(pulse PRIVATE PULSE_STATS_UNSAFE)
elseif(PULSE_STATS_MODE STREQUAL "mutex")
    target_compile_definitions(pulse PRIVATE PULSE_STATS_MUTEX)
elseif(PULSE_STATS_MODE STREQUAL "atomic")
    target_compile_definitions(pulse PRIVATE PULSE_STATS_ATOMIC)
else()
    message(FATAL_ERROR "PULSE_STATS_MODE must be unsafe, mutex or atomic (got '${PULSE_STATS_MODE}')")
endif()
message(STATUS "Pulse stats mode: ${PULSE_STATS_MODE}")
