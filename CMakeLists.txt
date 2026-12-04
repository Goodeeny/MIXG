cmake_minimum_required(VERSION 3.22)
project(MIXG VERSION 0.2.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

option(MIXG_SANITIZE "Build tests with address+undefined sanitizers" OFF)
option(MIXG_LSP_DSP   "Use lsp-dsp-units for EQ8 (fast path, static link)" OFF)
# Путь к собранному lsp-dsp-units (см. tools/lsp/fetch_lsp.sh).
set(MIXG_LSP_DSP_ROOT "/tmp/lsp-dspu" CACHE PATH "lsp-dsp-units build tree")
option(MIXG_TSAN     "Build tests with thread sanitizer" OFF)

find_package(PkgConfig REQUIRED)
pkg_check_modules(ALSA REQUIRED alsa)

# ---------- RT-safe ядро: без исключений и RTTI ----------
add_library(mixg_rt STATIC
    src/alsa/AlsaEngine.cpp
    src/dsp/EQ8.cpp
    src/dsp/LspDsp.cpp
    src/dsp/Gate.cpp
    src/dsp/Compressor.cpp
    src/dsp/Delay.cpp
    src/plan/Plan.cpp
    src/plan/StripRun.cpp
    src/plan/BusRun.cpp
    src/plan/BusFxRun.cpp
    src/plan/AuxFxRun.cpp
    src/plan/KernelRegistry.cpp
    src/plan/PlanBuild.cpp
    src/plan/PlanPdc.cpp
    src/plan/PlanRouting.cpp
    src/clap/Scanner.cpp
    src/clap/PluginBridge.cpp
    src/clap/ClapKernel.cpp
    src/plan/PlanCompiler.cpp
    src/core/DeferredFree.cpp
    src/core/Spectrum.cpp
)
target_include_directories(mixg_rt
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/src
    PRIVATE ${ALSA_INCLUDE_DIRS}
            ${CMAKE_CURRENT_SOURCE_DIR}/extern/clap/include
)
target_link_libraries(mixg_rt PUBLIC ${ALSA_LIBRARIES} ${CMAKE_DL_LIBS})

# ---------- Опционально: LSP DSP (ускорение EQ8) ----------
if(MIXG_LSP_DSP)
    set(_lspu "${MIXG_LSP_DSP_ROOT}")
    set(_lspu_lib "${_lspu}/.build/target/lsp-dsp-units/liblsp-dsp-units-1.0.39.a")
    if(NOT EXISTS "${_lspu_lib}")
        message(FATAL_ERROR
            "MIXG_LSP_DSP=ON, но нет ${_lspu_lib}.\n"
            "Соберите: sh tools/lsp/fetch_lsp.sh")
    endif()
    target_compile_definitions(mixg_rt PUBLIC MIXG_HAVE_LSP_DSP=1)
    target_include_directories(mixg_rt PRIVATE
        "${_lspu}/modules/lsp-common-lib/include"
        "${_lspu}/modules/lsp-dsp-lib/include"
        "${_lspu}/include")
    # Статическая линковка ОБЯЗАТЕЛЬНА: в .so таблица указателей dsp-lib
    # локальна для библиотеки, и dsp::init() снаружи её не заполняет.
    target_link_libraries(mixg_rt PUBLIC
        "${_lspu_lib}" sndfile expat)
    message(STATUS "MIXG: LSP DSP включён (${_lspu_lib})")
endif()
target_compile_options(mixg_rt PRIVATE
    -fno-exceptions
    -fno-rtti
    -Wall -Wextra -Wno-unused-parameter
    -Werror=return-type
    $<$<CONFIG:Release>:-O3>
)

# ---------- Приложение: ctrl + HTTP ----------
add_executable(mixg
    src/main.cpp
    src/control/Session.cpp
    src/control/SessionStore.cpp
    src/control/EntityOps.cpp
    src/net/Api.cpp
)
target_include_directories(mixg PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/extern/cpp-httplib
    ${CMAKE_CURRENT_SOURCE_DIR}/extern/json
    ${CMAKE_CURRENT_SOURCE_DIR}/extern/clap/include
    ${ALSA_INCLUDE_DIRS}
)
target_link_libraries(mixg PRIVATE mixg_rt pthread)
target_compile_options(mixg PRIVATE -Wall -Wextra -Wno-unused-parameter)

# ---------- Утилиты ----------
# siggen — генератор многоканального тест-сигнала в ALSA (стенд без железа).
add_executable(siggen tools/siggen.cpp)
target_include_directories(siggen PRIVATE ${ALSA_INCLUDE_DIRS})
target_link_libraries(siggen PRIVATE ${ALSA_LIBRARIES})
target_compile_options(siggen PRIVATE -O2 -Wall -Wextra)

# ---------- Тесты ----------
enable_testing()

function(mixg_add_test name source)
    add_executable(${name} ${source})
    target_link_libraries(${name} PRIVATE mixg_rt)
    target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/extern/clap/include)
    target_compile_options(${name} PRIVATE -O2)
    if(MIXG_SANITIZE)
        target_compile_options(${name} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(${name} PRIVATE -fsanitize=address,undefined)
    endif()
    if(MIXG_TSAN)
        target_compile_options(${name} PRIVATE -fsanitize=thread)
        target_link_options(${name} PRIVATE -fsanitize=thread)
    endif()
    add_test(NAME ${name} COMMAND ${name})
endfunction()

mixg_add_test(mixg_bench      tests/bench.cpp)
mixg_add_test(mixg_prof       tests/prof.cpp)
mixg_add_test(mixg_eq8_test   tests/eq8_test.cpp)
mixg_add_test(mixg_gate_test  tests/gate_test.cpp)
mixg_add_test(mixg_comp_test  tests/comp_test.cpp)
mixg_add_test(mixg_sidechain_test tests/sidechain_test.cpp)
mixg_add_test(mixg_sidechain_routing_test tests/sidechain_routing_test.cpp)
mixg_add_test(mixg_dynband_test tests/dynband_test.cpp)
mixg_add_test(mixg_spectrum_test tests/spectrum_test.cpp)
mixg_add_test(mixg_spectrum_tap_test tests/spectrum_tap_test.cpp)
mixg_add_test(mixg_plan_test  tests/plan_test.cpp)
mixg_add_test(mixg_fastpath_test tests/fastpath_test.cpp)
mixg_add_test(mixg_pdc_test     tests/pdc_test.cpp)
mixg_add_test(mixg_routing_test tests/routing_test.cpp)
mixg_add_test(mixg_solo_test    tests/solo_test.cpp)
mixg_add_test(mixg_auxfx_test   tests/auxfx_test.cpp)
mixg_add_test(mixg_slotparams_test tests/slotparams_test.cpp)
mixg_add_test(mixg_slotmove_test   tests/slotmove_test.cpp)

# Тесты control-слоя: нужны Session/SessionStore, а не только RT-ядро.
add_executable(mixg_session_test
    tests/session_test.cpp
    src/control/Session.cpp
    src/control/SessionStore.cpp
    src/control/EntityOps.cpp
    src/net/Api.cpp
)
target_link_libraries(mixg_session_test PRIVATE mixg_rt pthread)
target_include_directories(mixg_session_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/extern/cpp-httplib
    ${CMAKE_CURRENT_SOURCE_DIR}/extern/json
    ${CMAKE_CURRENT_SOURCE_DIR}/extern/clap/include
)
target_compile_options(mixg_session_test PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)
add_test(NAME mixg_session_test COMMAND mixg_session_test)

add_executable(mixg_cfgmodel_test
    tests/cfgmodel_test.cpp
    src/control/Session.cpp
    src/control/SessionStore.cpp
    src/control/EntityOps.cpp
    src/net/Api.cpp
)
target_link_libraries(mixg_cfgmodel_test PRIVATE mixg_rt pthread)
target_include_directories(mixg_cfgmodel_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/extern/cpp-httplib
    ${CMAKE_CURRENT_SOURCE_DIR}/extern/json
    ${CMAKE_CURRENT_SOURCE_DIR}/extern/clap/include
)
target_compile_options(mixg_cfgmodel_test PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)
add_test(NAME mixg_cfgmodel_test COMMAND mixg_cfgmodel_test)
mixg_add_test(mixg_clap_test    tests/clap_test.cpp)

add_executable(mixg_entityops_test
    tests/entityops_test.cpp
    src/control/Session.cpp
    src/control/SessionStore.cpp
    src/control/EntityOps.cpp
    src/net/Api.cpp
)
target_link_libraries(mixg_entityops_test PRIVATE mixg_rt pthread)
target_include_directories(mixg_entityops_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/extern/cpp-httplib
    ${CMAKE_CURRENT_SOURCE_DIR}/extern/json
    ${CMAKE_CURRENT_SOURCE_DIR}/extern/clap/include
)
target_compile_options(mixg_entityops_test PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)
add_test(NAME mixg_entityops_test COMMAND mixg_entityops_test)

# UI-модули должны парситься. Ошибка в одном .js даёт пустой экран, который
# внешне неотличим от упавшего сервера — проверяем headless-браузером.
add_test(NAME mixg_ui_check
         COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/ui_check.sh)
set_tests_properties(mixg_ui_check PROPERTIES TIMEOUT 180)
