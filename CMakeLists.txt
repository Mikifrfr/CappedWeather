cmake_minimum_required(VERSION 3.22)

project(CappedWeather VERSION 1.0.0 LANGUAGES C CXX)

# CMake 4 warns while resolving Windows runtime dependencies unless this policy
# is set; NEW normalizes paths before matching, which is what the install-time
# DLL harvest wants.
if(POLICY CMP0207)
    cmake_policy(SET CMP0207 NEW)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    add_compile_options(/FS)
endif()

option(CAPPEDWEATHER_BUILD_APP "Build the Qt6 desktop application when Qt6 is available" ON)

# Bundling the Qt runtime (windeployqt/macdeployqt via Qt's deploy script)
# makes portable packages. Turn off when the deploy tooling is unavailable
# (e.g. Linux CI without linuxdeploy) to still get a plain TGZ.
option(CAPPEDWEATHER_DEPLOY_QT "Bundle the Qt runtime into the install/package step" ON)

# Production builds require netCDF-C so the GLM reader cannot silently stub out.
# Dev / CI can override with -DCAPPEDWEATHER_REQUIRE_NETCDF=OFF or by setting
# the CAPPEDWEATHER_REQUIRE_NETCDF environment variable.
if(DEFINED ENV{CAPPEDWEATHER_REQUIRE_NETCDF} AND NOT DEFINED CAPPEDWEATHER_REQUIRE_NETCDF)
    set(_cw_require_netcdf_default "$ENV{CAPPEDWEATHER_REQUIRE_NETCDF}")
else()
    set(_cw_require_netcdf_default "ON")
endif()
option(CAPPEDWEATHER_REQUIRE_NETCDF
    "Fail configuration instead of building the stubbed GLM reader when netCDF-C is unavailable"
    ${_cw_require_netcdf_default})

# Same fail-fast philosophy for European ODIM volumes: production builds
# need HDF5-C, dev/CI opt out with -DCAPPEDWEATHER_REQUIRE_HDF5=OFF.
if(DEFINED ENV{CAPPEDWEATHER_REQUIRE_HDF5} AND NOT DEFINED CAPPEDWEATHER_REQUIRE_HDF5)
    set(_cw_require_hdf5_default "$ENV{CAPPEDWEATHER_REQUIRE_HDF5}")
else()
    set(_cw_require_hdf5_default "ON")
endif()
option(CAPPEDWEATHER_REQUIRE_HDF5
    "Fail configuration instead of building the stubbed ODIM reader when HDF5 is unavailable"
    ${_cw_require_hdf5_default})

# Qt Shader Tools (qsb) bakes the GLSL volume shaders in src/app/shaders into
# the .qsb QRhi feeds to D3D11 (HLSL), Vulkan (SPIR-V), OpenGL (GLSL 150) and
# Metal (MSL). Without the module the 3D volume keeps its embedded HLSL string
# and create() refuses every backend except D3D11. Release builds should set
# this ON so a tag build fails loudly instead of shipping a package whose GPU
# 3D cannot start; dev kits without the module stay OFF and get one status
# line at configure time.
# docs/gpu-volume-rendering.md records the decision (card t_9691d611).
if(DEFINED ENV{CAPPEDWEATHER_REQUIRE_SHADER_TOOLS} AND NOT DEFINED CAPPEDWEATHER_REQUIRE_SHADER_TOOLS)
    set(_cw_require_shader_tools_default "$ENV{CAPPEDWEATHER_REQUIRE_SHADER_TOOLS}")
else()
    set(_cw_require_shader_tools_default "OFF")
endif()
option(CAPPEDWEATHER_REQUIRE_SHADER_TOOLS
    "Fail configuration instead of building the HLSL/D3D11-only volume shader when Qt Shader Tools (qsb) is unavailable"
    ${_cw_require_shader_tools_default})

include(CTest)

