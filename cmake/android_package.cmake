# Packages a program for Android (pr_android_package in cmake/build.cmake) as an APK, as a step of building the program.
#
#   cmake -DMANIFEST=<file> -DLIBRARY=<file> -DSTRIP=<program> -DABI=<abi> -DJAVA_LIST=<file> -DRESOURCES=<directory>
#         -DWORK=<directory> -DOUTPUT=<file> -DMIN_SDK=<level> -DJAVA_HOME=<directory> -DBUILD_TOOLS=<directory>
#         -DPLATFORM_JAR=<file> -DKEYSTORE=<file> -P android_package.cmake
#
# LIBRARY is the program, a shared library that the activity loads, and STRIP removes its debug information, which stays
# in the build. JAVA_LIST lists the Java sources of the program and the libraries that it links, one a line. RESOURCES
# holds its staged resources, if it exists, which become the package's assets. Everything that the program maps, its
# library and its resources, is stored without compression and aligned, so that it runs and reads from the package.
# KEYSTORE signs the package with the debug key that keytool made (tools/build/android.py), which a device accepts from
# adb, and a store does not.

cmake_minimum_required(VERSION 3.28)

# The build tools' scripts find Java by JAVA_HOME.
set(ENV{JAVA_HOME} "${JAVA_HOME}")
set(scriptSuffix "")
if (CMAKE_HOST_WIN32)
    set(scriptSuffix ".bat")
endif()

# Runs a command, and fails with what it prints if it fails.
function(run)
    execute_process(COMMAND ${ARGV} RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE output)
    if (NOT result EQUAL 0)
        list(GET ARGV 0 command)
        message(FATAL_ERROR "${command} failed: ${output}")
    endif()
endfunction()

file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}/classes" "${WORK}/package/lib/${ABI}")

run("${JAVA_HOME}/bin/javac" -Xlint:all,-options -Werror --release 11 -cp "${PLATFORM_JAR}" -d "${WORK}/classes"
    "@${JAVA_LIST}")
file(GLOB_RECURSE classes "${WORK}/classes/*.class")
run("${BUILD_TOOLS}/d8${scriptSuffix}" --release --min-api ${MIN_SDK} --lib "${PLATFORM_JAR}"
    --output "${WORK}/package" ${classes})

get_filename_component(library "${LIBRARY}" NAME)
run("${STRIP}" -o "${WORK}/package/lib/${ABI}/${library}" "${LIBRARY}")

set(assets)
if (IS_DIRECTORY "${RESOURCES}")
    set(assets -A "${RESOURCES}")
endif()
run("${BUILD_TOOLS}/aapt2" link --manifest "${MANIFEST}" -I "${PLATFORM_JAR}" --no-compress-regex ".*" ${assets}
    -o "${WORK}/unaligned.apk")
# jar adds the files on every host. The package is no Java archive, so it gets no manifest of one.
run("${JAVA_HOME}/bin/jar" --update --no-compress --no-manifest --file "${WORK}/unaligned.apk" -C "${WORK}/package" .)
run("${BUILD_TOOLS}/zipalign" -f -P 16 4 "${WORK}/unaligned.apk" "${WORK}/unsigned.apk")
run("${BUILD_TOOLS}/apksigner${scriptSuffix}" sign --ks "${KEYSTORE}" --ks-pass pass:android
    --out "${WORK}/signed.apk" "${WORK}/unsigned.apk")
# The package appears whole.
file(RENAME "${WORK}/signed.apk" "${OUTPUT}")
