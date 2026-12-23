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
# Точек в снимке спектра (лог-шкала 20 Гц…20 кГц). 512 по умолчанию; выше —
# плотнее кривая RTA при том же объёме FFT (стоимость почти не растёт).
set(MIXG_SPECTRUM_BINS 512 CACHE STRING "RTA snapshot bins (spectrum resolution)")

find_package(PkgConfig REQUIRED)
# PipeWire-транспорт
pkg_check_modules(PIPEWIRE libpipewire-0.3)
# ALSA-транспорт (прямой, максимальная эффективность). Опционален:
# без libasound ALSA-транспорт не собирается, но остальное работает.
pkg_check_modules(ALSA alsa)
# sndfile/expat нужны только для LSP-моста (см. ниже).

# ---------- RT-safe ядро: без исключений и RTTI ----------
add_library(mixg_rt STATIC
    src/transport/AlsaTransport.cpp
    src/alsa/AlsaEngine.cpp
    src/dsp/EQ8.cpp
    src/dsp/LspDsp.cpp
    src/dsp/CabIr.cpp
    src/dsp/AmpSim.cpp
    src/dsp/SvtPreamp.cpp
    src/dsp/Gate.cpp
    src/dsp/Compressor.cpp
    src/dsp/RComp.cpp
    src/dsp/Delay.cpp
    src/dsp/DelayFx.cpp
    src/dsp/Reverb.cpp
    src/dsp/Generator.cpp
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
            ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${PIPEWIRE_INCLUDE_DIRS}
            ${ALSA_INCLUDE_DIRS}
            ${CMAKE_CURRENT_SOURCE_DIR}/extern/clap/include
)
target_link_libraries(mixg_rt PUBLIC ${CMAKE_DL_LIBS})
if(PIPEWIRE_FOUND)
    target_link_libraries(mixg_rt PUBLIC ${PIPEWIRE_LIBRARIES})
    target_compile_definitions(mixg_rt PUBLIC MIXG_HAVE_PIPEWIRE=1)
    target_sources(mixg_rt PRIVATE src/transport/PwTransport.cpp)
endif()
if(ALSA_FOUND)
    target_link_libraries(mixg_rt PUBLIC ${ALSA_LIBRARIES})
    target_compile_definitions(mixg_rt PUBLIC MIXG_HAVE_ALSA=1 MIXG_SPECTRUM_BINS=${MIXG_SPECTRUM_BINS})
    message(STATUS "MIX.G: ALSA-транспорт включён")
else()
    message(STATUS "MIX.G: ALSA не найден — только PipeWire")
endif()