add_library(cappedweather_core STATIC
    src/core/circulation_detector.cpp
    src/core/bright_band.cpp
    src/core/bunkers.cpp
    src/core/hail_swath.cpp
    src/core/hrrr_frame.cpp
    src/core/lambert.cpp
    src/core/goes_frame.cpp
    src/core/fixedgrid.cpp
    src/core/mosaic_frame.cpp
    src/core/sounding.cpp
    src/core/srh.cpp
    src/core/tbss_detector.cpp
    src/core/zdr_column.cpp
    src/core/hail_detector.cpp
    src/core/debris_detector.cpp
    src/core/shear_grid.cpp
    src/core/derived_products.cpp
    src/core/level2_primitives.cpp
    src/core/level2_decoder.cpp
    src/core/odim_reader.cpp
    src/core/product.cpp
    src/core/radar_geometry.cpp
    src/core/radar_catalog.cpp
    src/core/opera_catalog.cpp
    src/core/scan_diagnostics.cpp
    src/core/vad.cpp
    src/core/velocity_processing.cpp
    src/core/lightning_jump.cpp
    src/core/flash_rate_grid.cpp
    src/core/glm_l2_reader.cpp
    src/core/radar_lightning_fusion.cpp
    src/core/storm_tracker.cpp
    src/core/volume_brick.cpp
    src/core/volume_spill.cpp
)

