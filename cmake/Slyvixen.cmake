# Slyvixen from CMake: the bootloader as a target of your build, and apps linked
# for its slots and packed as images, so one `cmake --build` makes both.
#
#   include(<slyvixen>/cmake/Slyvixen.cmake)
#   # or: find_package(Slyvixen REQUIRED PATHS <slyvixen>)
#
#   slyvixen_bootloader(<name> BOARD <board>
#       [PRESET <preset>]             minimal, hobby, product, secure (configs/)
#       [CONFIG <file>]               a .config or defconfig to start from
#       [FRAGMENTS <file>...]         Kconfig fragments, applied in order
#       [SET <ID=VALUE>...]           applied last
#       [OUTPUT_DIR <dir>])           default: ${CMAKE_CURRENT_BINARY_DIR}/<name>
#
#     At configure time MuConfigurator writes <dir>/.config (the board's defconfig,
#     then PRESET, CONFIG, FRAGMENTS, SET, in that order) and, for bare-metal MCUs,
#     the flash layout. Its settings come back as variables named <name>_<VAR>:
#     <name>_SLYVIXEN_SOC, <name>_CONFIG_SIGNATURES, <name>_SLYVIXEN_SLOT_A_LINK,
#     <name>_SLYVIXEN_SLOTS ... (all of <dir>/sly_config.cmake), and
#     <name>_OUTPUT_DIR. The build step runs `mu build`; its depfile names every
#     source and Kconfig file it read, so it reruns when one of them changes.
#
#     Targets: <name> (in ALL), <name>-menuconfig, <name>-space, <name>-check,
#     <name>-savedefconfig (writes <name>.defconfig in the source folder).
#     menuconfig edits <dir>/.config, which the next configure rewrites from the
#     inputs above: keep lasting changes in a fragment, or in CONFIG.
#
#   slyvixen_app(<target> BOOTLOADER <name>
#       [SLOT <slot>]                 default a
#       [VERSION <x.y.z>] [SECURITY <n>] [NAME <name>] [KEY <secret key>] [TRIAL_MS <ms>] [GOLDEN]
#       [LINKER_SCRIPT <file>]        your own SECTIONS; default: cmake/slyvixen-app.ld (Cortex-M)
#       [NO_PACK])
#
#     Links <target> (an executable) for the slot: the slot's memory map from the
#     bootloader's build (app-slot-<slot>.ld) plus the sections script. Then packs
#     it with mbtool into <target>.mimg next to it (unless NO_PACK). Sets
#     <target>_IMAGE to that file.
#
# Needs Python 3.11+ (MuConfigurator) and CMake 3.20+.

cmake_minimum_required(VERSION 3.20)
include_guard(GLOBAL)

set(SLYVIXEN_DIR "${CMAKE_CURRENT_LIST_DIR}/.." CACHE PATH "the Slyvixen tree")
get_filename_component(SLYVIXEN_DIR "${SLYVIXEN_DIR}" ABSOLUTE)
find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
set(SLYVIXEN_MU "${Python3_EXECUTABLE}" "${SLYVIXEN_DIR}/mu")
set(SLYVIXEN_MBTOOL "${Python3_EXECUTABLE}" "${SLYVIXEN_DIR}/tools/mbtool.py")

function(_slyvixen_mu out_var)
  execute_process(COMMAND ${SLYVIXEN_MU} ${ARGN}
                  RESULT_VARIABLE rc OUTPUT_VARIABLE so ERROR_VARIABLE se
                  OUTPUT_STRIP_TRAILING_WHITESPACE)
  if(NOT rc EQUAL 0)
    string(REPLACE ";" " " shown "${ARGN}")
    message(FATAL_ERROR "Slyvixen: mu ${shown} failed:\n${so}\n${se}")
  endif()
  if(se)
    message(STATUS "Slyvixen: ${se}")
  endif()
  set(${out_var} "${so}" PARENT_SCOPE)
endfunction()