# ---------- Опционально: LSP DSP (ускорение EQ8) ----------
if(MIXG_LSP_DSP)
    set(_lspu "${MIXG_LSP_DSP_ROOT}")
    # Версия lsp-dsp-units: ищем последнюю собранную (1.0.40+, иначе 1.0.39).
    file(GLOB _lspu_libs "${_lspu}/.build/target/lsp-dsp-units/liblsp-dsp-units-*.a")
    list(SORT _lspu_libs)
    list(REVERSE _lspu_libs)
    list(GET _lspu_libs 0 _lspu_lib)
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

    # ---------- Внешний модуль LSP-плагинов (mixg-lsp.so) ----------
    # Нативные ядра Gate/Compressor/Limiter на реальном lsp-dsp-units.
    # Загружается движком через ABI (include/mixg_plugin.h) наравне со
    # встроенными. Без -fno-rtti/-fno-exceptions: LSP может использовать
    # RTTI/исключения внутри своей библиотеки.
    add_library(mixg-lsp MODULE
        plugins/lsp/LspModule.cpp
        src/dsp/LspLimiter.cpp
        src/dsp/LspEq.cpp
        src/dsp/LspGraphicEq.cpp
        src/dsp/LspMbComp.cpp
        src/dsp/LspDeEsser.cpp
    )
    target_include_directories(mixg-lsp PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        "${_lspu}/modules/lsp-common-lib/include"
        "${_lspu}/modules/lsp-dsp-lib/include"
        "${_lspu}/include")
    target_compile_definitions(mixg-lsp PRIVATE MIXG_HAVE_LSP_DSP=1)
    target_compile_options(mixg-lsp PRIVATE -O3 -Wall -Wno-unused-parameter)
    # PIE/visibility: экспорт C-функций — default видимость (см. LspModule.cpp).
    set_target_properties(mixg-lsp PROPERTIES PREFIX "" OUTPUT_NAME "mixg-lsp")
    target_link_libraries(mixg-lsp PRIVATE "${_lspu_lib}" sndfile expat)

    # Копируем модуль в build/plugins/ (рядом с бинарём ищем его в рантайме).
    set(_plugin_out "${CMAKE_BINARY_DIR}/plugins")
    add_custom_command(TARGET mixg-lsp POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_plugin_out}"
        COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:mixg-lsp> "${_plugin_out}/"
        COMMENT "Копирую mixg-lsp.so в ${_plugin_out}")

    # ---------- Внешний модуль IR-конвольвера кабинетов (mixg-cab.so) ----------
    add_library(mixg-cab MODULE
        plugins/cab/CabModule.cpp
        src/dsp/CabIr.cpp
    )
    # (CabIr.cpp в mixg_rt — API перечисляет каталог импульсов; в модуле —
    # дескриптор ядра для движка через ABI.)
    target_include_directories(mixg-cab PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        "${_lspu}/modules/lsp-common-lib/include"
        "${_lspu}/modules/lsp-dsp-lib/include"
        "${_lspu}/include")
    target_compile_definitions(mixg-cab PRIVATE MIXG_HAVE_LSP_DSP=1)
    target_compile_options(mixg-cab PRIVATE -O3 -Wall -Wno-unused-parameter)
    set_target_properties(mixg-cab PROPERTIES PREFIX "" OUTPUT_NAME "mixg-cab")
    target_link_libraries(mixg-cab PRIVATE "${_lspu_lib}" sndfile expat)
    add_custom_command(TARGET mixg-cab POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_plugin_out}"
        COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:mixg-cab> "${_plugin_out}/"
        COMMENT "Копирую mixg-cab.so в ${_plugin_out}")
endif()

