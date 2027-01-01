#ifndef OTA_INSTALL_H_
#define OTA_INSTALL_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct GlobalState GlobalState;

/* A whole firmware image in PSRAM, in blocks because one free piece that large is rare. */
#define OTA_BLOCK_SIZE 65536
typedef struct {
    uint8_t **blocks;
    size_t count;
    size_t total_len;
} ota_blocks_t;

bool ota_blocks_alloc(ota_blocks_t *b, size_t total_len);
void ota_blocks_free(ota_blocks_t *b);

/* Checks the image in memory, pauses mining, writes it to the free slot and makes that
 * the one to start. Always frees the blocks. The caller restarts the miner on ESP_OK.
 * Otherwise mining goes on, *error is a sentence for the user, and the result is
 * ESP_ERR_INVALID_ARG for a bad image or ESP_FAIL for a problem with the flash. */
esp_err_t ota_install(GlobalState *gs, ota_blocks_t *b, const char **error);

#endif /* OTA_INSTALL_H_ */
