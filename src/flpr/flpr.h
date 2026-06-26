/*
 * Copyright (c) 2026 mycompany
 * SPDX-License-Identifier: Apache-2.0
 *
 * flpr.h — start and stop the FLPR (RISC-V VPR) coprocessor from the app.
 *
 * The FLPR firmware is built as a separate sysbuild image, embedded into this
 * app as a byte array (flpr_firmware.h, generated at build time), copied into
 * FLPR SRAM, and the VPR core started. CONFIG_NORDIC_VPR_LAUNCHER is off, so
 * this replaces the automatic launcher: main() decides when the FLPR comes up.
 */

#ifndef FLPR_H_
#define FLPR_H_

/** Copy the embedded FLPR image into its SRAM region and start the VPR. */
void flpr_start(void);

/** Stop the VPR and power down its SRAM. Not called during normal run. */
void flpr_stop(void);

#endif /* FLPR_H_ */