# ---------- Внешний модуль Dragonfly Reverb (mixg-dragonfly.so) ----------
# Нативное ядро Hall Reverb на встроенных исходниках freeverb (Teru
# Kamogashira, GPL-2+) из Dragonfly Reverb (GPL-3+, порт DSP.cpp).
# Sources склонированы в extern/dragonfly-reverb (см. tools/fetch_dragonfly.sh).
set(_df "${CMAKE_CURRENT_SOURCE_DIR}/extern/dragonfly-reverb")
if(EXISTS "${_df}/common/freeverb/earlyref.cpp")
    set(_dfv "${_df}/common/freeverb")
    add_library(mixg-dragonfly MODULE
        plugins/dragonfly/DragonflyModule.cpp
        src/dsp/DragonflyHall.cpp
        src/dsp/DragonflyRoom.cpp
        src/dsp/DragonflyEarly.cpp
        src/dsp/DragonflyPlate.cpp
        plugins/dragonfly/plate/DSP.cpp
        ${_dfv}/allpass.cpp
        ${_dfv}/biquad.cpp
        ${_dfv}/comb.cpp
        ${_dfv}/delay.cpp
        ${_dfv}/delayline.cpp
        ${_dfv}/earlyref.cpp
        ${_dfv}/efilter.cpp
        ${_dfv}/nrev.cpp
        ${_dfv}/nrevb.cpp
        ${_dfv}/progenitor.cpp
        ${_dfv}/progenitor2.cpp
        ${_dfv}/revbase.cpp
        ${_dfv}/slot.cpp
        ${_dfv}/strev.cpp
        ${_dfv}/utils.cpp
        ${_dfv}/zrev.cpp
        ${_dfv}/zrev2.cpp
    )
    target_include_directories(mixg-dragonfly PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/dragonfly/plate
        ${_df}/common)
    # freeverb использует C++ (искл./RTTI не запрещаем). LIBFV3_FLOAT — тип
    # float (как в Makefile Dragonfly). Устаревшие throw(std::bad_alloc)
    # в headers вычищены (см. tools/fetch_dragonfly.sh / патч), чтобы шло
    # на C++17.
    target_compile_definitions(mixg-dragonfly PRIVATE LIBFV3_FLOAT)
    target_compile_options(mixg-dragonfly PRIVATE -O3 -Wall -Wno-unused-parameter -fpermissive)
    set_target_properties(mixg-dragonfly PROPERTIES PREFIX "" OUTPUT_NAME "mixg-dragonfly")
    set(_plugin_out2 "${CMAKE_BINARY_DIR}/plugins")
    add_custom_command(TARGET mixg-dragonfly POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_plugin_out2}"
        COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:mixg-dragonfly> "${_plugin_out2}/"
        COMMENT "Копирую mixg-dragonfly.so в ${_plugin_out2}")
    message(STATUS "MIX.G: Dragonfly Reverb включён")

    # Тест ядра Hall: импульс → есть реверб-хвост, стабильно (не тишина/NaN).
    add_executable(mixg_dfhall_test tests/dragonfly_hall_test.cpp src/dsp/DragonflyHall.cpp
        src/dsp/DragonflyRoom.cpp src/dsp/DragonflyEarly.cpp src/dsp/DragonflyPlate.cpp
        plugins/dragonfly/plate/DSP.cpp
        ${_dfv}/allpass.cpp ${_dfv}/biquad.cpp ${_dfv}/comb.cpp ${_dfv}/delay.cpp
        ${_dfv}/delayline.cpp ${_dfv}/earlyref.cpp ${_dfv}/efilter.cpp ${_dfv}/nrev.cpp
        ${_dfv}/nrevb.cpp ${_dfv}/progenitor.cpp ${_dfv}/progenitor2.cpp ${_dfv}/revbase.cpp
        ${_dfv}/slot.cpp ${_dfv}/strev.cpp ${_dfv}/utils.cpp ${_dfv}/zrev.cpp ${_dfv}/zrev2.cpp)
    target_link_libraries(mixg_dfhall_test PRIVATE mixg_rt pthread)
    target_include_directories(mixg_dfhall_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/dragonfly/plate ${_df}/common)
    target_compile_definitions(mixg_dfhall_test PRIVATE LIBFV3_FLOAT)
    target_compile_options(mixg_dfhall_test PRIVATE -O2 -fpermissive)
    add_test(NAME mixg_dfhall_test COMMAND mixg_dfhall_test)
else()
    message(STATUS "MIX.G: Dragonfly Reverb пропущен (нет extern/dragonfly-reverb; sh tools/fetch_dragonfly.sh)")
endif()

