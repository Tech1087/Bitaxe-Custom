#ifndef FIRMWARE_INFO_H_
#define FIRMWARE_INFO_H_

#include <stdbool.h>
#include <stdint.h>

#include "esp_partition.h"

/* Bitaxe-Custom has its own version (version.txt). This is the ESP-Miner release it is based on. */
#define FIRMWARE_BASE "ESP-Miner 2.16.0-rc0"

/* Where updates and the original firmware come from */
#define FIRMWARE_REPO "Tech1087/Bitaxe-Custom"
#define ORIGINAL_REPO "bitaxeorg/ESP-Miner"

/* Stored in the image right behind ESP-IDF's own description. It tells a Bitaxe-Custom
 * image from an original one, which has the same project name on purpose: that way both
 * accept each other's files. */
#define FIRMWARE_MARK 0x42435831u   /* "BCX1" */
typedef struct {
    uint32_t mark;
    char base[28];
} firmware_mark_t;

/* Reads the mark from the start of an image in memory. */
bool firmware_image_is_custom(const uint8_t *image, size_t len);
/* Base version of the image in a slot, or "" if it is not a Bitaxe-Custom image. */
void firmware_slot_base(const esp_partition_t *slot, char *out, size_t size);

#endif /* FIRMWARE_INFO_H_ */
