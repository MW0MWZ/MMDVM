/*
 *   Copyright (C) 2009-2018,2020,2024 by Jonathan Naylor G4KLX
 *   Copyright (C) 2017 by Andy Uribe CA6JAU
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

#include "Config.h"

#if defined(MODE_DPMR)

#include "Globals.h"
#include "DPMRTX.h"

#include "DPMRDefines.h"

// Generated using rcosdesign(0.2, 8, 10, 'sqrt') in MATLAB, as for NXDN.
// ETSI TS 102 658 clause 14.2.2.2: square root raised cosine, alpha 0.2.
static q15_t RRC_0_2_FILTER[] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 850, 592, 219, -234, -720, -1179, -1548, -1769, -1795, -1597, -1172,
                                 -544, 237, 1092, 1927, 2637, 3120, 3286, 3073, 2454, 1447, 116, -1431, -3043, -4544, -5739, -6442,
                                 -6483, -5735, -4121, -1633, 1669, 5651, 10118, 14822, 19484, 23810, 27520, 30367, 32156, 32767,
                                 32156, 30367, 27520, 23810, 19484, 14822, 10118, 5651, 1669, -1633, -4121, -5735, -6483, -6442,
                                 -5739, -4544, -3043, -1431, 116, 1447, 2454, 3073, 3286, 3120, 2637, 1927, 1092, 237, -544, -1172,
                                 -1597, -1795, -1769, -1548, -1179, -720, -234, 219, 592, 850}; // numTaps = 90, L = 10
const uint16_t RRC_0_2_FILTER_PHASE_LEN = 9U; // phaseLength = numTaps/L

#if defined(USE_DPMR_TX_SINC)
// The NXDN transmit shaping. The receiver in clause 14.2.2.2 has an
// inverse sinc after its root raised cosine, which this matches.
static q15_t DPMR_SINC_FILTER[] = {572, -1003, -253, 254, 740, 1290, 1902, 2527, 3090, 3517, 3747, 3747, 3517, 3090, 2527, 1902,
                                   1290, 740, 254, -253, -1003, 572};
const uint16_t DPMR_SINC_FILTER_LEN = 22U;
#endif

// The same levels, and so the same deviation, as NXDN: +/-1050 Hz and
// +/-350 Hz, clause 14.2.2.1
const q15_t DPMR_LEVELA =  735;
const q15_t DPMR_LEVELB =  245;
const q15_t DPMR_LEVELC = -245;
const q15_t DPMR_LEVELD = -735;

// Each queued frame is a length byte and that many bytes, the longest
// being a header with its preamble or a payload frame
const uint16_t MAX_QUEUED_FRAME = DPMR_DATA_FRAME_LENGTH_BYTES + 1U;

// The transmit filters delay the signal by about five and a half symbols, so
// when the queue runs dry this much silence (in units of four symbols) is
// sent to get the last symbols of the last frame out of them.
const uint8_t FLUSH_LENGTH = 3U;

CDPMRTX::CDPMRTX() :
m_buffer(TX_BUFFER_LEN),
m_modFilter(),
m_modState(),
#if defined(USE_DPMR_TX_SINC)
m_sincFilter(),
m_sincState(),
#endif
m_poBuffer(),
m_poLen(0U),
m_poPtr(0U),
m_flush(0U),
m_txDelay(240U),     // 200ms
m_txHang(3000U),     // 5s
m_txCount(0U)
{
  ::memset(m_modState, 0x00U, 16U * sizeof(q15_t));

  m_modFilter.L           = DPMR_RADIO_SYMBOL_LENGTH;
  m_modFilter.phaseLength = RRC_0_2_FILTER_PHASE_LEN;
  m_modFilter.pCoeffs     = RRC_0_2_FILTER;
  m_modFilter.pState      = m_modState;

#if defined(USE_DPMR_TX_SINC)
  ::memset(m_sincState, 0x00U, 70U * sizeof(q15_t));

  m_sincFilter.numTaps = DPMR_SINC_FILTER_LEN;
  m_sincFilter.pState  = m_sincState;
  m_sincFilter.pCoeffs = DPMR_SINC_FILTER;
#endif
}

void CDPMRTX::process()
{
  if (m_poLen == 0U && m_buffer.getData() > 0U) {
    if (!m_tx) {
      // The TX delay is sent as preamble, which may be any length (clause 6.1.6)
      for (uint16_t i = 0U; i < m_txDelay; i++)
        m_poBuffer[m_poLen++] = DPMR_PREAMBLE_BYTE;
    } else {
      uint8_t length = 0U;
      m_buffer.get(length);
      m_flush = 0U;
      for (uint8_t i = 0U; i < length; i++) {
        uint8_t c = 0U;
        m_buffer.get(c);
        m_poBuffer[m_poLen++] = c;
      }
    }

    m_poPtr = 0U;
  }

  if (m_poLen > 0U) {
    uint16_t space = io.getSpace();

    while (space > (4U * DPMR_RADIO_SYMBOL_LENGTH)) {
      uint8_t c = m_poBuffer[m_poPtr++];
      writeByte(c);

      space -= 4U * DPMR_RADIO_SYMBOL_LENGTH;
      if (m_duplex)
        m_txCount = m_txHang;

      if (m_poPtr >= m_poLen) {
        m_poPtr = 0U;
        m_poLen = 0U;

        if (m_buffer.getData() == 0U)
          m_flush = FLUSH_LENGTH;

        return;
      }
    }
  } else if (m_flush > 0U) {
    uint16_t space = io.getSpace();

    while (space > (4U * DPMR_RADIO_SYMBOL_LENGTH)) {
      writeSilence();

      space -= 4U * DPMR_RADIO_SYMBOL_LENGTH;
      m_flush--;

      if (m_flush == 0U)
        return;
    }
  } else if (m_txCount > 0U) {
    // Transmit silence until the hang timer has expired.
    uint16_t space = io.getSpace();

    while (space > (4U * DPMR_RADIO_SYMBOL_LENGTH)) {
      writeSilence();

      space -= 4U * DPMR_RADIO_SYMBOL_LENGTH;
      m_txCount--;

      if (m_txCount == 0U)
        return;
    }
  }
}

// The host sends a flag byte and then the frame, sync included, as the
// receiver sends it. Each header is a message frame in its own right and
// goes out behind 72 bits of preamble (clause 4.2.2.1).
uint8_t CDPMRTX::writeHeader(const uint8_t* data, uint16_t length)
{
  if (length != (DPMR_HEADER_FRAME_LENGTH_BYTES + 1U))
    return 4U;

  return queue(data + 1U, DPMR_HEADER_FRAME_LENGTH_BYTES, DPMR_PREAMBLE_LENGTH_BYTES);
}

uint8_t CDPMRTX::writeData(const uint8_t* data, uint16_t length)
{
  if (length != (DPMR_DATA_FRAME_LENGTH_BYTES + 1U))
    return 4U;

  return queue(data + 1U, DPMR_DATA_FRAME_LENGTH_BYTES, 0U);
}

uint8_t CDPMRTX::writeEOT(const uint8_t* data, uint16_t length)
{
  if (length != (DPMR_END_FRAME_LENGTH_BYTES + 1U))
    return 4U;

  return queue(data + 1U, DPMR_END_FRAME_LENGTH_BYTES, 0U);
}

uint8_t CDPMRTX::queue(const uint8_t* data, uint16_t length, uint8_t preambleBytes)
{
  uint16_t total = length + preambleBytes;

  if (m_buffer.getSpace() < (total + 1U))
    return 5U;

  m_buffer.put(uint8_t(total));

  for (uint8_t i = 0U; i < preambleBytes; i++)
    m_buffer.put(DPMR_PREAMBLE_BYTE);

  for (uint16_t i = 0U; i < length; i++)
    m_buffer.put(data[i]);

  return 0U;
}

void CDPMRTX::writeByte(uint8_t c)
{
  q15_t inBuffer[4U];
  q15_t intBuffer[DPMR_RADIO_SYMBOL_LENGTH * 4U];

  const uint8_t MASK = 0xC0U;

  for (uint8_t i = 0U; i < 4U; i++, c <<= 2) {
    switch (c & MASK) {
      case 0xC0U:
        inBuffer[i] = DPMR_LEVELA;
        break;
      case 0x80U:
        inBuffer[i] = DPMR_LEVELB;
        break;
      case 0x00U:
        inBuffer[i] = DPMR_LEVELC;
        break;
      default:
        inBuffer[i] = DPMR_LEVELD;
        break;
    }
  }

  ::arm_fir_interpolate_q15(&m_modFilter, inBuffer, intBuffer, 4U);

  writeSamples(intBuffer);
}

void CDPMRTX::writeSilence()
{
  q15_t inBuffer[4U] = {0, 0, 0, 0};
  q15_t intBuffer[DPMR_RADIO_SYMBOL_LENGTH * 4U];

  ::arm_fir_interpolate_q15(&m_modFilter, inBuffer, intBuffer, 4U);

  writeSamples(intBuffer);
}

void CDPMRTX::writeSamples(q15_t* intBuffer)
{
#if defined(USE_DPMR_TX_SINC)
  q15_t outBuffer[DPMR_RADIO_SYMBOL_LENGTH * 4U];

  ::arm_fir_fast_q15(&m_sincFilter, intBuffer, outBuffer, DPMR_RADIO_SYMBOL_LENGTH * 4U);

  io.write(STATE_DPMR, outBuffer, DPMR_RADIO_SYMBOL_LENGTH * 4U);
#else
  io.write(STATE_DPMR, intBuffer, DPMR_RADIO_SYMBOL_LENGTH * 4U);
#endif
}

void CDPMRTX::setTXDelay(uint8_t delay)
{
  m_txDelay = 300U + uint16_t(delay) * 6U;        // 500ms + tx delay

  if (m_txDelay > 1200U)
    m_txDelay = 1200U;
}

uint8_t CDPMRTX::getSpace() const
{
  return m_buffer.getSpace() / MAX_QUEUED_FRAME;
}

void CDPMRTX::setParams(uint8_t txHang)
{
  m_txHang = txHang * 600U;
}

#endif
