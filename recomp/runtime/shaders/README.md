GLSL versions of the renderer's Metal shaders (the MSL in `d3d7.inc` and `touch.inc`), for Vulkan on
Android: `platform/android/build_android.sh` compiles them to SPIR-V with the NDK's `glslc`. Keep each
in step with its Metal original. Resource sets follow SDL's rules for SPIR-V: vertex shaders' uniform
buffers in set 1, fragment shaders' textures in set 2 and uniform buffers in set 3.
