#ifndef VR_FREQUENCY_H_
#define VR_FREQUENCY_H_

#include <stdbool.h>
#include <stdint.h>

/*
 * Version-rolling ("VR") frequency: how fast the chip moves to the next block
 * header version. It is set through register 0x10 (hash counting number).
 *
 * The register counts 80 ns ticks per version, so a larger register means a
 * slower roll. The Hz figure uses the NerdQAxe/NerdQX firmware's scale
 * (196,608,000 / register) so values can be compared between miners:
 * 0x1EB5 = 25,011 Hz.
 *
 * Two limits keep any setting safe:
 *  - never slower than one full nonce sweep per version. Past that the cores
 *    wrap around and repeat nonces, which the pool rejects as duplicates;
 *  - never so fast that all 65,536 versions are used up before new work can be
 *    sent.
 */
typedef enum {
    VR_MODE_AUTO = 0,         /* one full nonce sweep per version, for any clock and chip count */
    VR_MODE_FOLLOW_CLOCK = 1, /* base Hz at the reference clock, scaled with the clock */
    VR_MODE_FIXED = 2,        /* base Hz, whatever the clock */
    VR_MODE_COUNT
} vr_mode_t;

#define VR_HZ_NUMERATOR 196608000.0
#define VR_TICKS_PER_MS 12500.0f
#define VR_DEFAULT_HZ 25011
#define VR_MIN_JOB_MS 1000

typedef struct {
    uint16_t mode;            /* requested vr_mode_t */
    uint16_t base_hz;         /* requested frequency for the two manual modes */
    float reference_mhz;      /* clock at which base_hz applies in follow mode */
    uint32_t active_reg;      /* value written to the chips, 0 = not set yet */
    uint32_t full_sweep_reg;  /* slowest safe value at the present clock */
    bool limited;             /* the request was outside the safe range */
    bool compare;             /* alternate Auto and Follow clock to compare them */
} vr_state_t;

double vr_reg_to_hz(uint32_t reg);
uint32_t vr_hz_to_reg(double hz);

/* Fastest safe register: 95% of the full version range must last VR_MIN_JOB_MS. */
uint32_t vr_min_reg(uint16_t small_cores, uint16_t cores);

/* Register value to use at clock_mhz. full_sweep_reg must be non-zero. */
uint32_t vr_select_reg(const vr_state_t *vr, float clock_mhz, uint32_t full_sweep_reg,
                       uint32_t min_reg, bool *limited);

#endif /* VR_FREQUENCY_H_ */
