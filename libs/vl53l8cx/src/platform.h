#pragma once

#include <stdint.h>

#define VL53L8CX_NB_TARGET_PER_ZONE 1U
#define VL53L8CX_DISABLE_MOTION_INDICATOR
#define VL53L8CX_DISABLE_REFLECTANCE_PERCENT
#define VL53L8CX_DISABLE_NB_SPADS_ENABLED
#define VL53L8CX_DISABLE_AMBIENT_PER_SPAD

typedef struct {
    void *context;
    uint16_t address;
} VL53L8CX_Platform;

#ifdef __cplusplus
extern "C" {
#endif

uint8_t VL53L8CX_RdByte(VL53L8CX_Platform *, uint16_t, uint8_t *);
uint8_t VL53L8CX_RdMulti(VL53L8CX_Platform *, uint16_t, uint8_t *, uint32_t);
uint8_t VL53L8CX_WrByte(VL53L8CX_Platform *, uint16_t, uint8_t);
uint8_t VL53L8CX_WrMulti(VL53L8CX_Platform *, uint16_t, uint8_t *, uint32_t);
uint8_t VL53L8CX_WaitMs(VL53L8CX_Platform *, uint32_t);
void VL53L8CX_SwapBuffer(uint8_t *, uint16_t);

#ifdef __cplusplus
}
#endif
