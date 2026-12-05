/*
 *   Copyright (C) 2016,2017,2018,2024 by Jonathan Naylor G4KLX
 *
 *   This program is free software; you can redistribute it and/or modify
 *   it under the terms of the GNU General Public License as published by
 *   the Free Software Foundation; either version 2 of the License, or
 *   (at your option) any later version.
 *
 *   This program is distributed in the hope that it will be useful,
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *   GNU General Public License for more details.
 *
 *   You should have received a copy of the GNU General Public License
 *   along with this program; if not, write to the Free Software
 *   Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 */

#if !defined(DPMRDEFINES_H)
#define  DPMRDEFINES_H

// dPMR, ETSI TS 102 658. 4FSK at 2400 symbols/s, the same physical layer as
// NXDN 4800, so ten samples per symbol at 24 kHz.

const unsigned int DPMR_RADIO_SYMBOL_LENGTH = 10U;      // At 24 kHz sample rate

// Every frame is sent to and from the host with its frame sync included.

// Header (message) frame, clause 4.2.2.1: FS1 (48) + MI0 (120) + CC (24) + MI1 (120).
// On air it is preceded by at least 72 bits of preamble, which the modem adds.
const unsigned int DPMR_HEADER_FRAME_LENGTH_BITS    = 312U;
const unsigned int DPMR_HEADER_FRAME_LENGTH_BYTES   = DPMR_HEADER_FRAME_LENGTH_BITS / 8U;
const unsigned int DPMR_HEADER_FRAME_LENGTH_SYMBOLS = DPMR_HEADER_FRAME_LENGTH_BITS / 2U;

// Payload frame, clause 4.2.2.2: FS2 or CC (24) + CCH (72) + 4 x TCH (72).
const unsigned int DPMR_DATA_FRAME_LENGTH_BITS    = 384U;
const unsigned int DPMR_DATA_FRAME_LENGTH_BYTES   = DPMR_DATA_FRAME_LENGTH_BITS / 8U;
const unsigned int DPMR_DATA_FRAME_LENGTH_SYMBOLS = DPMR_DATA_FRAME_LENGTH_BITS / 2U;
const unsigned int DPMR_DATA_FRAME_LENGTH_SAMPLES = DPMR_DATA_FRAME_LENGTH_SYMBOLS * DPMR_RADIO_SYMBOL_LENGTH;

// End frame, clause 4.2.2.4: FS3 (24) + END (72).
const unsigned int DPMR_END_FRAME_LENGTH_BITS    = 96U;
const unsigned int DPMR_END_FRAME_LENGTH_BYTES   = DPMR_END_FRAME_LENGTH_BITS / 8U;
const unsigned int DPMR_END_FRAME_LENGTH_SYMBOLS = DPMR_END_FRAME_LENGTH_BITS / 2U;

// Preamble, clause 6.1.6: at least 72 bits of 5F, longer ones keep the 5F pattern.
const uint8_t      DPMR_PREAMBLE_BYTE         = 0x5FU;
const unsigned int DPMR_PREAMBLE_LENGTH_BYTES = 9U;

const unsigned int DPMR_FS1_LENGTH_BITS    = 48U;
const unsigned int DPMR_FS1_LENGTH_SYMBOLS = DPMR_FS1_LENGTH_BITS / 2U;
const unsigned int DPMR_FS1_LENGTH_BYTES   = DPMR_FS1_LENGTH_BITS / 8U;

const unsigned int DPMR_FS2_LENGTH_BITS    = 24U;
const unsigned int DPMR_FS2_LENGTH_SYMBOLS = DPMR_FS2_LENGTH_BITS / 2U;
const unsigned int DPMR_FS2_LENGTH_BYTES   = DPMR_FS2_LENGTH_BITS / 8U;

const unsigned int DPMR_FS3_LENGTH_BITS    = 24U;
const unsigned int DPMR_FS3_LENGTH_SYMBOLS = DPMR_FS3_LENGTH_BITS / 2U;
const unsigned int DPMR_FS3_LENGTH_BYTES   = DPMR_FS3_LENGTH_BITS / 8U;

// Frame syncs, clause 6.1. All of them use only the outer (+3/-3) symbols.
const uint8_t DPMR_FS1_BYTES[] = {0x57U, 0xFFU, 0x5FU, 0x75U, 0xD5U, 0x77U};
const uint8_t DPMR_FS2_BYTES[] = {0x5FU, 0xF7U, 0x7DU};
const uint8_t DPMR_FS3_BYTES[] = {0x7DU, 0xDFU, 0xF5U};

// The symbol values, and one bit per symbol set where the symbol is positive,
// the convention of NXDNDefines.h. The receive path inverts, so a positive
// symbol arrives as a negative sample.

// FS1
// 5     7      F     F      5     F      7     5      D     5      7     7
// 01 01 01 11  11 11 11 11  01 01 11 11  01 11 01 01  11 01 01 01  01 11 01 11
// +3 +3 +3 -3  -3 -3 -3 -3  +3 +3 -3 -3  +3 -3 +3 +3  -3 +3 +3 +3  +3 -3 +3 -3
const int8_t   DPMR_FS1_SYMBOLS_VALUES[] = {+3, +3, +3, -3, -3, -3, -3, -3, +3, +3, -3, -3, +3, -3, +3, +3, -3, +3, +3, +3, +3, -3, +3, -3};
const uint32_t DPMR_FS1_SYMBOLS          = 0x00E0CB7AU;
const uint32_t DPMR_FS1_SYMBOLS_MASK     = 0x00FFFFFFU;

// FS2
// 5     F      F     7      7     D
// 01 01 11 11  11 11 01 11  01 11 11 01
// +3 +3 -3 -3  -3 -3 +3 -3  +3 -3 -3 +3
const int8_t   DPMR_FS2_SYMBOLS_VALUES[] = {+3, +3, -3, -3, -3, -3, +3, -3, +3, -3, -3, +3};
const uint32_t DPMR_FS2_SYMBOLS          = 0x00000C29U;
const uint32_t DPMR_FS2_SYMBOLS_MASK     = 0x00000FFFU;

// FS3
// 7     D      D     F      F     5
// 01 11 11 01  11 01 11 11  11 11 01 01
// +3 -3 -3 +3  -3 +3 -3 -3  -3 -3 +3 +3
const int8_t   DPMR_FS3_SYMBOLS_VALUES[] = {+3, -3, -3, +3, -3, +3, -3, -3, -3, -3, +3, +3};
const uint32_t DPMR_FS3_SYMBOLS          = 0x00000943U;
const uint32_t DPMR_FS3_SYMBOLS_MASK     = 0x00000FFFU;

// FS4 (FD 55 F5 DF 7F DD), the packet data header sync, is FS1 with every
// symbol inverted. Packet data (type 3) uses its own framing, clause 9, and
// is not handled by the modem.

#endif
