# @@@LICENSE
#
#      Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
# http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
#
# LICENSE@@@

# mojomail-eas's unit tests: built from the service's own objects
# (mojomail-eas-core, everything but main()) and email-common's shared test
# mocks. See tests/README.md at the top of the repository for running them and
# for the hardening harness around them.

find_package(GTest REQUIRED)

# The mocks every service's tests share live with email-common.
set(COMMON_TEST_SHARED ${PROJECT_SOURCE_DIR}/../common/test-shared)

file(GLOB_RECURSE eas_test_sources CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp
    ${COMMON_TEST_SHARED}/*.cpp)

add_executable(mojomail-eas-tests ${eas_test_sources} $<TARGET_OBJECTS:mojomail-eas-core>)

target_include_directories(mojomail-eas-tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${PROJECT_SOURCE_DIR}
    ${COMMON_TEST_SHARED})

target_link_libraries(mojomail-eas-tests
    GTest::gtest
    ${GLIB2_LDFLAGS}
    ${DB8_LDFLAGS}
    ${ICU}
    ${EMAILCOMMON_LDFLAGS}
    ${PMLOG_LDFLAGS}
    ${CURL_LDFLAGS}
    ${LIBXML2_LDFLAGS}
    ${OPENSSL_LDFLAGS}
    ${Boost_LIBRARIES})

# FakeEasDatabaseTest compares the fake's revSets with the kind files.
target_compile_definitions(mojomail-eas-tests PRIVATE
    EAS_KINDS_DIR="${PROJECT_SOURCE_DIR}/files/db8/kinds")

# Mocks implement whole interfaces and ignore most arguments by design.
target_compile_options(mojomail-eas-tests PRIVATE -Wno-unused-parameter)

add_test(NAME mojomail-eas-tests COMMAND mojomail-eas-tests)
