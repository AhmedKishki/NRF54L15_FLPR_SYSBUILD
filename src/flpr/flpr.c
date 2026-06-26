/*
 * Copyright (c) 2026 mycompany
 * SPDX-License-Identifier: Apache-2.0
 *
 * flpr.c — bring the FLPR coprocessor up from the application core.
 *
 * Copies the embedded FLPR image into the SRAM region described by the
 * cpuflpr_sram_code_data devicetree node, grants the VPR peripheral secure
 * access, points the VPR program counter at the image, and runs it. The blob
 * comes from flpr_firmware.h, generated at build time from the FLPR sysbuild
 * image by scripts/bin_to_header.py.
 *
 * Replaces the automatic VPR launcher (CONFIG_NORDIC_VPR_LAUNCHER=n): main()
 * calls flpr_start() once, before IPC, and the FLPR then runs continuously.
 */

#include <zephyr/kernel.h>
#include <string.h>

#include <hal/nrf_vpr.h>
#include <hal/nrf_spu.h>
#include <ram_pwrdn.h>

#include <zephyr/logging/log.h>

#include "flpr_firmware.h"
#include "flpr.h"

#define LOG_MODULE_NAME flpr
LOG_MODULE_REGISTER(LOG_MODULE_NAME, LOG_LEVEL_INF);

#if DT_NODE_EXISTS(DT_NODELABEL(cpuflpr_sram_code_data))
#define FLPR_SRAM_ADDR (DT_REG_ADDR(DT_NODELABEL(cpuflpr_sram_code_data)))
#else
#error "DT node cpuflpr_sram_code_data not defined in the cpuapp board overlay."
#endif

void flpr_start(void)
{
	/* The FLPR SRAM region may be powered down to save idle current. */
	power_up_ram(FLPR_SRAM_ADDR, FLPR_SRAM_ADDR + FLPR_FIRMWARE_SIZE);

	LOG_INF("copying %u bytes of FLPR firmware to SRAM @ 0x%08x",
		(unsigned int)FLPR_FIRMWARE_SIZE, (unsigned int)FLPR_SRAM_ADDR);

	memcpy((uint8_t *)FLPR_SRAM_ADDR, flpr_firmware, FLPR_FIRMWARE_SIZE);

	/* Let the (secure) app configure and run the VPR peripheral. */
	nrf_spu_periph_perm_secattr_set(NRF_SPU00,
		nrf_address_slave_get((uint32_t)NRF_VPR00), true);

	nrf_vpr_initpc_set(NRF_VPR00, FLPR_SRAM_ADDR);
	nrf_vpr_cpurun_set(NRF_VPR00, true);

	LOG_INF("FLPR started");
}

void flpr_stop(void)
{
	/* Stop the VPR. */
	nrf_vpr_cpurun_set(NRF_VPR00, false);

	/* Reset the FLPR core. */
	nrf_vpr_debugif_dmcontrol_mask_set(NRF_VPR00,
		(VPR_DEBUGIF_DMCONTROL_NDMRESET_Active << VPR_DEBUGIF_DMCONTROL_NDMRESET_Pos |
		 VPR_DEBUGIF_DMCONTROL_DMACTIVE_Enabled << VPR_DEBUGIF_DMCONTROL_DMACTIVE_Pos));
	nrf_vpr_debugif_dmcontrol_mask_set(NRF_VPR00,
		(VPR_DEBUGIF_DMCONTROL_NDMRESET_Inactive << VPR_DEBUGIF_DMCONTROL_NDMRESET_Pos |
		 VPR_DEBUGIF_DMCONTROL_DMACTIVE_Disabled << VPR_DEBUGIF_DMCONTROL_DMACTIVE_Pos));

	/* Power the region back down. */
	power_down_ram(FLPR_SRAM_ADDR, FLPR_SRAM_ADDR + FLPR_FIRMWARE_SIZE);
}