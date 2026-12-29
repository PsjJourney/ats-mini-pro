
get_filename_component(dir ${CMAKE_CURRENT_LIST_FILE} PATH)
FILE(GLOB_RECURSE app_sources ${dir}/src/*.cpp)

idf_component_register(
  SRCS ${app_sources}
  INCLUDE_DIRS "src"
  REQUIRES arduino-esp32 esp_driver_i2s fatfs
)

# Upstream AudioI2S 3.4.0 trips GCC 13's maybe-uninitialized warning in the
# synchronized-lyrics timing path. Keep the warning visible without failing IDF's -Werror build.
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-error=maybe-uninitialized)
