# Copyright (c) Prophesee S.A.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at http://www.apache.org/licenses/LICENSE-2.0
# Unless required by applicable law or agreed to in writing, software distributed under the License is distributed
# on an "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and limitations under the License.

set(app evk_cd_accum_2ms)

add_executable(${app} main.cpp)

target_link_libraries(${app}
    PRIVATE
        MetavisionSDK::base
        MetavisionSDK::stream
        Threads::Threads
)

find_package(OpenCV QUIET)
if (OpenCV_FOUND)
    target_compile_definitions(${app} PRIVATE HAVE_OPENCV)
    target_link_libraries(${app} PRIVATE ${OpenCV_LIBS})
endif()