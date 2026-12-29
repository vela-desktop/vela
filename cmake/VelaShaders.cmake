# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

find_program(GLSLC NAMES glslc REQUIRED)

# Shaders: GLSL -> SPIR-V during the build, included in the executable as a
# list of numbers ("name.spv.inc", to put inside a uint32_t array).
set(VELA_SHADER_DIR ${CMAKE_CURRENT_BINARY_DIR}/shaders)
file(MAKE_DIRECTORY ${VELA_SHADER_DIR})
# glslc writes unescaped spaces in depfiles. Keep the two includes explicit
# so Make and Ninja both track them in paths containing spaces.
set(shader_dir ${CMAKE_CURRENT_SOURCE_DIR}/src/render/shaders)
set(shape_shaders texture.frag rect.frag shadow.frag blur_mix.frag)
set(VELA_SHADERS)
foreach(shader quad.vert blur_down.frag blur_up.frag ${shape_shaders})
    set(source ${shader_dir}/${shader})
    set(includes ${shader_dir}/push.glsl)
    if(shader IN_LIST shape_shaders)
        list(APPEND includes ${shader_dir}/shape.glsl)
    endif()
    set(output ${VELA_SHADER_DIR}/${shader}.spv.inc)
    add_custom_command(
        OUTPUT ${output}
        COMMAND ${GLSLC} --target-env=vulkan1.4 -O -mfmt=num -o ${output} ${source}
        DEPENDS ${source} ${includes}
        VERBATIM
        COMMENT "Compiling shader ${shader}")
    list(APPEND VELA_SHADERS ${output})
endforeach()