function(slyvixen_bootloader name)
  cmake_parse_arguments(PARSE_ARGV 1 A "" "BOARD;PRESET;CONFIG;OUTPUT_DIR" "FRAGMENTS;SET")
  if(A_UNPARSED_ARGUMENTS)
    message(FATAL_ERROR "slyvixen_bootloader(${name}): unknown arguments ${A_UNPARSED_ARGUMENTS}")
  endif()
  if(NOT A_OUTPUT_DIR)
    set(A_OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/${name}")
  endif()
  get_filename_component(out "${A_OUTPUT_DIR}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_BINARY_DIR}")
  file(MAKE_DIRECTORY "${out}")
  set(cfg "${out}/.config")
  set(inputs)
  foreach(f IN LISTS A_CONFIG A_FRAGMENTS)
    get_filename_component(f "${f}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    list(APPEND inputs "${f}")
  endforeach()
  set(board "${A_BOARD}")
  if(NOT board)
    if(NOT A_CONFIG)
      message(FATAL_ERROR "slyvixen_bootloader(${name}): needs BOARD (or a CONFIG that names one)")
    endif()
    list(GET inputs 0 first)
    _slyvixen_mu(board -c "${first}" get BOARD)
  endif()

  # the configuration (.config is only replaced when it changes, so an unchanged
  # configure doesn't rebuild), and the layout where there is one
  _slyvixen_mu(_ -c "${cfg}.new" defconfig "${board}" ${A_PRESET} ${inputs})
  if(A_SET)
    _slyvixen_mu(_ -c "${cfg}.new" set ${A_SET})
  endif()
  execute_process(COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${cfg}.new" "${cfg}")
  _slyvixen_mu(build_kind -c "${cfg}" get BUILD)
  if(build_kind STREQUAL "mcu")
    _slyvixen_mu(_ -c "${cfg}" layout -o "${out}")
  endif()
  # its own file: the build rewrites sly_config.cmake, and CMake reconfigures when an include()d file changes
  _slyvixen_mu(_ -c "${cfg}" export cmake --build-dir "${out}" -o "${out}/sly_configure.cmake")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${inputs})

  # its settings, as <name>_<VAR> in the caller's scope
  get_cmake_property(before VARIABLES)
  include("${out}/sly_configure.cmake")
  get_cmake_property(after VARIABLES)
  list(REMOVE_ITEM after ${before} before)
  foreach(v IN LISTS after)
    if(v MATCHES "^(CONFIG_|SLYVIXEN_)")
      set(${name}_${v} "${${v}}" PARENT_SCOPE)
    endif()
  endforeach()
  set(${name}_OUTPUT_DIR "${out}" PARENT_SCOPE)

  set(byproducts)
  foreach(s IN LISTS SLYVIXEN_SLOTS)
    list(APPEND byproducts "${out}/app-slot-${s}.ld")
  endforeach()
  if(build_kind STREQUAL "avr")
    list(APPEND byproducts "${out}/mimiboot-lite.hex" "${out}/mimiboot-lite.elf")
  elseif(build_kind STREQUAL "mcu")
    list(APPEND byproducts "${out}/mimiboot.bin" "${out}/mimiboot.hex")
  endif()
  add_custom_command(
    OUTPUT "${out}/build-info.json"
    BYPRODUCTS ${byproducts}
    COMMAND ${SLYVIXEN_MU} -c "${cfg}" build -o "${out}"
    DEPENDS "${cfg}"
    DEPFILE "${out}/build.d"
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    COMMENT "Slyvixen bootloader ${name} for ${board}"
    VERBATIM)
  add_custom_target(${name} ALL DEPENDS "${out}/build-info.json")
  set_target_properties(${name} PROPERTIES SLYVIXEN_OUTPUT_DIR "${out}" SLYVIXEN_CONFIG "${cfg}"
                        SLYVIXEN_BOARD "${board}" SLYVIXEN_SOC "${SLYVIXEN_SOC}" SLYVIXEN_ARCH "${SLYVIXEN_ARCH}"
                        SLYVIXEN_BUILD "${build_kind}")

  add_custom_target(${name}-menuconfig COMMAND ${SLYVIXEN_MU} -c "${cfg}" menuconfig USES_TERMINAL VERBATIM)
  add_custom_target(${name}-space COMMAND ${SLYVIXEN_MU} -c "${cfg}" space -o "${out}" --no-build
                    DEPENDS ${name} USES_TERMINAL VERBATIM)
  add_custom_target(${name}-check COMMAND ${SLYVIXEN_MU} -c "${cfg}" check USES_TERMINAL VERBATIM)
  add_custom_target(${name}-savedefconfig
                    COMMAND ${SLYVIXEN_MU} -c "${cfg}" savedefconfig -o "${CMAKE_CURRENT_SOURCE_DIR}/${name}.defconfig"
                    VERBATIM)
endfunction()

function(slyvixen_app target)
  cmake_parse_arguments(PARSE_ARGV 1 A "GOLDEN;NO_PACK" "BOOTLOADER;SLOT;VERSION;SECURITY;NAME;KEY;TRIAL_MS;LINKER_SCRIPT" "")
  if(NOT A_BOOTLOADER OR NOT TARGET ${A_BOOTLOADER})
    message(FATAL_ERROR "slyvixen_app(${target}): BOOTLOADER must name a slyvixen_bootloader() target")
  endif()
  get_target_property(out ${A_BOOTLOADER} SLYVIXEN_OUTPUT_DIR)
  get_target_property(soc ${A_BOOTLOADER} SLYVIXEN_SOC)
  get_target_property(arch ${A_BOOTLOADER} SLYVIXEN_ARCH)
  get_target_property(kind ${A_BOOTLOADER} SLYVIXEN_BUILD)
  if(NOT A_SLOT)
    set(A_SLOT a)
  endif()
  if(NOT A_VERSION)
    set(A_VERSION 0.0.1)
  endif()
  if(NOT A_NAME)
    set(A_NAME ${target})
  endif()
  add_dependencies(${target} ${A_BOOTLOADER})

  if(kind STREQUAL "mcu")
    set(mem "${out}/app-slot-${A_SLOT}.ld")
    if(NOT EXISTS "${mem}")
      file(GLOB have RELATIVE "${out}" "${out}/app-slot-*.ld")
      message(FATAL_ERROR "slyvixen_app(${target}): ${A_BOOTLOADER} has no slot ${A_SLOT} for apps (it has: ${have})")
    endif()
    if(A_LINKER_SCRIPT)
      get_filename_component(sections "${A_LINKER_SCRIPT}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    else()
      set(sections "${SLYVIXEN_DIR}/cmake/slyvixen-app.ld")
    endif()
    # one script: the slot's MEMORY, then the SECTIONS (ld takes quoted paths in INCLUDE)
    set(script "${CMAKE_CURRENT_BINARY_DIR}/${target}-slot-${A_SLOT}.ld")
    file(WRITE "${script}" "/* generated: ${target} in slot ${A_SLOT} of ${A_BOOTLOADER} */\nINCLUDE \"${mem}\"\nINCLUDE \"${sections}\"\n")
    target_link_options(${target} PRIVATE "-T${script}")
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${mem}" "${sections}" "${script}")
  endif()

  if(A_NO_PACK OR kind STREQUAL "avr")
    return()
  endif()
  string(SUBSTRING "${soc}" 0 15 tgt)
  set(pack --target "${tgt}" --name "${A_NAME}" --version "${A_VERSION}")
  if(arch STREQUAL "arm" OR arch STREQUAL "riscv")
    list(APPEND pack --arch ${arch})
  endif()
  if(A_SECURITY)
    list(APPEND pack --secver ${A_SECURITY})
  endif()
  if(A_KEY)
    get_filename_component(key "${A_KEY}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    list(APPEND pack --key "${key}")
  endif()
  if(A_TRIAL_MS)
    list(APPEND pack --trial-ms ${A_TRIAL_MS})
  endif()
  if(A_GOLDEN)
    list(APPEND pack --golden)
  endif()
  add_custom_command(TARGET ${target} POST_BUILD
    COMMAND ${SLYVIXEN_MBTOOL} pack "$<TARGET_FILE:${target}>" -o "$<TARGET_FILE_DIR:${target}>/${target}.mimg" ${pack}
    COMMENT "Packing ${target} for slot ${A_SLOT} (${target}.mimg)"
    VERBATIM)
  set(${target}_IMAGE "$<TARGET_FILE_DIR:${target}>/${target}.mimg" PARENT_SCOPE)
endfunction()
