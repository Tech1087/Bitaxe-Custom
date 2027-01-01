#include "vr_frequency.h"

#include <math.h>

static uint32_t next_power_of_two(uint32_t n)
{
    uint32_t p = 1;
    while (p < n) p <<= 1;
    return p;
}

double vr_reg_to_hz(uint32_t reg)
{
    return reg ? VR_HZ_NUMERATOR / (double)reg : 0.0;
}

uint32_t vr_hz_to_reg(double hz)
{
    if (!(hz > 0.0)) return 0;
    double reg = VR_HZ_NUMERATOR / hz + 0.5;
    return reg >= (double)UINT32_MAX ? UINT32_MAX : (uint32_t)reg;
}

uint32_t vr_min_reg(uint16_t small_cores, uint16_t cores)
{
    if (cores == 0 || small_cores < cores) return 1;
    float streams = (float)next_power_of_two(small_cores) / (float)next_power_of_two(cores);
    float serial_versions = 65536.0f / streams;
    return (uint32_t)ceilf((float)VR_MIN_JOB_MS * VR_TICKS_PER_MS / (0.95f * serial_versions));
}

uint32_t vr_select_reg(const vr_state_t *vr, float clock_mhz, uint32_t full_sweep_reg,
                       uint32_t min_reg, bool *limited)
{
    if (limited) *limited = false;
    if (!vr || vr->mode == VR_MODE_AUTO || vr->mode >= VR_MODE_COUNT || vr->base_hz == 0) {
        return full_sweep_reg;
    }

    double hz = vr->base_hz;
    if (vr->mode == VR_MODE_FOLLOW_CLOCK && vr->reference_mhz > 0.0f && clock_mhz > 0.0f) {
        hz *= (double)clock_mhz / (double)vr->reference_mhz;
    }

    uint32_t reg = vr_hz_to_reg(hz);
    if (reg < min_reg) {
        reg = min_reg;
        if (limited) *limited = true;
    }
    /* Checked last: repeating nonces is the worse failure. */
    if (reg > full_sweep_reg) {
        reg = full_sweep_reg;
        if (limited) *limited = true;
    }
    return reg;
}