# ---------- Внешний модуль Calf (mixg-calf.so) ----------
# Нативные ядра Chorus (multichorus) и Phaser (simple_phaser) на реальном
# DSP Calf Studio Gear (LGPL-2.1+). Только header-only DSP-классы, без GUI.
# Sources склонированы в extern/calf (см. tools/fetch_calf.sh).
set(_calf "${CMAKE_CURRENT_SOURCE_DIR}/extern/calf/src")
if(EXISTS "${_calf}/calf/multichorus.h")
    add_library(mixg-calf MODULE
        plugins/calf/CalfModule.cpp
        src/dsp/CalfChorus.cpp
        src/dsp/CalfPhaser.cpp)
    target_include_directories(mixg-calf PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/plugins/calf
        ${_calf})
    target_compile_definitions(mixg-calf PRIVATE MIXG_HAVE_CALF_DSP=1)
    # Calf — старый C++ (не exception-safe местами), -fpermissive как для Dragonfly.
    target_compile_options(mixg-calf PRIVATE -O3 -Wall -Wno-unused-parameter -fpermissive -Wno-error)
    set_target_properties(mixg-calf PROPERTIES PREFIX "" OUTPUT_NAME "mixg-calf")
    set(_plugin_out3 "${CMAKE_BINARY_DIR}/plugins")
    add_custom_command(TARGET mixg-calf POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_plugin_out3}"
        COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:mixg-calf> "${_plugin_out3}/"
        COMMENT "Копирую mixg-calf.so в ${_plugin_out3}")

    add_executable(mixg_calf_test tests/calf_chorus_phaser_test.cpp
        src/dsp/CalfChorus.cpp src/dsp/CalfPhaser.cpp)
    target_link_libraries(mixg_calf_test PRIVATE mixg_rt pthread)
    target_include_directories(mixg_calf_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/plugins/calf ${_calf})
    target_compile_definitions(mixg_calf_test PRIVATE MIXG_HAVE_CALF_DSP=1)
    target_compile_options(mixg_calf_test PRIVATE -O2 -fpermissive -Wno-error)
    add_test(NAME mixg_calf_test COMMAND mixg_calf_test)
    message(STATUS "MIX.G: Calf Chorus/Phaser включён")
else()
    message(STATUS "MIX.G: Calf пропущен (нет extern/calf; sh tools/fetch_calf.sh)")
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
    src/control/Player.cpp
    src/control/Recorder.cpp
    src/control/RtTune.cpp
    src/control/EntityOps.cpp
    src/net/Api.cpp
    src/net/ApiSession.cpp
    src/net/ApiClapState.cpp
    src/net/ApiPresets.cpp
    src/net/ApiShow.cpp
    src/net/ApiPlayer.cpp
    src/net/ApiRecorder.cpp
    src/net/ApiPlugins.cpp
    src/net/ApiEngine.cpp
    src/net/ApiMixer.cpp
    src/net/ApiFrames.cpp
)
target_include_directories(mixg PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/extern/cpp-httplib
    ${CMAKE_CURRENT_SOURCE_DIR}/extern/json
    ${CMAKE_CURRENT_SOURCE_DIR}/extern/clap/include
    ${PIPEWIRE_INCLUDE_DIRS}
    ${ALSA_INCLUDE_DIRS}
)
find_library(SNDFILE_LIB sndfile REQUIRED)
target_link_libraries(mixg PRIVATE mixg_rt pthread ${SNDFILE_LIB})
target_compile_options(mixg PRIVATE -Wall -Wextra -Wno-unused-parameter)
# Движок и внешние модули делят ABI KernelDesc (include/mixg_plugin.h).
# Собираем модуль вместе с движком, чтобы нельзя было получить движок
# со старым KernelDesc и модуль с новым (иначе n_plots/desc читаются мимо).
if(TARGET mixg-lsp)
    add_dependencies(mixg mixg-lsp)
endif()
if(TARGET mixg-dragonfly)
    add_dependencies(mixg mixg-dragonfly)
endif()
if(TARGET mixg-calf)
    add_dependencies(mixg mixg-calf)
endif()
# Явная зависимость ИСХОДНИКОВ движка от заголовка ABI: при его изменении
# (смена layout KernelDesc/ParamDesc → бамп ABI) гарантированно пересобираем
# движок, а не только модуль. Иначе возможен стихийный ABI-разсинхрон
# (симптом: плагин есть, но без аудио — параметры читаются по неверным
# смещениям).
set_property(SOURCE src/main.cpp src/control/Session.cpp src/control/SessionStore.cpp src/control/Player.cpp src/control/Recorder.cpp
                    src/control/EntityOps.cpp src/net/Api.cpp src/net/ApiSession.cpp src/net/ApiClapState.cpp src/net/ApiPresets.cpp src/net/ApiShow.cpp src/net/ApiPlayer.cpp src/net/ApiPlugins.cpp src/net/ApiEngine.cpp src/net/ApiMixer.cpp src/net/ApiFrames.cpp
             APPEND PROPERTY OBJECT_DEPENDS
             "${CMAKE_CURRENT_SOURCE_DIR}/include/mixg_plugin.h"
             "${CMAKE_CURRENT_SOURCE_DIR}/src/dsp/Kernel.h")

