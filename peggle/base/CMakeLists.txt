# RePiGgle, base variant. Shared setup is in ../peggle.cmake; the recompiled
# code for this game version is in generated/default.

cmake_minimum_required(VERSION 3.25)
project(peggle LANGUAGES CXX)

set(PEGGLE_VARIANT base)
include(../peggle.cmake)
