/**
  ******************************************************************************
  * @file    rc5_decode.h
  * @brief   RC5 infrared decoder for STM32C071RB (TIM2 PWM Input Mode)
  *
  * Timing thresholds are defined here — change RC5_T_US and RC5_T_TOLERANCE_US
  * if your remote or clock differs.
  ******************************************************************************
  */

#ifndef __RC5_DECODE_H
#define __RC5_DECODE_H

#include <stdint.h>

/* --------------------------------------------------------------------------
 * Timing configuration  (all values in microseconds = timer ticks at 1 MHz)
 * -------------------------------------------------------------------------- */

/** Half bit period T = 889 µs nominal. Range: 640–1140 µs per RC5 spec. */
#define RC5_T_US                 ((uint32_t)900)

/** Tolerance around T and 2T. Increase for noisy/slow remotes. */
#define RC5_T_TOLERANCE_US       ((uint32_t)300)

/** Timeout: timer ARR must stay > 2T_max (~2220 µs) to avoid false resets.
 *  Keep in sync with TIM2 ARR set in CubeMX (currently 3700). */
#define RC5_TIME_OUT_US          ((uint32_t)3600)

/** Total RC5 bits per frame (S1 S2 Toggle 5×Addr 6×Cmd = 13 bits). */
#define RC5_PACKET_BIT_COUNT     ((uint8_t)13)

/* --------------------------------------------------------------------------
 * Types
 * -------------------------------------------------------------------------- */

typedef enum { NO = 0, YES = !NO } StatusYesOrNo_t;

typedef struct
{
  uint8_t FieldBit;   /*!< Field bit (S1)    */
  uint8_t ToggleBit;  /*!< Toggle bit        */
  uint8_t Address;    /*!< 5-bit address     */
  uint8_t Command;    /*!< 7-bit command     */
} RC5_Frame_t;

typedef struct
{
  volatile uint16_t data;
  volatile uint8_t  status;
  volatile uint8_t  lastBit;
  volatile uint8_t  bitCount;
} RC5_Packet_t;

typedef enum
{
  RC5_ZER = 0,
  RC5_ONE,
  RC5_NAN,
  RC5_INV
} RC5_lastBit_t;

/* --------------------------------------------------------------------------
 * Exported variables (defined in rc5_decode.c)
 * -------------------------------------------------------------------------- */

extern volatile StatusYesOrNo_t RC5FrameReceived;
extern RC5_Frame_t               RC5_FRAME;

/* --------------------------------------------------------------------------
 * Public functions
 * -------------------------------------------------------------------------- */

void RC5_ResetPacket(void);
void RC5_DataSampling(uint32_t rawPulseLength, uint32_t edge);
void RC5_Decode(RC5_Frame_t *pFrame);

#endif /* __RC5_DECODE_H */