target_include_directories(cappedweather_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

if(MSVC)
    target_compile_options(cappedweather_core PRIVATE /W4 /permissive-)
else()
    target_compile_options(cappedweather_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Optional netCDF-C for the GLM L2 LCFA reader (vcpkg: netcdf-c).
# Without it the reader stubs out; S3 key helpers and the LJA core still build.
find_package(netCDF QUIET)
set(CAPPEDWEATHER_NETCDF_TARGET "")
if(TARGET netCDF::netcdf)
    set(CAPPEDWEATHER_NETCDF_TARGET netCDF::netcdf)
elseif(TARGET netcdf)
    set(CAPPEDWEATHER_NETCDF_TARGET netcdf)
endif()
if(CAPPEDWEATHER_NETCDF_TARGET)
    target_link_libraries(cappedweather_core PUBLIC ${CAPPEDWEATHER_NETCDF_TARGET})
    target_compile_definitions(cappedweather_core PRIVATE CAPPEDWEATHER_HAS_NETCDF=1)
    message(STATUS "netCDF found: GLM L2 reader enabled")
elseif(CAPPEDWEATHER_REQUIRE_NETCDF)
    message(FATAL_ERROR
        "netCDF-C is required for this build, but CMake could not find it. "
        "Set netCDF_DIR to the directory containing netCDFConfig.cmake.")
else()
    message(STATUS "netCDF not found: GLM L2 reader stubbed (key helpers still available)")
endif()

# HDF5-C for the OPERA ODIM_H5 polar volume reader (vcpkg: hdf5).
# Without it the reader stubs out; the S3 key helpers below are plain
# string code and always build.
find_package(HDF5 QUIET COMPONENTS C)
set(CAPPEDWEATHER_HDF5_TARGET "")
if(TARGET hdf5::hdf5-shared)
    set(CAPPEDWEATHER_HDF5_TARGET hdf5::hdf5-shared)
elseif(TARGET hdf5::hdf5-static)
    set(CAPPEDWEATHER_HDF5_TARGET hdf5::hdf5-static)
elseif(HDF5_FOUND)
    set(CAPPEDWEATHER_HDF5_TARGET ${HDF5_C_LIBRARIES})
endif()
if(CAPPEDWEATHER_HDF5_TARGET)
    target_link_libraries(cappedweather_core PUBLIC ${CAPPEDWEATHER_HDF5_TARGET})
    # Module-mode FindHDF5 (Debian/Ubuntu system packages) yields a bare
    # library list with headers under /usr/include/hdf5/serial: add its
    # include dirs explicitly. Config-mode imported targets (vcpkg) carry
    # their own usage requirements, so this is a no-op there.
    if(HDF5_INCLUDE_DIRS)
        target_include_directories(cappedweather_core PUBLIC ${HDF5_INCLUDE_DIRS})
    endif()
    target_compile_definitions(cappedweather_core PRIVATE CAPPEDWEATHER_HAS_HDF5=1)
    message(STATUS "HDF5 found: ODIM reader enabled")
elseif(CAPPEDWEATHER_REQUIRE_HDF5)
    message(FATAL_ERROR
        "HDF5 is required for this build, but CMake could not find it. "
        "Install it (vcpkg: hdf5) or configure with -DCAPPEDWEATHER_REQUIRE_HDF5=OFF.")
else()
    message(STATUS "HDF5 not found: ODIM reader stubbed")
endif()

if(BUILD_TESTING)
    add_executable(cappedweather_core_tests
        tests/core_tests.cpp
        tests/core_tests_harness.hpp
        tests/core_tests_helpers.cpp
        tests/core_tests_products.cpp
        tests/core_tests_detectors.cpp
        tests/core_tests_io.cpp
        tests/core_tests_environment.cpp
        tests/core_tests_volume_lightning.cpp
    )
    target_link_libraries(cappedweather_core_tests PRIVATE cappedweather_core)
    if(CAPPEDWEATHER_NETCDF_TARGET)
        target_compile_definitions(cappedweather_core_tests PRIVATE
            CAPPEDWEATHER_EXPECT_NETCDF=1)
    endif()
    add_test(NAME cappedweather_core_tests COMMAND cappedweather_core_tests)

    # AUDIT_REPORT.md regression lanes. One translation unit per verification
    # lane keeps parallel workers off a shared test file; the runner executes
    # every lane so a failure in one lane does not hide the others.
    add_executable(cappedweather_audit_tests
        tests/audit_tests_main.cpp
        tests/audit_decoder_tests.cpp
        tests/audit_volume_tests.cpp
        tests/audit_meteorology_tests.cpp
    )
    target_include_directories(cappedweather_audit_tests
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(cappedweather_audit_tests PRIVATE cappedweather_core)
    if(CAPPEDWEATHER_NETCDF_TARGET)
        target_compile_definitions(cappedweather_audit_tests PRIVATE
            CAPPEDWEATHER_EXPECT_NETCDF=1)
    endif()
    if(CAPPEDWEATHER_HDF5_TARGET)
        target_compile_definitions(cappedweather_audit_tests PRIVATE
            CAPPEDWEATHER_EXPECT_HDF5=1)
    endif()
    add_test(NAME cappedweather_audit_tests COMMAND cappedweather_audit_tests)
endif()

add_executable(glm_replay tools/glm_replay.cpp)
target_link_libraries(glm_replay PRIVATE cappedweather_core)

if(CAPPEDWEATHER_BUILD_APP)
    find_package(Qt6 6.4 COMPONENTS Core Gui Widgets Network Xml QUIET)
    set(CAPPEDWEATHER_QT_FOUND ${Qt6_FOUND})

    find_package(Qt6 6.4 COMPONENTS Multimedia QUIET)
    set(CAPPEDWEATHER_QT_MULTIMEDIA ${Qt6_MULTIMEDIA_FOUND})

    find_package(BZip2 QUIET)

    # zlib for Meteoalarm vector-tile (gzip MVT) decoding; optional like the
    # other codecs — without it European warnings keep working as
    # alerts without map polygons.
    find_package(ZLIB QUIET)
    set(CAPPEDWEATHER_HAS_ZLIB ${ZLIB_FOUND})

    # Shader Tools is a separate Qt component (aqt module: qtshadertools), not
    # part of the base install. Optional here; CAPPEDWEATHER_REQUIRE_SHADER_TOOLS
    # turns its absence into a configure error for release builds.
    find_package(Qt6 6.4 COMPONENTS ShaderTools QUIET)
    set(CAPPEDWEATHER_QT_SHADER_TOOLS ${Qt6ShaderTools_FOUND})

    if(APPLE AND TARGET WrapOpenGL::WrapOpenGL)
        # Older Qt builds (including CI's 6.8.3) add AGL even when the SDK
        # doesn't have it. Qt removed that unused dependency in cdb33c3d562.
        # Keep OpenGL and leave already-fixed Qt packages unchanged.
        get_target_property(_qt_opengl_links WrapOpenGL::WrapOpenGL INTERFACE_LINK_LIBRARIES)
        if(_qt_opengl_links)
            list(FILTER _qt_opengl_links EXCLUDE REGEX "^(-framework +AGL|(.*/)?AGL[.]framework(/.*)?)$")
            set_property(TARGET WrapOpenGL::WrapOpenGL PROPERTY INTERFACE_LINK_LIBRARIES "${_qt_opengl_links}")
        endif()
        unset(_qt_opengl_links)
    endif()

    if(CAPPEDWEATHER_QT_FOUND AND BZip2_FOUND)
        qt_standard_project_setup()
        get_filename_component(CAPPEDWEATHER_QT_ROOT "${Qt6_DIR}/../../.." ABSOLUTE)

        set(CAPPEDWEATHER_UI_SOURCES
            src/app/archive_level2.cpp
            src/app/archive_level2.hpp
            src/app/archive_source.cpp
            src/app/archive_source.hpp
            src/app/alert_center.cpp
            src/app/alert_center.hpp
            src/app/cross_section_widget.cpp
            src/app/cross_section_widget.hpp
            src/app/gif_writer.cpp
            src/app/gif_writer.hpp
            src/app/http_client.cpp
            src/app/http_client.hpp
            src/app/glm_source.cpp
            src/app/glm_source.hpp
            src/app/main_window.cpp
            src/app/main_window.hpp
            src/app/main_window_internal.hpp
            src/app/main_window_dialogs.cpp
            src/app/main_window_export.cpp
            src/app/main_window_network.cpp
            src/app/main_window_panels.cpp
            src/app/main_window_playback.cpp
            src/app/nexrad_source.cpp
            src/app/nexrad_source.hpp
            src/app/opera_source.cpp
            src/app/opera_source.hpp
            src/app/placefile.cpp
            src/app/placefile.hpp
            src/app/placefile_source.cpp
            src/app/placefile_source.hpp
            src/app/radar_map_canvas.cpp
            src/app/radar_map_canvas.hpp
            src/app/radar_map_canvas_internal.cpp
            src/app/radar_map_canvas_internal.hpp
            src/app/radar_map_canvas_overlays.cpp
            src/app/radar_map_canvas_rasters.cpp
            src/app/radar_map_canvas_volume.cpp
            src/app/volume_camera.hpp
            src/app/volume_canvas.cpp
            src/app/volume_canvas.hpp
            src/app/s3_listing.cpp
            src/app/s3_listing.hpp
            src/app/session_store.cpp
            src/app/session_store.hpp
            src/app/theme.cpp
            src/app/theme.hpp
            src/app/command_palette.cpp
            src/app/command_palette.hpp
            src/app/timeline_strip.cpp
            src/app/timeline_strip.hpp
            src/app/radar_list_model.cpp
            src/app/radar_list_model.hpp
            src/app/shortcut_help_dialog.cpp
            src/app/shortcut_help_dialog.hpp
            src/app/spc_convective.cpp
            src/app/spc_convective.hpp
            src/app/nhc_cyclone.cpp
            src/app/nhc_cyclone.hpp
            src/app/wpc_ero.cpp
            src/app/wpc_ero.hpp
            src/app/hms_smoke.cpp
            src/app/hms_smoke.hpp
            src/app/sounding_source.cpp
            src/app/sounding_source.hpp
            src/app/hodograph_widget.cpp
            src/app/hodograph_widget.hpp
            src/app/dat_paths.cpp
            src/app/dat_paths.hpp
            src/app/hrrr_source.cpp
            src/app/hrrr_source.hpp
            src/app/goes_source.cpp
            src/app/goes_source.hpp
            src/app/goes_geo_cache.cpp
            src/app/goes_geo_cache.hpp
            src/app/mosaic_source.cpp
            src/app/mosaic_source.hpp
            src/app/palette_import.cpp
            src/app/palette_import.hpp
            src/app/update_check.cpp
            src/app/update_check.hpp
            src/app/offline_pack.cpp
            src/app/offline_pack.hpp
            src/app/case_pack.cpp
            src/app/case_pack.hpp
            src/app/metar_source.cpp
            src/app/metar_source.hpp
            src/app/weather_overlay_source.cpp
            src/app/weather_overlay_source.hpp
        )

        # Qt-Core+Gui-only policy library for hermetically tested UI helpers.
        #
        # Modules extracted from src/app/main_window.cpp land here, each with
        # its own check in tests/ui_logic_tests.cpp. Two hard properties:
        #   * it links Qt6::Core + Qt6::Gui and nothing else -- never Widgets
        #     and never cappedweather_ui, or every module would need a QWidget
        #     to be tested and this target would become a second UI suite;
        #   * it has no dependency on main_window.cpp or any UI source, so it
        #     keeps building while the spine is mid-edit by another card.
        add_library(cappedweather_ui_logic STATIC
            src/app/scan_age.cpp
            src/app/scan_age.hpp
            src/app/ui_logic/anchor.cpp
            src/app/ui_logic/anchor.hpp
        )
        target_include_directories(cappedweather_ui_logic
            PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/src
        )
        target_link_libraries(cappedweather_ui_logic PUBLIC
            Qt6::Core
            Qt6::Gui
        )

        add_library(cappedweather_ui STATIC ${CAPPEDWEATHER_UI_SOURCES})

        # QRhi and QShader live in the module's versioned include directory
        # (include/QtGui/<version>/QtGui/rhi), which Qt6::Gui does not add to the
        # include path. Qt6::GuiPrivate would add it but also exposes private
        # headers; the volume raymarch only uses the public rhi headers.
        target_include_directories(cappedweather_ui PRIVATE
            "${CAPPEDWEATHER_QT_ROOT}/include/QtGui/${Qt6_VERSION}/QtGui")

        target_link_libraries(cappedweather_ui PUBLIC
            cappedweather_core
            Qt6::Core
            Qt6::Gui
            Qt6::Widgets
            Qt6::Network
            Qt6::Xml
            BZip2::BZip2
        )
        # Extracted UI policy lives in its own Qt-Core+Gui-only library.
        target_link_libraries(cappedweather_ui PRIVATE cappedweather_ui_logic)

        if(BUILD_TESTING)
            # Hermetic home for the extracted policy: QGuiApplication, offscreen,
            # no QWidget and no cappedweather_ui on the link line. Deliberately
            # not Qt6::Test -- the seed is a plain main() so the suite cannot
            # grow a widget dependency through the test framework either.
            qt_add_executable(cappedweather_ui_logic_tests
                tests/ui_logic_tests.cpp
            )
            target_include_directories(cappedweather_ui_logic_tests
                PRIVATE
                    ${CMAKE_CURRENT_SOURCE_DIR}/src
            )
            target_link_libraries(cappedweather_ui_logic_tests PRIVATE
                cappedweather_ui_logic
            )
            add_test(NAME cappedweather_ui_logic_tests COMMAND cappedweather_ui_logic_tests -platform offscreen)
            set_tests_properties(cappedweather_ui_logic_tests PROPERTIES
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_PLUGIN_PATH=${CAPPEDWEATHER_QT_ROOT}/plugins"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CAPPEDWEATHER_QT_ROOT}/bin"
            )

            # P0-7 / P0-8 / P2-11 / P2-12: 3D request lifecycle and ticket
            # ordering. Links the UI library only because the renderer queue
            # lives there; the test runs offscreen and skips GPU work when no
            # RHI device is available.
            qt_add_executable(cappedweather_audit_ui_tests
                tests/audit_concurrency_tests.cpp
            )
            target_include_directories(cappedweather_audit_ui_tests
                PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
            target_link_libraries(cappedweather_audit_ui_tests PRIVATE
                cappedweather_ui
            )
            add_test(NAME cappedweather_audit_ui_tests
                COMMAND cappedweather_audit_ui_tests -platform offscreen)
            set_tests_properties(cappedweather_audit_ui_tests PROPERTIES
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_PLUGIN_PATH=${CAPPEDWEATHER_QT_ROOT}/plugins"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CAPPEDWEATHER_QT_ROOT}/bin"
            )
        endif()

        if(CAPPEDWEATHER_QT_MULTIMEDIA)
            target_link_libraries(cappedweather_ui PUBLIC Qt6::Multimedia)
            target_compile_definitions(cappedweather_ui PUBLIC CAPPEDWEATHER_HAS_MULTIMEDIA=1)
        endif()
        if(CAPPEDWEATHER_HAS_ZLIB)
            target_link_libraries(cappedweather_ui PRIVATE ZLIB::ZLIB)
            target_compile_definitions(cappedweather_ui PUBLIC CAPPEDWEATHER_HAS_ZLIB=1)
        endif()

        target_compile_definitions(cappedweather_ui PUBLIC
            CAPPEDWEATHER_HAS_BZIP2=1
            CAPPEDWEATHER_VERSION="${PROJECT_VERSION}"
            NOMINMAX
            WIN32_LEAN_AND_MEAN
        )

        qt_add_executable(CappedWeather
            src/app/main.cpp
        )

        target_link_libraries(CappedWeather PRIVATE cappedweather_ui)

        if(WIN32)
            add_custom_command(TARGET CappedWeather POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:CappedWeather>/tls"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${CAPPEDWEATHER_QT_ROOT}/plugins/tls/qschannelbackend.dll"
                    "$<TARGET_FILE_DIR:CappedWeather>/tls/qschannelbackend.dll"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${CAPPEDWEATHER_QT_ROOT}/plugins/tls/qcertonlybackend.dll"
                    "$<TARGET_FILE_DIR:CappedWeather>/tls/qcertonlybackend.dll"
                VERBATIM
            )
        endif()

        qt_add_executable(rotation_replay
            tools/rotation_replay.cpp
        )
        target_link_libraries(rotation_replay PRIVATE cappedweather_ui)

        qt_add_executable(mosaic_probe
            tools/mosaic_probe.cpp
        )
        target_link_libraries(mosaic_probe PRIVATE cappedweather_ui)

        find_package(Qt6 6.4 COMPONENTS Test QUIET)
        if(TARGET Qt6::Test)
            qt_add_executable(cappedweather_ui_tests
                tests/ui_smoke_test.cpp
            )
            target_link_libraries(cappedweather_ui_tests PRIVATE
                cappedweather_ui
                Qt6::Test
            )
            add_test(NAME cappedweather_ui_tests COMMAND cappedweather_ui_tests -platform offscreen)
            set_tests_properties(cappedweather_ui_tests PROPERTIES
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_PLUGIN_PATH=${CAPPEDWEATHER_QT_ROOT}/plugins"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CAPPEDWEATHER_QT_ROOT}/bin"
            )
            if(CAPPEDWEATHER_NETCDF_TARGET)
                set_property(TEST cappedweather_ui_tests APPEND PROPERTY ENVIRONMENT_MODIFICATION
                    "PATH=path_list_prepend:$<TARGET_FILE_DIR:${CAPPEDWEATHER_NETCDF_TARGET}>"
                )
            endif()

            qt_add_executable(cappedweather_live_gui_probe
                tests/live_gui_probe.cpp
            )
            target_link_libraries(cappedweather_live_gui_probe PRIVATE cappedweather_ui)

            qt_add_executable(readme_screenshots
                tools/readme_screenshots.cpp
            )
            target_link_libraries(readme_screenshots PRIVATE
                cappedweather_ui
                Qt6::Test
            )

            qt_add_executable(pan_benchmark
                tools/pan_benchmark.cpp
            )
            target_link_libraries(pan_benchmark PRIVATE
                cappedweather_ui
                Qt6::Test
            )

            qt_add_executable(volume3d_probe
                tools/volume3d_probe.cpp
            )
            target_link_libraries(volume3d_probe PRIVATE cappedweather_ui)
        endif()

        # One shader set for every QRhi backend: the GLSL sources in
        # src/app/shaders bake at build time into ":<prefix>/volume.vert.qsb"
        # and ":<prefix>/volume.frag.qsb", each carrying SPIR-V (Vulkan), GLSL
        # 150 (OpenGL), HLSL 5.0 (D3D11) and MSL 1.2 (Metal). volume_canvas.cpp
        # loads them when CAPPEDWEATHER_HAS_VOLUME_QSB is defined and keeps its
        # HLSL string otherwise, so a kit without the module still builds the
        # D3D11 path.
        #
        # The qrc is attached per executable rather than to cappedweather_ui: a
        # resource inside a static library is dropped by the linker unless the
        # consumer calls Q_INIT_RESOURCE(), and every target that renders the 3D
        # volume would have to remember. On the executables it is registered
        # before main() runs.
        #
        # GLSL 150 / HLSL 50 / MSL 12 instead of the Qt default 100 es,120,150:
        # the march loop bound (maxSteps) is a uniform, and GLSL 100 es/120
        # require constant loop bounds. QRhi's OpenGL backend needs GL 3.3 /
        # GLSL 150 anyway, and SPIR-V is always baked.
        if(CAPPEDWEATHER_QT_SHADER_TOOLS)
            foreach(_cw_shader_target
                    CappedWeather
                    cappedweather_ui_tests
                    volume3d_probe
                    pan_benchmark)
                if(TARGET ${_cw_shader_target})
                    qt_add_shaders(${_cw_shader_target} "volume_shaders"
                        PREFIX "/shaders"
                        BASE "${CMAKE_CURRENT_SOURCE_DIR}/src/app/shaders"
                        GLSL 150
                        HLSL 50
                        MSL 12
                        FILES
                            src/app/shaders/volume.vert
                            src/app/shaders/volume.frag
                    )
                endif()
            endforeach()
            target_compile_definitions(cappedweather_ui PUBLIC CAPPEDWEATHER_HAS_VOLUME_QSB=1)
            message(STATUS "Qt Shader Tools ${Qt6ShaderTools_VERSION} found: volume shader bakes to a cross-API .qsb")
        elseif(CAPPEDWEATHER_REQUIRE_SHADER_TOOLS)
            message(FATAL_ERROR
                "CAPPEDWEATHER_REQUIRE_SHADER_TOOLS=ON but Qt6::ShaderTools was not found under "
                "${CAPPEDWEATHER_QT_ROOT}.\n"
                "Install the module into the kit (aqtinstall):\n"
                "  aqt install-qt windows desktop 6.8.3 win64_msvc2022_64 -m qtshadertools --noarchives -O C:/Qt\n"
                "or configure with -DCAPPEDWEATHER_REQUIRE_SHADER_TOOLS=OFF to build the HLSL/D3D11-only path.")
        else()
            message(STATUS "Qt Shader Tools (qsb) not found: the 3D volume keeps the HLSL/D3D11-only shader")
        endif()

        set_target_properties(CappedWeather PROPERTIES
            WIN32_EXECUTABLE TRUE
            MACOSX_BUNDLE TRUE
        )
        if(APPLE)
            # Info.plist metadata for the .app bundle. packaging/macos-bundle.sh
            # adds the icon, the LICENSE and an ad-hoc signature after install;
            # the Qt runtime comes from the deploy script below.
            set_target_properties(CappedWeather PROPERTIES
                MACOSX_BUNDLE_BUNDLE_NAME "CappedWeather"
                MACOSX_BUNDLE_GUI_IDENTIFIER "io.github.mikifrfr.cappedweather"
                MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
                MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
            )
        endif()

        if(WIN32 AND (CAPPEDWEATHER_NETCDF_TARGET OR CAPPEDWEATHER_HDF5_TARGET))
            set(_cw_runtime_dirs "${CAPPEDWEATHER_QT_ROOT}/bin")
            if(CAPPEDWEATHER_NETCDF_TARGET)
                list(APPEND _cw_runtime_dirs "$<TARGET_FILE_DIR:${CAPPEDWEATHER_NETCDF_TARGET}>")
            endif()
            # TARGET_FILE_DIR needs a real target; the HDF5 fallback can be a
            # bare library path list, in which case there is nothing to harvest.
            if(CAPPEDWEATHER_HDF5_TARGET AND TARGET ${CAPPEDWEATHER_HDF5_TARGET})
                list(APPEND _cw_runtime_dirs "$<TARGET_FILE_DIR:${CAPPEDWEATHER_HDF5_TARGET}>")
            endif()
            install(TARGETS CappedWeather
                RUNTIME_DEPENDENCIES
                    DIRECTORIES ${_cw_runtime_dirs}
                    PRE_EXCLUDE_REGEXES "^api-ms-" "^ext-ms-"
                    POST_EXCLUDE_REGEXES ".*[Ss]ystem32/.*"
                BUNDLE DESTINATION .
                RUNTIME DESTINATION bin
            )
        else()
            install(TARGETS CappedWeather
                BUNDLE DESTINATION .
                RUNTIME DESTINATION bin
            )
        endif()
        if(CAPPEDWEATHER_DEPLOY_QT)
            qt_generate_deploy_app_script(
                TARGET CappedWeather
                OUTPUT_SCRIPT CAPPEDWEATHER_DEPLOY_SCRIPT
                NO_UNSUPPORTED_PLATFORM_ERROR
            )
            install(SCRIPT ${CAPPEDWEATHER_DEPLOY_SCRIPT})
        endif()
    else()
        message(WARNING "Qt6 and/or BZip2 was not found. The CappedWeather GUI target is skipped; core tests remain available.")
    endif()
endif()

# Linux desktop integration only: launchers read the .desktop file and the
# XDG icon. macOS ships a .app bundle (which carries its own icon) and Windows
# an NSIS installer, so these would be dead weight in those prefixes.
if(UNIX AND NOT APPLE)
    install(FILES packaging/CappedWeather.desktop DESTINATION share/applications)
    install(FILES packaging/CappedWeather.png DESTINATION share/icons/hicolor/256x256/apps)
endif()

# AGPL-3.0-or-later: ship the license text inside every package (CPack shows
# CPACK_RESOURCE_FILE_LICENSE in installer UI but does not pack the file).
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE" DESTINATION .)
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/README.md")
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/README.md" DESTINATION .)
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/docs/release-notes-v1.0.0.md")
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/docs/release-notes-v1.0.0.md"
        DESTINATION . RENAME RELEASE-NOTES.md)
endif()

# Shader sources are installed next to the binary even though the release
# executables embed the baked .qsb: packagers and downstream builders use them
# to verify the shipped 3D path, and the AGPL corresponding-source promise is
# easier to audit when the GLSL travels with the program. The install step is
# also what packaging/*.sh check for fail-closed.
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/src/app/shaders/"
    DESTINATION share/cappedweather/shaders
    FILES_MATCHING
        PATTERN "*.vert"
        PATTERN "*.frag"
        PATTERN "*.comp"
)

# Runtime data subset. The raw replay corpus under data/ is ~1.9 GB and is
# source-only (data/README.md explains why); packages carry only the small
# manifests and warning truth needed to describe the verification cases.
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/data/README.md"
    DESTINATION data
)
install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/data/verification/cases.json"
    "${CMAKE_CURRENT_SOURCE_DIR}/data/verification/20250516-warnings.geojson"
    "${CMAKE_CURRENT_SOURCE_DIR}/data/verification/20250518-warnings.geojson"
    DESTINATION data/verification
)
install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/data/rotation_cases/cases.json"
    DESTINATION data/rotation_cases
)

