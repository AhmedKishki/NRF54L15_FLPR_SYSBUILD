===========================
nRF54L15 dual-core firmware
===========================

Dual-core firmware for the Nordic nRF54L15. The application is a remote control that uses a custom LIN protocol, with a Bluetooth Low Energy link and five addressable RGB LEDs.

The nRF54L15 has two cores and the firmware uses both. The Cortex-M33 application core runs Bluetooth, LIN, and the buttons. The RISC-V coprocessor, Nordic's FLPR, bit-bangs the RGB LED chain.

Why two cores
-------------

A WS2812 chain needs a one-wire signal with pulse widths well under a microsecond. On the M33 that means bit-banging with interrupts locked, and locked interrupts disturb the radio timing MPSL depends on. One core cannot do both the LEDs and Bluetooth. The FLPR keeps the LED timing in a tight busy loop while the M33 stays free for the radio and the rest of the application.

How the cores divide the work
-----------------------------

The application core (``cpuapp``, Cortex-M33) runs Bluetooth, the LIN bus, and the buttons. Bluetooth is a peripheral with the Nordic UART Service, Just Works pairing, and bonding kept across reboots in settings storage. The LIN responder detects the break on the RX line through a GPIO, while the async UART reads the frame bytes. Five active-low buttons on Port 2 are polled every 10 ms behind an integrator debounce, since Port 2 has no GPIOTE and polling is the only route. The core also starts the FLPR and talks to it over IPC.

The coprocessor (``cpuflpr``, RISC-V FLPR) does the one timing-critical job. It bit-bangs the WS2812 chain with direct register writes and inline RISC-V delay loops tuned to the 0 and 1 pulse widths, and takes its LED commands from the M33 over the same IPC link.

Building and launching the FLPR
-------------------------------

Both cores build in one sysbuild pass. Sysbuild builds the FLPR image first for the ``cpuflpr`` target, then builds the application and embeds the FLPR binary inside it. ``scripts/bin_to_header.py`` turns the FLPR ``zephyr.bin`` into a C array in ``flpr_firmware.h``, and the application compiles that in. The build produces a single image, around 27 KB of it the FLPR. One image means one thing to sign and one update for both cores.

The application starts the FLPR from ``main()``. ``CONFIG_NORDIC_VPR_LAUNCHER`` is off, so Nordic's automatic launcher never runs. In its place ``flpr_start()`` in ``src/flpr/flpr.c`` powers up the FLPR SRAM window, copies the embedded image to ``0x20028000``, sets the VPR program counter there, and releases the core. Starting it from ``main()`` lets the M33 control when the FLPR runs. Here it comes up first, before IPC, so its endpoint is ready when the link bonds.

This setup follows `vidarbe/ncs_hello_world_with_flpr <https://github.com/vidarbe/ncs_hello_world_with_flpr>`__, its ``prj.conf`` in particular. That sample runs the application core and the FLPR together under sysbuild without the ``nordic-flpr`` snippet: launcher off, FLPR image embedded, started from the application. The snippet fits the other layout, where the FLPR is the main image and a small launcher runs on the application core. For a full application that runs on the M33 with the FLPR as a helper, the snippet does not fit, and embedding the image is cleaner.

Talking between the cores
-------------------------

The cores talk over Zephyr's IPC service on the icmsg backend. The transport is a shared SRAM region split into two one-way channels, with a pair of VEVIF mailboxes for signalling. Messages are a fixed 64-bit word defined in ``comm.h``, the same header on both sides. The link runs both ways: the M33 sends LED commands and the FLPR can answer.

Memory layout
-------------

The 256 KB of SRAM splits between the two cores. The application uses the bottom 160 KB, from ``0x20000000``. The FLPR uses the 96 KB above it, from ``0x20028000``, which is where the image is copied and where it runs. Two small reserved windows inside the application's range, at ``0x20018000`` and ``0x20020000``, are the IPC channels. The board overlay sets this split directly, since the FLPR launcher that would otherwise provide it is off.

Build and flash
---------------

Built against nRF Connect SDK v3.3.1 (Zephyr 4.3.99) for a custom out-of-tree board, ``an54lvp15``. The board definition is outside this repository, and ``BOARD_ROOT`` points at the workspace that contains it.

One command builds both cores:

.. code-block:: console

   west build -b an54lvp15/nrf54l15/cpuapp -p --sysbuild -- -DBOARD_ROOT=<workspace>

No ``nordic-flpr`` snippet on the line, and no separate FLPR build. ``west flash`` writes the single image. In nRF Connect for VS Code the same is one build configuration with the ``cpuapp`` target and sysbuild turned on.

Repository layout
-----------------

.. code-block:: none

   .
   ├── CMakeLists.txt        application core build, embeds the FLPR image
   ├── Kconfig
   ├── Kconfig.sysbuild
   ├── prj.conf              application core config, VPR launcher off
   ├── sysbuild.cmake        adds the FLPR as a sysbuild image
   ├── sysbuild.conf
   ├── VERSION
   ├── boards
   │   ├── an54lvp15_nrf54l15_cpuapp.overlay   SRAM split, FLPR region, IPC, buttons
   │   └── an54lvp15_nrf54l15_cpuflpr.overlay
   ├── scripts
   │   └── bin_to_header.py  FLPR zephyr.bin into a C array
   ├── src                   application core
   │   ├── main.c            starts the FLPR, then Bluetooth, LIN, buttons
   │   ├── ble/              Bluetooth peripheral and NUS
   │   ├── btn/              button polling and debounce
   │   ├── lin/              LIN responder
   │   ├── rgb/              LED command side on the M33
   │   ├── comm/             shared message definitions
   │   ├── ipc/              IPC setup
   │   └── flpr/             starts and stops the coprocessor
   └── flpr                  coprocessor image, RISC-V
       ├── CMakeLists.txt
       ├── prj.conf
       ├── boards
       │   └── an54lvp15_nrf54l15_cpuflpr.overlay
       └── src
           ├── main.c        WS2812 bit-bang
           ├── comm/
           └── ipc/

Status
------

Running today: the sysbuild build for the custom board, the FLPR embedded and launched from the application, Bluetooth with NUS and persistent bonding, the LIN responder, button input, and the RGB chain driven by the FLPR over IPC. The FLPR image is about 27 KB and uses roughly 40 KB of its 96 KB window.

Next is MCUboot and firmware update over Bluetooth. The single-image layout is already set up for it.

Credit
------

Forked from Nordic's ``peripheral_uart`` Bluetooth sample. The FLPR build and launch follow `vidarbe/ncs_hello_world_with_flpr <https://github.com/vidarbe/ncs_hello_world_with_flpr>`__. For working with the FLPR in more depth, `ChrisKurz/nRF54L_RISC-V <https://github.com/ChrisKurz/nRF54L_RISC-V>`__ has step-by-step sessions on running and building RISC-V code on the nRF54L series.

Licence
-------

Application sources are under Apache-2.0. Files kept from the SDK sample are under the Nordic 5-Clause licence.