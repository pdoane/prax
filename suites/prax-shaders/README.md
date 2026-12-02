# Broken shader sets

`suites/prax-shaders` holds no files: its cases are the shader sets of lib/render's tests that each break one rule of
a set (lib/render/CMakeLists.txt), from source that does not compile to a parameter record that C and the shaders
would read differently. A set's check (lib/render/render_shaders_check.cmake) runs as the build would run it, and the
case passes if the check fails and says what the set breaks and in which source. The runner
(`tools/suite/prax/shaders.py`) reads the sets from the manifest that configuring the build writes.
