/*
 *  pk_layout.h - where the NewWorld kernel records are in guest memory
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#ifndef PK_LAYOUT_H
#define PK_LAYOUT_H

#include <stdint.h>

// Fixed addresses, as ConfigInfo of the 9.1-9.2.2 ROMs names them
const uint32_t PK_KDP = 0x68ffe000;				// KernelData (ConfigInfo+0xa0)
const uint32_t PK_EDP = 0x68fff000;				// EmulatorData (ConfigInfo+0xa4)
const uint32_t PK_IRP = 0x5fffe000;				// InfoRecord page (ConfigInfo+0x9c)
const uint32_t PK_ECB = PK_EDP + 0x100;			// emulator context block (ConfigInfo+0x78)

// KernelData (NKPublic.a field names)
const uint32_t PK_KDP_POST_INT_MASK = PK_KDP + 0x674;	// PostIntMaskInit: the CR bits of a posted interrupt
const uint32_t PK_KDP_CLEAR_INT_MASK = PK_KDP + 0x678;	// ClearIntMaskInit
const uint32_t PK_KDP_EMU_IPL = PK_KDP + 0x67c;			// PA_EmulatorIplValue: where the posted level goes

// Emulator context block: software interrupts (MPSetSWIEvent)
const uint32_t PK_ECB_SWI_TABLE = PK_ECB + 0xc8;	// EDP offset of the per-level table, 0 for none
const uint32_t PK_ECB_SWI = PK_ECB + 0xd0;			// the posted event group, or the highest posted level

#endif
