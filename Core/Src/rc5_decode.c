/**
  ******************************************************************************
  * @file    rc5_decode.c
  * @brief   RC5 Manchester decoder for STM32C071RB (TIM2 PWM Input Mode)
  *
  * How it works:
  *   TIM2 is configured in PWM Input mode on PA0 (TSOP4838 output):
  *     - CH1 (falling edge, direct)   → CCR1 = full period (T or 2T)
  *     - CH2 (rising edge,  indirect) → CCR2 = burst duration (T or 2T)
  *     - Slave reset mode on TI1FP1   → counter resets on every falling edge
  *     - Update (overflow) event      → frame timeout → RC5_ResetPacket()
  *
  *   In HAL_TIM_IC_CaptureCallback:
  *     - CHANNEL_2 fires on rising edge  → RC5_DataSampling(CCR2, 1)
  *     - CHANNEL_1 fires on falling edge → RC5_DataSampling(CCR1, 0)
  *
  *   In HAL_TIM_PeriodElapsedCallback:
  *     - RC5_ResetPacket()
  *
  * Timing: PSC=47, CLK=48 MHz → 1 tick = 1 µs (thresholds in µs == ticks).
  ******************************************************************************
  */

#include "rc5_decode.h"

/* --------------------------------------------------------------------------
 * Private constants
 * -------------------------------------------------------------------------- */

#define RC5_1T_TIME              ((uint8_t)0x00)
#define RC5_2T_TIME              ((uint8_t)0x01)
#define RC5_3T_TIME              ((uint8_t)0x02)
#define RC5_WRONG_TIME           ((uint8_t)0xFF)
#define RC5_PACKET_STATUS_EMPTY  ((uint8_t)(1 << 0))
#define RC5_PACKET_IGNORE_3T     ((uint8_t)(1 << 1))

/* Pre-computed timing windows (ticks = µs at 1 MHz timer clock) */
static const uint32_t RC5MinT  = RC5_T_US - RC5_T_TOLERANCE_US;           /* 600 */
static const uint32_t RC5MaxT  = RC5_T_US + RC5_T_TOLERANCE_US;           /* 1200 */
static const uint32_t RC5Min2T = (2u * RC5_T_US) - RC5_T_TOLERANCE_US;   /* 1500 */
static const uint32_t RC5Max2T = (2u * RC5_T_US) + RC5_T_TOLERANCE_US;   /* 2100 */
static const uint32_t RC5Min3T = (3u * RC5_T_US) - RC5_T_TOLERANCE_US;   /* 2400 */
static const uint32_t RC5Max3T = (3u * RC5_T_US) + RC5_T_TOLERANCE_US;   /* 3000 */

/* --------------------------------------------------------------------------
 * Manchester logic tables
 * -------------------------------------------------------------------------- */

/* Rising edge: rows = lastBit (ZER/ONE), cols = pulse type (1T/2T) */
static const RC5_lastBit_t RC5_logicTableRisingEdge[2][2] =
{
  { RC5_ZER, RC5_ONE },   /* lastBit = ZER */
  { RC5_NAN, RC5_ZER },   /* lastBit = ONE */
};

/* Falling edge: rows = lastBit (ZER/ONE), cols = pulse type (1T/2T)
 * Fall carries the HIGH/silence duration (= CCR1 - CCR2).
 *   lastBit=ONE, 1T silence → still inside '1' bit, write ONE
 *   lastBit=ONE, 2T silence → '1'→'0' merge, write ZER
 *   lastBit=ZER, 1T silence → NAN (burst about to start, no new bit yet)
 *   lastBit=ZER, 2T silence → '0'→'1' merge, write ONE */
static const RC5_lastBit_t RC5_logicTableFallingEdge[2][2] =
{
  { RC5_NAN, RC5_ONE },   /* lastBit = ZER */
  { RC5_ONE, RC5_ZER },   /* lastBit = ONE */
};

/* --------------------------------------------------------------------------
 * Module state
 * -------------------------------------------------------------------------- */

volatile StatusYesOrNo_t RC5FrameReceived = NO;
static volatile RC5_Packet_t RC5TmpPacket;
RC5_Frame_t RC5_FRAME;

/* --------------------------------------------------------------------------
 * Private helpers
 * -------------------------------------------------------------------------- */

static uint8_t RC5_GetPulseLength(uint32_t pulseLength)
{
  if (pulseLength > RC5MinT && pulseLength < RC5MaxT)
    return RC5_1T_TIME;
  if (pulseLength > RC5Min2T && pulseLength < RC5Max2T)
    return RC5_2T_TIME;
  if (pulseLength > RC5Min3T && pulseLength < RC5Max3T)
    return RC5_3T_TIME;
  return RC5_WRONG_TIME;
}