# ---------- Утилиты ----------
# siggen/alsa_probe зависели от ALSA-движка: на PipeWire-ветке не собираются.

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
mixg_add_test(mixg_rcomp_test tests/rcomp_test.cpp)
mixg_add_test(mixg_ampsim_test tests/ampsim_test.cpp)
mixg_add_test(mixg_fx_test    tests/fx_test.cpp)
mixg_add_test(mixg_sidechain_test tests/sidechain_test.cpp)
mixg_add_test(mixg_sidechain_routing_test tests/sidechain_routing_test.cpp)
mixg_add_test(mixg_dynband_test tests/dynband_test.cpp)
mixg_add_test(mixg_spectrum_test tests/spectrum_test.cpp)
mixg_add_test(mixg_stereo_path_test tests/stereo_path_test.cpp)
# Бенчмарк «2×моно vs 1×стерео» — не в ctest (долгий), собирается как утилита.
add_executable(mixg_mono_vs_stereo_bench tests/mono_vs_stereo_bench.cpp)
target_link_libraries(mixg_mono_vs_stereo_bench PRIVATE mixg_rt)
target_include_directories(mixg_mono_vs_stereo_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(mixg_mono_vs_stereo_bench PRIVATE -O2 -msse4.2)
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
    src/control/Player.cpp
    src/control/Recorder.cpp
    src/control/RtTune.cpp
    src/control/EntityOps.cpp
    src/net/Api.cpp
    src/net/ApiSession.cpp
    src/net/ApiClapState.cpp
    src/net/ApiPresets.cpp
    src/net/ApiShow.cpp
    src/net/ApiPlayer.cpp
    src/net/ApiRecorder.cpp
    src/net/ApiPlugins.cpp
    src/net/ApiEngine.cpp
    src/net/ApiMixer.cpp
    src/net/ApiFrames.cpp
)
target_link_libraries(mixg_session_test PRIVATE mixg_rt pthread ${SNDFILE_LIB})
target_include_directories(mixg_session_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/extern/cpp-httplib
    ${CMAKE_CURRENT_SOURCE_DIR}/extern/json
    ${CMAKE_CURRENT_SOURCE_DIR}/extern/clap/include
)
target_compile_options(mixg_session_test PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)
add_test(NAME mixg_session_test COMMAND mixg_session_test)

