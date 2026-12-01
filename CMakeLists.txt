cmake_minimum_required(VERSION 3.12)

# Pull in SDK (must be before project)
include(pico_sdk_import.cmake)

project(picow_aqm C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

if (PICO_SDK_VERSION_STRING VERSION_LESS "1.3.0")
    message(FATAL_ERROR "Raspberry Pi Pico SDK version 1.3.0 (or later) required. Your version is ${PICO_SDK_VERSION_STRING}")
endif()

# Initialize the SDK
pico_sdk_init()

add_compile_options(-Wall
        -Wno-format          # int != int32_t as far as the compiler is concerned because gcc has int32_t as long int
        -Wno-unused-function # we have some for the docs that aren't called
        -Wno-maybe-uninitialized
        )

if (PICO_CYW43_SUPPORTED) # set by BOARD=pico-w
    if (NOT TARGET pico_cyw43_arch)
        message("Skipping build as support is not available")
    else()
        set(WIFI_SSID "${WIFI_SSID}" CACHE INTERNAL "WiFi SSID")
        set(WIFI_PASSWORD "${WIFI_PASSWORD}" CACHE INTERNAL "WiFi password")

        if ("${WIFI_SSID}" STREQUAL "")
            message("Skipping build as WIFI_SSID is not defined")
        elseif ("${WIFI_PASSWORD}" STREQUAL "")
            message("Skipping build as WIFI_PASSWORD is not defined")
        else()
            set(AQM_UPLINK "SUPABASE" CACHE STRING "Where readings are sent: SUPABASE or MQTT")
            set_property(CACHE AQM_UPLINK PROPERTY STRINGS SUPABASE MQTT)
            if (AQM_UPLINK STREQUAL "SUPABASE")
                set(AQM_UPLINK_SRC uplink_supabase.c)
            elseif (AQM_UPLINK STREQUAL "MQTT")
                set(AQM_UPLINK_SRC uplink_mqtt.c)
            else()
                message(FATAL_ERROR "AQM_UPLINK must be SUPABASE or MQTT, got '${AQM_UPLINK}'")
            endif()
            message("picow_aqm: uplink = ${AQM_UPLINK}")

            add_executable(picow_aqm
                main.c
                ${AQM_UPLINK_SRC}
                sensors.c
                sample_queue.c
                payload.c
                time_sync.c
                drivers/onboard_temp.c
                drivers/fake_sensor.c
                # add your sensor drivers here, e.g. drivers/sht31.c
            )

            # USB serial for logs (use `screen /dev/ttyACM0` or any serial monitor)
            pico_enable_stdio_usb(picow_aqm 1)
            pico_enable_stdio_uart(picow_aqm 1)

            set(AQM_DEVICE_ID "aqm-01" CACHE STRING "Unique id of this monitor (MQTT topic + client id)")
            option(AQM_FAKE_SENSORS "Generate fake air-quality values for testing" OFF)

            target_compile_definitions(picow_aqm PRIVATE
                WIFI_SSID=\"${WIFI_SSID}\"
                WIFI_PASSWORD=\"${WIFI_PASSWORD}\"
                AQM_DEVICE_ID=\"${AQM_DEVICE_ID}\"
                NO_SYS=1
            )
            if (AQM_FAKE_SENSORS)
                target_compile_definitions(picow_aqm PRIVATE AQM_FAKE_SENSORS=1)
            endif()

            target_include_directories(picow_aqm PRIVATE
                ${CMAKE_CURRENT_LIST_DIR}
            )

            target_link_libraries(picow_aqm
                pico_cyw43_arch_lwip_poll
                pico_stdlib
                pico_rand
                hardware_adc
                hardware_i2c
                pico_lwip_mbedtls
                pico_mbedtls
                pico_lwip_mqtt
                pico_lwip_sntp
            )

            pico_add_extra_outputs(picow_aqm)
        endif()
    endif()
endif()