static void RC5_WriteBit(uint8_t bitVal)
{
  if (bitVal == RC5_ONE)
    bitVal = 1;
  else if (bitVal == RC5_ZER)
    bitVal = 0;
  else
  {
    RC5_ResetPacket();
    return;
  }

  RC5TmpPacket.data |= bitVal;

  if (RC5TmpPacket.bitCount != 0)
  {
    RC5TmpPacket.data = RC5TmpPacket.data << 1;
    RC5TmpPacket.bitCount--;
  }
  else
  {
    RC5FrameReceived = YES;
  }
}

static void RC5_modifyLastBit(RC5_lastBit_t bit)
{
  if (bit != RC5_NAN)
  {
    if (RC5TmpPacket.lastBit != RC5_INV)
    {
      RC5TmpPacket.lastBit = bit;
      RC5_WriteBit(RC5TmpPacket.lastBit);
    }
    else
    {
      RC5_ResetPacket();
    }
  }
}

/* --------------------------------------------------------------------------
 * Public functions
 * -------------------------------------------------------------------------- */

/**
  * @brief  Reset the RC5 packet to its initial (empty) state.
  */
void RC5_ResetPacket(void)
{
  RC5TmpPacket.data     = 0;
  RC5TmpPacket.bitCount = RC5_PACKET_BIT_COUNT - 1;
  RC5TmpPacket.lastBit  = RC5_ONE;
  RC5TmpPacket.status   = RC5_PACKET_STATUS_EMPTY;
}

/**
  * @brief  Process one edge event. Call from HAL_TIM_IC_CaptureCallback.
  * @param  rawPulseLength  Timer ticks since last same-polarity edge.
  *                         At 1 MHz this equals microseconds.
  * @param  edge            1 = rising edge (CCR2),  0 = falling edge (CCR1)
  */
void RC5_DataSampling(uint32_t rawPulseLength, uint32_t edge)
{
  uint8_t pulse = RC5_GetPulseLength(rawPulseLength);
  RC5_lastBit_t tmp_bit;

  if (edge == 1)  /* Rising edge */
  {
    if (pulse <= RC5_2T_TIME)
    {
      if (RC5TmpPacket.lastBit == RC5_ZER && pulse == RC5_2T_TIME)
      {
        /* 0->1 produces a 3T gap between falling edges (due to reset on fall).
           The intermediate Rising edge (2T) signals '1'.
           The subsequent Falling edge (3T) is just boundary, so ignore it. */
        RC5TmpPacket.status |= RC5_PACKET_IGNORE_3T;
      }

      tmp_bit = RC5_logicTableRisingEdge[RC5TmpPacket.lastBit][pulse];
      RC5_modifyLastBit(tmp_bit);
    }
    else
    {
      RC5_ResetPacket();
    }
  }
  else  /* Falling edge */
  {
    if (RC5TmpPacket.status & RC5_PACKET_STATUS_EMPTY)
    {
      /* First falling edge — start of frame, skip decode this time */
      RC5TmpPacket.status &= (uint8_t)~RC5_PACKET_STATUS_EMPTY;
    }
    else
    {
      if (RC5TmpPacket.status & RC5_PACKET_IGNORE_3T)
      {
        if (pulse == RC5_3T_TIME)
        {
          /* Consumed the ignored 3T fall */
          RC5TmpPacket.status &= (uint8_t)~RC5_PACKET_IGNORE_3T;
          return;
        }
        else
        {
          /* Unexpected pulse length when expecting 3T fallback? Reset. */
          RC5_ResetPacket();
          return;
        }
      }

      if (pulse <= RC5_2T_TIME)
      {
        tmp_bit = RC5_logicTableFallingEdge[RC5TmpPacket.lastBit][pulse];
        RC5_modifyLastBit(tmp_bit);
      }
      else if (pulse == RC5_3T_TIME)
      {
        /* 1->0 and 0->1 produce 3T gap between falling edges (due to reset on fall) */
        if (RC5TmpPacket.lastBit == RC5_ONE)
        {
          RC5_modifyLastBit(RC5_ZER);
        }
        else if (RC5TmpPacket.lastBit == RC5_ZER)
        {
          RC5_modifyLastBit(RC5_ONE);
        }
        else
        {
          RC5_ResetPacket();
        }
      }
      else
      {
        RC5_ResetPacket();
      }
    }
  }
}

/**
  * @brief  Unpack a completed RC5 frame. Call from the main loop when
  *         RC5FrameReceived == YES.
  * @param  pFrame  Pointer to frame struct to fill.
  */
void RC5_Decode(RC5_Frame_t *pFrame)
{
  if (RC5FrameReceived == NO)
    return;

  pFrame->FieldBit  = (RC5TmpPacket.data >> 12) & 0x1;
  pFrame->ToggleBit = (RC5TmpPacket.data >> 11) & 0x1;
  pFrame->Address   = (RC5TmpPacket.data >>  6) & 0x1F;
  pFrame->Command   = (uint8_t)(RC5TmpPacket.data & 0x3F);

  /* Extended RC5: if field bit is 0, command range is 64–127 */
  if (pFrame->FieldBit == 0)
    pFrame->Command |= (1 << 6);

  RC5FrameReceived = NO;
  RC5_ResetPacket();
}