# Тест потокового плеера (потоковый декодер, бесшовная смена трека).
add_executable(mixg_player_stream_test
    tests/player_stream_test.cpp
    src/control/Player.cpp
)
target_link_libraries(mixg_player_stream_test PRIVATE pthread ${SNDFILE_LIB})
target_include_directories(mixg_player_stream_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(mixg_player_stream_test PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)
add_test(NAME mixg_player_stream_test COMMAND mixg_player_stream_test)

# Тест многоканального рекордера (WAV на диск, кольцо RT → писатель).
add_executable(mixg_recorder_test
    tests/recorder_test.cpp
    src/control/Recorder.cpp
)
target_link_libraries(mixg_recorder_test PRIVATE pthread ${SNDFILE_LIB})
target_include_directories(mixg_recorder_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(mixg_recorder_test PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)
add_test(NAME mixg_recorder_test COMMAND mixg_recorder_test)

add_executable(mixg_cfgmodel_test
    tests/cfgmodel_test.cpp
    src/control/Session.cpp
    src/control/SessionStore.cpp
    src/control/Player.cpp
    src/control/Recorder.cpp
    src/control/RtTune.cpp
    src/control/EntityOps.cpp
    src/net/Api.cpp
    src/net/ApiSession.cpp
    src/net/ApiClapState.cpp
    src/net/ApiPresets.cpp
    src/net/ApiShow.cpp
    src/net/ApiPlayer.cpp
    src/net/ApiRecorder.cpp
    src/net/ApiPlugins.cpp
    src/net/ApiEngine.cpp
    src/net/ApiMixer.cpp
    src/net/ApiFrames.cpp
)
target_link_libraries(mixg_cfgmodel_test PRIVATE mixg_rt pthread ${SNDFILE_LIB})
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
    src/control/Player.cpp
    src/control/Recorder.cpp
    src/control/RtTune.cpp
    src/control/EntityOps.cpp
    src/net/Api.cpp
    src/net/ApiSession.cpp
    src/net/ApiClapState.cpp
    src/net/ApiPresets.cpp
    src/net/ApiShow.cpp
    src/net/ApiPlayer.cpp
    src/net/ApiRecorder.cpp
    src/net/ApiPlugins.cpp
    src/net/ApiEngine.cpp
    src/net/ApiMixer.cpp
    src/net/ApiFrames.cpp
)
target_link_libraries(mixg_entityops_test PRIVATE mixg_rt pthread ${SNDFILE_LIB})
target_include_directories(mixg_entityops_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/extern/cpp-httplib
    ${CMAKE_CURRENT_SOURCE_DIR}/extern/json
    ${CMAKE_CURRENT_SOURCE_DIR}/extern/clap/include
)
target_compile_options(mixg_entityops_test PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)
add_test(NAME mixg_entityops_test COMMAND mixg_entityops_test)

# ---------- Тест LSP Parametric EQ (только когда LSP DSP собран) ----------
# Кернел LspEq.cpp не входит в mixg_rt (он в модуле mixg-lsp.so), поэтому
# компилируем его прямо в тест и линкуем статический lsp-dsp-units.
if(MIXG_LSP_DSP)
    add_executable(mixg_lsp_eq_test tests/lsp_eq_test.cpp src/dsp/LspEq.cpp)
    target_link_libraries(mixg_lsp_eq_test PRIVATE mixg_rt pthread)
    target_include_directories(mixg_lsp_eq_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        "${_lspu}/modules/lsp-common-lib/include"
        "${_lspu}/modules/lsp-dsp-lib/include"
        "${_lspu}/include")
    target_compile_definitions(mixg_lsp_eq_test PRIVATE MIXG_HAVE_LSP_DSP=1)
    target_compile_options(mixg_lsp_eq_test PRIVATE -O2)
    add_test(NAME mixg_lsp_eq_test COMMAND mixg_lsp_eq_test)

    # Graphic EQ x32: проходит ли сигнал через ядро (не тишина).
    add_executable(mixg_lsp_geq_test tests/lsp_geq_test.cpp src/dsp/LspGraphicEq.cpp)
    target_link_libraries(mixg_lsp_geq_test PRIVATE mixg_rt pthread)
    target_include_directories(mixg_lsp_geq_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        "${_lspu}/modules/lsp-common-lib/include"
        "${_lspu}/modules/lsp-dsp-lib/include"
        "${_lspu}/include")
    target_compile_definitions(mixg_lsp_geq_test PRIVATE MIXG_HAVE_LSP_DSP=1)
    target_compile_options(mixg_lsp_geq_test PRIVATE -O2)
    add_test(NAME mixg_lsp_geq_test COMMAND mixg_lsp_geq_test)

    # mono-путь не должен применять EQ дважд (регрессия нестабильности 20Гц).
    add_executable(mixg_lsp_geq_mono_test tests/lsp_geq_mono_test.cpp src/dsp/LspGraphicEq.cpp)
    target_link_libraries(mixg_lsp_geq_mono_test PRIVATE mixg_rt pthread)
    target_include_directories(mixg_lsp_geq_mono_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        "${_lspu}/modules/lsp-common-lib/include"
        "${_lspu}/modules/lsp-dsp-lib/include"
        "${_lspu}/include")
    target_compile_definitions(mixg_lsp_geq_mono_test PRIVATE MIXG_HAVE_LSP_DSP=1)
    target_compile_options(mixg_lsp_geq_mono_test PRIVATE -O2)
    add_test(NAME mixg_lsp_geq_mono_test COMMAND mixg_lsp_geq_mono_test)

    # mono-путь Gate/Comp/Limiter: gain не применяется дважды.
    add_executable(mixg_lsp_mono_test tests/lsp_mono_test.cpp
        src/dsp/LspLimiter.cpp)
    target_link_libraries(mixg_lsp_mono_test PRIVATE mixg_rt pthread)
    target_include_directories(mixg_lsp_mono_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        "${_lspu}/modules/lsp-common-lib/include"
        "${_lspu}/modules/lsp-dsp-lib/include"
        "${_lspu}/include")
    target_compile_definitions(mixg_lsp_mono_test PRIVATE MIXG_HAVE_LSP_DSP=1)
    target_compile_options(mixg_lsp_mono_test PRIVATE -O2)
    add_test(NAME mixg_lsp_mono_test COMMAND mixg_lsp_mono_test)

    # Multiband Compressor: сигнал проходит, полосы сжимают, без NaN.
    add_executable(mixg_lsp_mbcomp_test tests/lsp_mbcomp_test.cpp src/dsp/LspMbComp.cpp)
    target_link_libraries(mixg_lsp_mbcomp_test PRIVATE mixg_rt pthread)
    target_include_directories(mixg_lsp_mbcomp_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/include
        "${_lspu}/modules/lsp-common-lib/include" "${_lspu}/modules/lsp-dsp-lib/include" "${_lspu}/include")
    target_compile_definitions(mixg_lsp_mbcomp_test PRIVATE MIXG_HAVE_LSP_DSP=1)
    target_compile_options(mixg_lsp_mbcomp_test PRIVATE -O2)
    add_test(NAME mixg_lsp_mbcomp_test COMMAND mixg_lsp_mbcomp_test)

    # De-esser: ВЧ подавляется, НЧ проходит.
    add_executable(mixg_lsp_deesser_test tests/lsp_deesser_test.cpp src/dsp/LspDeEsser.cpp)
    target_link_libraries(mixg_lsp_deesser_test PRIVATE mixg_rt pthread)
    target_include_directories(mixg_lsp_deesser_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/include
        "${_lspu}/modules/lsp-common-lib/include" "${_lspu}/modules/lsp-dsp-lib/include" "${_lspu}/include")
    target_compile_definitions(mixg_lsp_deesser_test PRIVATE MIXG_HAVE_LSP_DSP=1)
    target_compile_options(mixg_lsp_deesser_test PRIVATE -O2)
    add_test(NAME mixg_lsp_deesser_test COMMAND mixg_lsp_deesser_test)

    # (LSP Gate и его регрессионный тест архивированы: archive/dsp/LspGate.*,
    #  archive/tests/lsp_gate_hang_test.cpp — заменён нативным gate.)
endif()

# UI-модули должны парситься. Ошибка в одном .js даёт пустой экран, который
# внешне неотличим от упавшего сервера — проверяем headless-браузером.
add_test(NAME mixg_ui_check
         COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/ui_check.sh)
set_tests_properties(mixg_ui_check PROPERTIES TIMEOUT 180)

# Smoke-тест HTTP API: поднимает движок на null-I/O на свободном порту и
# дёргает ключевые эндпоинты (status/plugins/state/slot add+params+param+meters,
# негативный 400, xruns=0). Ловит регрессии роутов.
add_test(NAME mixg_api_smoke
         COMMAND ${CMAKE_COMMAND} -E env MIXG_ENGINE=$<TARGET_FILE:mixg>
                 python3 ${CMAKE_CURRENT_SOURCE_DIR}/tests/api_smoke.py)
set_tests_properties(mixg_api_smoke PROPERTIES TIMEOUT 60)