set(CPACK_PACKAGE_NAME "CappedWeather")
set(CPACK_PACKAGE_VENDOR "Mikifrfr")
set(CPACK_PACKAGE_CONTACT "Mikifrfr@users.noreply.github.com")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Operational real-time Level II radar viewer")
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
set(CPACK_PACKAGE_FILE_NAME "CappedWeather-${PROJECT_VERSION}-${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
set(CPACK_PACKAGE_LICENSE "AGPL-3.0-or-later")
if(WIN32)
    set(CPACK_GENERATOR "ZIP;NSIS")
    set(CPACK_NSIS_PACKAGE_NAME "CappedWeather")
    set(CPACK_NSIS_DISPLAY_NAME "CappedWeather Level II Radar")
    set(CPACK_PACKAGE_INSTALL_DIRECTORY "CappedWeather")
    set(CPACK_NSIS_ENABLE_UNINSTALL_BEFORE_INSTALL ON)
    set(CPACK_NSIS_MENU_LINKS "bin/CappedWeather.exe" "CappedWeather Level II Radar")
else()
    # Linux: TGZ. macOS release artifacts are assembled by
    # packaging/macos-bundle.sh (macdeployqt, dylib fixups, ad-hoc signature),
    # not by CPack: a CPack TGZ of the raw install tree would carry undeployed
    # dylibs and an unsigned bundle.
    set(CPACK_GENERATOR "TGZ")
endif()
include(CPack)

# --- Distribution track: build-tree Windows Qt deploy (appended) ---
# Lets build/Release/CappedWeather.exe run without manual PATH setup by
# copying the Qt runtime next to it via windeployqt.
# Existing install()/CPack rules above are untouched; opt in with:
#   cmake --build build --target cappedweather_deploy_build_tree --config Release
if(WIN32 AND Qt6_FOUND)
    if(TARGET CappedWeather)
        find_program(CAPPEDWEATHER_WINDEPLOYQT_EXE windeployqt.exe
            HINTS
                "${CAPPEDWEATHER_QT_ROOT}/bin"
                "$ENV{CMAKE_PREFIX_PATH}/bin"
                "C:/Qt/6.8.3/msvc2022_64/bin"
        )
        if(CAPPEDWEATHER_WINDEPLOYQT_EXE)
            add_custom_target(cappedweather_deploy_build_tree
                COMMAND "${CAPPEDWEATHER_WINDEPLOYQT_EXE}" --release --no-translations "$<TARGET_FILE:CappedWeather>"
                DEPENDS CappedWeather
                COMMENT "Running windeployqt on the build-tree CappedWeather.exe"
                VERBATIM
            )
        else()
            message(STATUS "windeployqt.exe not found: cappedweather_deploy_build_tree target skipped")
        endif()
    endif()
endif()
