/*
 *   Copyright (C) 2009-2018,2020,2024 by Jonathan Naylor G4KLX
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
#include "DPMRRX.h"
#include "Utils.h"

// The receiver follows NXDNRX: a circular buffer of one payload frame, a
// cheap sign check on every sample, a full correlation and a hard decision
// on the sync bits when that passes. dPMR differs from NXDN in three ways:
//
// - A transmission starts with a header frame (FS1), followed by payload
//   frames, followed by a short end frame (FS3), ETSI TS 102 658 clause 4.2.
// - Payload frames 1 and 3 of each superframe start with FS2, frames 2 and 4
//   with the Channel Code instead, so there is a sync only every 160 ms.
// - Some Channel Codes are close to the syncs: CC 28 (7D 5F F5) is one bit
//   from FS3 and CC 3 (57 F7 75) is two bits from FS2. So FS2 and FS3 are
//   only looked for in the frames that carry FS2. An end frame always follows
//   a complete superframe (clause 11), so it starts where an FS2 would.
//
// The buffer is exactly one payload frame long, so the expected sync position
// is the same buffer index in every frame.

const q15_t SCALING_FACTOR = 18750;      // Q15(0.55)

// Sign errors allowed in the cheap check, out of 24 (FS1) or 12 (FS2, FS3) symbols
const uint8_t MAX_FS1_SYMBOLS_ERRS = 3U;
const uint8_t MAX_FS2_SYMBOLS_ERRS = 2U;

// Bit errors allowed in the hard decision on the sync
const uint8_t MAX_FS1_BIT_ERRS       = 2U;    // Out of 48
const uint8_t MAX_FS2_BIT_START_ERRS = 0U;    // Out of 24, late entry, searched for everywhere
const uint8_t MAX_FS2_BIT_RUN_ERRS   = 3U;    // Out of 24, only at the expected position
const uint8_t MAX_FS3_BIT_ERRS       = 2U;    // Out of 24, FS3 is six bits from FS2

// Payload frames without an FS2 before the lock is lost. FS2 arrives every
// other frame, so this is three missed FS2s.
const uint16_t MAX_LOST_FRAMES = 7U;

// After a header, the samples to the end of the FS2 of the first payload frame
const uint16_t POST_HEADER_SYNC = DPMR_FS2_LENGTH_SYMBOLS * DPMR_RADIO_SYMBOL_LENGTH;
// and how long to look for another header: 72 bits of preamble and the FS1, plus a margin
const uint16_t POST_HEADER_TIMEOUT = ((DPMR_PREAMBLE_LENGTH_BYTES * 4U) + DPMR_FS1_LENGTH_SYMBOLS) * DPMR_RADIO_SYMBOL_LENGTH + 20U;

const uint8_t BIT_MASK_TABLE[] = {0x80U, 0x40U, 0x20U, 0x10U, 0x08U, 0x04U, 0x02U, 0x01U};

#define WRITE_BIT1(p,i,b) p[(i)>>3] = (b) ? (p[(i)>>3] | BIT_MASK_TABLE[(i)&7]) : (p[(i)>>3] & ~BIT_MASK_TABLE[(i)&7])

const uint8_t NOAVEPTR = 99U;

const uint16_t NOENDPTR = 9999U;

CDPMRRX::CDPMRRX() :
m_state(DPMRRXS_NONE),
m_bitBuffer(),
m_buffer(),
m_bitPtr(0U),
m_dataPtr(0U),
m_startPtr(NOENDPTR),
m_endPtr(NOENDPTR),
m_fsPtr(NOENDPTR),
m_minFSPtr(NOENDPTR),
m_maxFSPtr(NOENDPTR),
m_syncType(DPMRSYNC_NONE),
m_maxCorr(0),
m_lostCount(0U),
m_countdown(0U),
m_postCount(0U),
m_fs2Slot(false),
m_frameSync(false),
m_centre(),
m_centreVal(0),
m_threshold(),
m_thresholdVal(0),
m_averagePtr(NOAVEPTR),
m_rssiAccum(0U),
m_rssiCount(0U)
{
}

void CDPMRRX::reset()
{
  m_state        = DPMRRXS_NONE;
  m_dataPtr      = 0U;
  m_bitPtr       = 0U;
  m_maxCorr      = 0;
  m_syncType     = DPMRSYNC_NONE;
  m_averagePtr   = NOAVEPTR;
  m_startPtr     = NOENDPTR;
  m_endPtr       = NOENDPTR;
  m_fsPtr        = NOENDPTR;
  m_minFSPtr     = NOENDPTR;
  m_maxFSPtr     = NOENDPTR;
  m_centreVal    = 0;
  m_thresholdVal = 0;
  m_lostCount    = 0U;
  m_countdown    = 0U;
  m_postCount    = 0U;
  m_fs2Slot      = false;
  m_frameSync    = false;
  m_rssiAccum    = 0U;
  m_rssiCount    = 0U;
}

void CDPMRRX::samples(const q15_t* samples, uint16_t* rssi, uint8_t length)
{
  for (uint8_t i = 0U; i < length; i++) {
    q15_t sample = samples[i];

    m_rssiAccum += rssi[i];
    m_rssiCount++;

    m_bitBuffer[m_bitPtr] <<= 1;
    if (sample < 0)
      m_bitBuffer[m_bitPtr] |= 0x01U;

    m_buffer[m_dataPtr] = sample;

    switch (m_state) {
    case DPMRRXS_HEADER:
      processHeader();
      break;
    case DPMRRXS_POSTHEADER:
      processPostHeader();
      break;
    case DPMRRXS_DATA:
      processData();
      break;
    case DPMRRXS_END:
      processEnd();
      break;
    default:
      processNone();
      break;
    }

    m_dataPtr++;
    if (m_dataPtr >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
      m_dataPtr = 0U;

    m_bitPtr++;
    if (m_bitPtr >= DPMR_RADIO_SYMBOL_LENGTH)
      m_bitPtr = 0U;
  }
}

void CDPMRRX::processNone()
{
  // Both are always run, the stronger correlation wins
  bool fs1 = correlate(DPMRSYNC_FS1, MAX_FS1_BIT_ERRS);
  bool fs2 = correlate(DPMRSYNC_FS2, MAX_FS2_BIT_START_ERRS);

  if (fs1 || fs2) {
    // On the first sync, start the countdown to the state change
    if (m_countdown == 0U) {
      m_rssiAccum = 0U;
      m_rssiCount = 0U;

      io.setDecode(true);
      io.setADCDetection(true);

      m_countdown = 5U;
    }
  }

  if (m_countdown > 0U)
    m_countdown--;

  if (m_countdown == 1U) {
    m_countdown = 0U;

    if (m_syncType == DPMRSYNC_FS1) {
      enterHeader();
    } else if (m_syncType == DPMRSYNC_FS2) {
      DEBUG4("DPMRRX: late entry on FS2 pos/centre/threshold", m_fsPtr, m_centreVal, m_thresholdVal);
      enterData();
    }
  }
}

void CDPMRRX::processHeader()
{
  if (m_dataPtr != m_endPtr)
    return;

  calculateLevels(m_startPtr, DPMR_HEADER_FRAME_LENGTH_SYMBOLS);

  DEBUG4("DPMRRX: header, FS1 pos/centre/threshold", m_fsPtr, m_centreVal, m_thresholdVal);

  uint8_t frame[DPMR_HEADER_FRAME_LENGTH_BYTES + 3U];
  samplesToBits(m_startPtr, DPMR_HEADER_FRAME_LENGTH_SYMBOLS, frame, 8U, m_centreVal, m_thresholdVal);
  frame[0U] = 0x01U;

  writeRSSI(DPMRSYNC_FS1, frame, DPMR_HEADER_FRAME_LENGTH_BYTES);

  // The next frame starts straight after the header. It is a payload frame
  // (FS2), an end frame (FS3), or another header behind its own preamble.
  m_state     = DPMRRXS_POSTHEADER;
  m_postCount = 0U;
  m_maxCorr   = 0;
  m_syncType  = DPMRSYNC_NONE;
}

void CDPMRRX::processPostHeader()
{
  m_postCount++;

  if (m_postCount >= (POST_HEADER_SYNC - 1U) && m_postCount <= (POST_HEADER_SYNC + 1U)) {
    correlate(DPMRSYNC_FS2, MAX_FS2_BIT_RUN_ERRS);
    correlate(DPMRSYNC_FS3, MAX_FS3_BIT_ERRS);

    if (m_postCount == (POST_HEADER_SYNC + 1U)) {
      if (m_syncType == DPMRSYNC_FS2) {
        enterData();
      } else if (m_syncType == DPMRSYNC_FS3) {
        enterEnd();
      } else {
        m_maxCorr  = 0;
        m_syncType = DPMRSYNC_NONE;
      }
    }

    return;
  }

  if (m_postCount > (POST_HEADER_SYNC + 1U)) {
    // A repeated header, or the next message frame, behind its own preamble
    if (correlate(DPMRSYNC_FS1, MAX_FS1_BIT_ERRS) && m_countdown == 0U)
      m_countdown = 5U;

    if (m_countdown > 0U)
      m_countdown--;

    if (m_countdown == 1U) {
      m_countdown = 0U;
      enterHeader();
      return;
    }
  }

  if (m_countdown == 0U && m_postCount > POST_HEADER_TIMEOUT) {
    DEBUG1("DPMRRX: nothing after the header");
    lost();
  }
}

void CDPMRRX::processData()
{
  if (m_fs2Slot && inWindow()) {
    correlate(DPMRSYNC_FS2, MAX_FS2_BIT_RUN_ERRS);
    correlate(DPMRSYNC_FS3, MAX_FS3_BIT_ERRS);

    if (m_dataPtr == m_maxFSPtr) {
      if (m_syncType == DPMRSYNC_FS3) {
        enterEnd();
        return;
      }

      if (m_syncType == DPMRSYNC_FS2) {
        m_lostCount = MAX_LOST_FRAMES;
        m_frameSync = true;
        m_endPtr    = wrap(m_startPtr + (DPMR_DATA_FRAME_LENGTH_SYMBOLS - 1U) * DPMR_RADIO_SYMBOL_LENGTH);
      }
    }
  }

  if (m_dataPtr != m_endPtr)
    return;

  calculateLevels(m_startPtr, DPMR_DATA_FRAME_LENGTH_SYMBOLS);

  uint8_t frame[DPMR_DATA_FRAME_LENGTH_BYTES + 3U];
  samplesToBits(m_startPtr, DPMR_DATA_FRAME_LENGTH_SYMBOLS, frame, 8U, m_centreVal, m_thresholdVal);

  // We've not seen an FS2 for too long, signal RXLOST and change to RX_NONE
  m_lostCount--;
  if (m_lostCount == 0U) {
    DEBUG1("DPMRRX: FS2 sync timed out, lost lock");
    lost();
    return;
  }

  frame[0U] = m_frameSync ? 0x01U : 0x00U;
  writeRSSI(DPMRSYNC_FS2, frame, DPMR_DATA_FRAME_LENGTH_BYTES);

  // Only move the window on a good sync
  if (m_frameSync)
    setWindow(m_fsPtr);

  m_frameSync = false;
  m_fs2Slot   = !m_fs2Slot;
  m_maxCorr   = 0;
  m_syncType  = DPMRSYNC_NONE;
}

void CDPMRRX::processEnd()
{
  if (m_dataPtr != m_endPtr)
    return;

  DEBUG4("DPMRRX: end, FS3 pos/centre/threshold", m_fsPtr, m_centreVal, m_thresholdVal);

  uint8_t frame[DPMR_END_FRAME_LENGTH_BYTES + 3U];
  samplesToBits(m_startPtr, DPMR_END_FRAME_LENGTH_SYMBOLS, frame, 8U, m_centreVal, m_thresholdVal);
  frame[0U] = 0x01U;

  writeRSSI(DPMRSYNC_FS3, frame, DPMR_END_FRAME_LENGTH_BYTES);

  io.setDecode(false);
  io.setADCDetection(false);

  enterNone();
}

void CDPMRRX::enterHeader()
{
  m_state  = DPMRRXS_HEADER;
  m_endPtr = wrap(m_startPtr + (DPMR_HEADER_FRAME_LENGTH_SYMBOLS - 1U) * DPMR_RADIO_SYMBOL_LENGTH);
}

void CDPMRRX::enterData()
{
  // The frame now being received carries FS2, the next one the Channel Code
  m_state     = DPMRRXS_DATA;
  m_lostCount = MAX_LOST_FRAMES;
  m_frameSync = true;
  m_fs2Slot   = true;
  m_endPtr    = wrap(m_startPtr + (DPMR_DATA_FRAME_LENGTH_SYMBOLS - 1U) * DPMR_RADIO_SYMBOL_LENGTH);

  setWindow(m_fsPtr);
}

void CDPMRRX::enterEnd()
{
  m_state  = DPMRRXS_END;
  m_endPtr = wrap(m_startPtr + (DPMR_END_FRAME_LENGTH_SYMBOLS - 1U) * DPMR_RADIO_SYMBOL_LENGTH);
}

void CDPMRRX::enterNone()
{
  m_state      = DPMRRXS_NONE;
  m_endPtr     = NOENDPTR;
  m_averagePtr = NOAVEPTR;
  m_countdown  = 0U;
  m_maxCorr    = 0;
  m_syncType   = DPMRSYNC_NONE;
  m_fs2Slot    = false;
  m_frameSync  = false;
}

void CDPMRRX::lost()
{
  io.setDecode(false);
  io.setADCDetection(false);

  serial.writeDPMRLost();

  enterNone();
}

bool CDPMRRX::correlate(DPMR_SYNC type, uint8_t maxBitErrs)
{
  const int8_t*  values;
  const uint8_t* bytes;
  uint32_t       symbols;
  uint32_t       mask;
  uint8_t        length;
  uint8_t        nBytes;
  uint8_t        maxSymbolErrs;

  switch (type) {
  case DPMRSYNC_FS1:
    values = DPMR_FS1_SYMBOLS_VALUES; bytes = DPMR_FS1_BYTES; symbols = DPMR_FS1_SYMBOLS; mask = DPMR_FS1_SYMBOLS_MASK;
    length = DPMR_FS1_LENGTH_SYMBOLS; nBytes = DPMR_FS1_LENGTH_BYTES; maxSymbolErrs = MAX_FS1_SYMBOLS_ERRS;
    break;
  case DPMRSYNC_FS2:
    values = DPMR_FS2_SYMBOLS_VALUES; bytes = DPMR_FS2_BYTES; symbols = DPMR_FS2_SYMBOLS; mask = DPMR_FS2_SYMBOLS_MASK;
    length = DPMR_FS2_LENGTH_SYMBOLS; nBytes = DPMR_FS2_LENGTH_BYTES; maxSymbolErrs = MAX_FS2_SYMBOLS_ERRS;
    break;
  case DPMRSYNC_FS3:
    values = DPMR_FS3_SYMBOLS_VALUES; bytes = DPMR_FS3_BYTES; symbols = DPMR_FS3_SYMBOLS; mask = DPMR_FS3_SYMBOLS_MASK;
    length = DPMR_FS3_LENGTH_SYMBOLS; nBytes = DPMR_FS3_LENGTH_BYTES; maxSymbolErrs = MAX_FS2_SYMBOLS_ERRS;
    break;
  default:
    return false;
  }

  if (countBits32((m_bitBuffer[m_bitPtr] & mask) ^ symbols) > maxSymbolErrs)
    return false;

  // The last symbol of the sync is the current sample
  uint16_t startPtr = wrap(m_dataPtr + DPMR_DATA_FRAME_LENGTH_SAMPLES - (length - 1U) * DPMR_RADIO_SYMBOL_LENGTH);

  q31_t corr = 0;
  q15_t min =  16000;
  q15_t max = -16000;

  uint16_t ptr = startPtr;
  for (uint8_t i = 0U; i < length; i++) {
    q15_t val = m_buffer[ptr];

    if (val > max)
      max = val;
    if (val < min)
      min = val;

    // The syncs only use the outer symbols, and the receive path inverts
    if (values[i] > 0)
      corr -= (val + val + val);
    else
      corr += (val + val + val);

    ptr += DPMR_RADIO_SYMBOL_LENGTH;
    if (ptr >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
      ptr -= DPMR_DATA_FRAME_LENGTH_SAMPLES;
  }

  if (corr <= m_maxCorr)
    return false;

  // Before the levels have been averaged over whole frames, take them from
  // the sync, which only has the outer symbols
  q15_t centre    = m_centreVal;
  q15_t threshold = m_thresholdVal;
  if (m_averagePtr == NOAVEPTR) {
    centre = (max + min) >> 1;

    q31_t v1 = (max - centre) * SCALING_FACTOR;
    threshold = q15_t(v1 >> 15);
  }

  uint8_t sync[DPMR_FS1_LENGTH_BYTES];
  samplesToBits(startPtr, length, sync, 0U, centre, threshold);

  uint8_t errs = 0U;
  for (uint8_t i = 0U; i < nBytes; i++)
    errs += countBits8(sync[i] ^ bytes[i]);

  if (errs > maxBitErrs)
    return false;

  m_maxCorr      = corr;
  m_syncType     = type;
  m_fsPtr        = m_dataPtr;
  m_startPtr     = startPtr;
  m_centreVal    = centre;
  m_thresholdVal = threshold;

  return true;
}

bool CDPMRRX::inWindow() const
{
  if (m_minFSPtr < m_maxFSPtr)
    return m_dataPtr >= m_minFSPtr && m_dataPtr <= m_maxFSPtr;
  else
    return m_dataPtr >= m_minFSPtr || m_dataPtr <= m_maxFSPtr;
}

void CDPMRRX::setWindow(uint16_t fsPtr)
{
  // One sample either side of where the sync ended last time
  m_minFSPtr = wrap(fsPtr + DPMR_DATA_FRAME_LENGTH_SAMPLES - 1U);
  m_maxFSPtr = wrap(fsPtr + 1U);
}

uint16_t CDPMRRX::wrap(uint32_t ptr) const
{
  while (ptr >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
    ptr -= DPMR_DATA_FRAME_LENGTH_SAMPLES;

  return uint16_t(ptr);
}

void CDPMRRX::calculateLevels(uint16_t start, uint16_t count)
{
  q15_t maxPos = -16000;
  q15_t minPos =  16000;
  q15_t maxNeg =  16000;
  q15_t minNeg = -16000;

  for (uint16_t i = 0U; i < count; i++) {
    q15_t sample = m_buffer[start];

    if (sample > 0) {
      if (sample > maxPos)
        maxPos = sample;
      if (sample < minPos)
        minPos = sample;
    } else {
      if (sample < maxNeg)
        maxNeg = sample;
      if (sample > minNeg)
        minNeg = sample;
    }

    start += DPMR_RADIO_SYMBOL_LENGTH;
    if (start >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
      start -= DPMR_DATA_FRAME_LENGTH_SAMPLES;
  }

  q15_t posThresh = (maxPos + minPos) >> 1;
  q15_t negThresh = (maxNeg + minNeg) >> 1;

  q15_t centre = (posThresh + negThresh) >> 1;

  q15_t threshold = posThresh - centre;

  DEBUG5("DPMRRX: pos/neg/centre/threshold", posThresh, negThresh, centre, threshold);

  if (m_averagePtr == NOAVEPTR) {
    for (uint8_t i = 0U; i < 16U; i++) {
      m_centre[i] = centre;
      m_threshold[i] = threshold;
    }

    m_averagePtr = 0U;
  } else {
    m_centre[m_averagePtr] = centre;
    m_threshold[m_averagePtr] = threshold;

    m_averagePtr++;
    if (m_averagePtr >= 16U)
      m_averagePtr = 0U;
  }

  m_centreVal = 0;
  m_thresholdVal = 0;

  for (uint8_t i = 0U; i < 16U; i++) {
    m_centreVal += m_centre[i];
    m_thresholdVal += m_threshold[i];
  }

  m_centreVal >>= 4;
  m_thresholdVal >>= 4;
}

void CDPMRRX::samplesToBits(uint16_t start, uint16_t count, uint8_t* buffer, uint16_t offset, q15_t centre, q15_t threshold)
{
  for (uint16_t i = 0U; i < count; i++) {
    q15_t sample = m_buffer[start] - centre;

    if (sample < -threshold) {
      WRITE_BIT1(buffer, offset, false);
      offset++;
      WRITE_BIT1(buffer, offset, true);
      offset++;
    } else if (sample < 0) {
      WRITE_BIT1(buffer, offset, false);
      offset++;
      WRITE_BIT1(buffer, offset, false);
      offset++;
    } else if (sample < threshold) {
      WRITE_BIT1(buffer, offset, true);
      offset++;
      WRITE_BIT1(buffer, offset, false);
      offset++;
    } else {
      WRITE_BIT1(buffer, offset, true);
      offset++;
      WRITE_BIT1(buffer, offset, true);
      offset++;
    }

    start += DPMR_RADIO_SYMBOL_LENGTH;
    if (start >= DPMR_DATA_FRAME_LENGTH_SAMPLES)
      start -= DPMR_DATA_FRAME_LENGTH_SAMPLES;
  }
}

// data[0] is the flag byte, data[1..length] the frame and, with RSSI, two more bytes
void CDPMRRX::writeRSSI(DPMR_SYNC type, uint8_t* data, uint8_t length)
{
  uint8_t total = length + 1U;

#if defined(SEND_RSSI_DATA)
  if (m_rssiCount > 0U) {
    uint16_t rssi = m_rssiAccum / m_rssiCount;

    data[length + 1U] = (rssi >> 8) & 0xFFU;
    data[length + 2U] = (rssi >> 0) & 0xFFU;

    total = length + 3U;
  }
#endif

  switch (type) {
  case DPMRSYNC_FS1:
    serial.writeDPMRHeader(data, total);
    break;
  case DPMRSYNC_FS3:
    serial.writeDPMREOT(data, total);
    break;
  default:
    serial.writeDPMRData(data, total);
    break;
  }

  m_rssiAccum = 0U;
  m_rssiCount = 0U;
}

#endif
