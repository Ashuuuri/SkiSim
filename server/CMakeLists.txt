# == DO NOT EDIT THE FOLLOWING LINES for the Raspberry Pi Pico VS Code Extension to work ==
if(WIN32)
    set(USERHOME $ENV{USERPROFILE})
else()
    set(USERHOME $ENV{HOME})
endif()
set(sdkVersion 2.3.1)
set(toolchainVersion 15_2_Rel1)
set(picotoolVersion 2.3.1)
set(picoVscode ${USERHOME}/.pico-sdk/cmake/pico-vscode.cmake)
if (EXISTS ${picoVscode})
    include(${picoVscode})
endif()
# ====================================================================================
# Pico 2 W (RP2350 + CYW43439). Without this the wireless chip and LED do not work.
# For an original Pico W, configure with -DPICO_BOARD=pico_w.
set(PICO_BOARD pico2_w CACHE STRING "Board type")

cmake_minimum_required(VERSION 3.13)

include(pico_sdk_import.cmake)

# Generate compile_commands.json for VS Code IntelliSense
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

project(skisim_server C CXX ASM)

pico_sdk_init()

# Shared code lives only in the board tree; reference it, do not copy it.
set(SKI_SHARED_DIR ${CMAKE_CURRENT_LIST_DIR}/../board/shared)

# Sensor source: UDP (default) or LOCAL (wired fallback, not implemented yet)
set(SKI_SOURCE UDP CACHE STRING "Sensor source: UDP or LOCAL")
set_property(CACHE SKI_SOURCE PROPERTY STRINGS UDP LOCAL)
if (SKI_SOURCE STREQUAL "UDP")
    set(SKI_SOURCE_FILE src/source_udp.c)
elseif (SKI_SOURCE STREQUAL "LOCAL")
    message(FATAL_ERROR "SKI_SOURCE=LOCAL is not implemented yet")
else()
    message(FATAL_ERROR "SKI_SOURCE must be UDP or LOCAL, got '${SKI_SOURCE}'")
endif()

add_executable(skisim_server
    src/main.c
    src/net_ap.c
    src/render.c
    src/game.c
    src/audio.c
    src/input.c
    src/body_link.c
    ${SKI_SOURCE_FILE}
    lib/vga16_graphics_v3.c     # course VGA driver (it #includes the font files)
)

# Course VGA PIO programs
pico_generate_pio_header(skisim_server ${CMAKE_CURRENT_LIST_DIR}/lib/hsync.pio)
pico_generate_pio_header(skisim_server ${CMAKE_CURRENT_LIST_DIR}/lib/vsync.pio)
pico_generate_pio_header(skisim_server ${CMAKE_CURRENT_LIST_DIR}/lib/rgb.pio)

# The course VGA driver's PIO timing assumes a 150 MHz system clock
# (hsync/vsync divide by 6 for 25 MHz). 150 MHz is the RP2350 default; on a
# Pico W (RP2040) this also raises the clock from 125 to 150 MHz.
target_compile_definitions(skisim_server PRIVATE
    SYS_CLK_KHZ=150000
    CYW43_PIO_CLOCK_DIV_INT=3   # WiFi chip bus at 150 MHz / 3 = 50 MHz PIO clock (the 125 MHz default gives 62.5): well inside spec
    PICO_STACK_SIZE=0x1000          # 4 KB per core (default 2 KB); printf with floats is stack hungry
    PICO_CORE1_STACK_SIZE=0x1000
)

target_include_directories(skisim_server PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/src
    ${CMAKE_CURRENT_LIST_DIR}/lib   # course VGA driver and protothreads
    ${SKI_SHARED_DIR}          # also where lwIP finds lwipopts.h
)

target_link_libraries(skisim_server
    pico_stdlib
    pico_bootsel_via_double_reset
    pico_cyw43_arch_lwip_threadsafe_background
    pico_multicore
    pico_sync
    hardware_pio
    hardware_dma
    hardware_irq
    hardware_sync
    hardware_clocks
    hardware_spi                    # MCP4822 DAC
    hardware_timer                  # audio sample interrupt
)

# Serial output on both USB and UART0 (GP0 TX / GP1 RX, 115200 baud)
pico_enable_stdio_usb(skisim_server 1)
pico_enable_stdio_uart(skisim_server 1)

pico_add_extra_outputs(skisim_server)
