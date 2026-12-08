# Layer: util. Presentation-lateness trace; compiles to nothing unless
# CONFIG_P3A_FRAME_TRACE is set (sdkconfig.trace.defaults, sdkconfig.diag.defaults).
set(srcs "")
if(CONFIG_P3A_FRAME_TRACE)
    list(APPEND srcs "frame_trace.c" "frame_trace_wraps.c")
endif()

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "include"
    REQUIRES esp_timer
    PRIV_REQUIRES log sdmmc spi_flash p3a_util
)

if(CONFIG_P3A_FRAME_TRACE)
    # Link-time wrappers (see frame_trace_wraps.c). INTERFACE so the options
    # reach the final executable link. Absent from release builds. Reads are
    # timed by sd_idle_wait's wrap of sdmmc_read_sectors (ld takes one wrap
    # per symbol, and the read retry needs it too).
    target_link_options(${COMPONENT_LIB} INTERFACE
        "-Wl,--wrap=sdmmc_write_sectors"
        "-Wl,--wrap=esp_flash_read"
        "-Wl,--wrap=esp_flash_write"
        "-Wl,--wrap=esp_flash_erase_region")
    # Keep the wrapper objects even though nothing references them by name.
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-u __wrap_sdmmc_write_sectors" "-u __wrap_esp_flash_read" "-u __wrap_esp_flash_write" "-u __wrap_esp_flash_erase_region")
endif()
