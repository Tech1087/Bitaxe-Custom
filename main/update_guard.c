#include "update_guard.h"

#include <string.h>

#include "asic_stats.h"
#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "firmware_info.h"
#include "global_state.h"
#include "nvs.h"
#include "system.h"

#define NVS_NAMESPACE "update"
#define PROVE_SECONDS 600
#define CRASHES_MAX 3
#define SECTOR 4096

static const char *TAG = "update_guard";

typedef struct {
    char from[17];      /* slot to go back to */
    char to[17];        /* slot with the new version */
    uint8_t crashes;
} pending_t;

static pending_t s_pending;
static bool s_done;
static int s_healthy_s;

const __attribute__((section(".rodata_custom_desc"))) __attribute__((used)) firmware_mark_t firmware_mark = {
    .mark = FIRMWARE_MARK,
    .base = FIRMWARE_BASE,
};

#define MARK_OFFSET (sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t))

bool firmware_image_is_custom(const uint8_t *image, size_t len)
{
    uint32_t mark;
    if (len < MARK_OFFSET + sizeof(firmware_mark_t)) return false;
    memcpy(&mark, image + MARK_OFFSET, sizeof(mark));
    return mark == FIRMWARE_MARK;
}

void firmware_slot_base(const esp_partition_t *slot, char *out, size_t size)
{
    firmware_mark_t m;
    out[0] = '\0';
    if (esp_partition_read(slot, MARK_OFFSET, &m, sizeof(m)) != ESP_OK || m.mark != FIRMWARE_MARK) return;
    m.base[sizeof(m.base) - 1] = '\0';
    strlcpy(out, m.base, size);
}

static void store(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) return;
    if (s_pending.to[0]) nvs_set_blob(h, "pending", &s_pending, sizeof(s_pending));
    else nvs_erase_key(h, "pending");
    nvs_commit(h);
    nvs_close(h);
}

void update_guard_begin(void)
{
    const esp_partition_t *from = esp_ota_get_running_partition(), *to = esp_ota_get_next_update_partition(NULL);
    if (!from || !to) return;
    memset(&s_pending, 0, sizeof(s_pending));
    strlcpy(s_pending.from, from->label, sizeof(s_pending.from));
    strlcpy(s_pending.to, to->label, sizeof(s_pending.to));
    store();
}

void update_guard_cancel(void)
{
    memset(&s_pending, 0, sizeof(s_pending));
    store();
}

bool update_guard_is_pending(void) { return s_pending.to[0] != '\0'; }

int update_guard_seconds_left(void) { return s_done ? 0 : PROVE_SECONDS - s_healthy_s; }

void update_guard_check_boot(void)
{
    /* Using the mark here also keeps the linker from dropping it. */
    ESP_LOGI(TAG, "Bitaxe-Custom %s, based on %s", esp_app_get_description()->version, firmware_mark.base);

    nvs_handle_t h;
    size_t len = sizeof(s_pending);
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) return;
    if (nvs_get_blob(h, "pending", &s_pending, &len) != ESP_OK || len != sizeof(s_pending)) memset(&s_pending, 0, sizeof(s_pending));
    nvs_close(h);
    s_pending.from[16] = s_pending.to[16] = '\0';
    if (!s_pending.to[0]) return;

    const esp_partition_t *running = esp_ota_get_running_partition();
    if (!running || strcmp(running->label, s_pending.to) != 0) {
        /* Another slot was started, by hand or because the image was damaged. */
        ESP_LOGW(TAG, "The new version in %s is not the one running", s_pending.to);
        update_guard_cancel();
        return;
    }
    switch (esp_reset_reason()) {
        case ESP_RST_PANIC:
        case ESP_RST_INT_WDT:
        case ESP_RST_TASK_WDT:
        case ESP_RST_WDT:
            break;
        default:
            return;
    }
    if (s_pending.crashes < UINT8_MAX) s_pending.crashes++;
    ESP_LOGW(TAG, "The new version crashed (%u of %d)", s_pending.crashes, CRASHES_MAX);
    store();
    if (s_pending.crashes < CRASHES_MAX) return;
    /* Switch first and forget afterwards. If the power fails in between, the next start
     * either tries again or finds the previous version already running. */
    const esp_partition_t *from = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, s_pending.from);
    bool switched = from && esp_ota_set_boot_partition(from) == ESP_OK;     /* checks that it is still complete */
    if (!switched) ESP_LOGE(TAG, "There is no previous version to go back to");
    update_guard_cancel();
    if (switched) {
        ESP_LOGE(TAG, "Going back to the previous version in %s", from->label);
        esp_restart();
    }
}

static void clear_other_slots(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    bool cleared = false;
    esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, NULL);
    for (; it; it = esp_partition_next(it)) {
        const esp_partition_t *p = esp_partition_get(it);
        uint8_t first;
        if (p == running || p->subtype == ESP_PARTITION_SUBTYPE_APP_FACTORY) continue;
        if (esp_partition_read(p, 0, &first, 1) != ESP_OK || first != ESP_IMAGE_HEADER_MAGIC) continue;
        /* Without its first sector the slot is empty for every purpose. The next update
         * erases the rest anyway, and erasing it all now would hold up mining. */
        if (esp_partition_erase_range(p, 0, SECTOR) == ESP_OK) {
            ESP_LOGI(TAG, "Cleared the old version in %s", p->label);
            cleared = true;
        }
    }
    if (cleared) SYSTEM_refresh_partitions();
}

void update_guard_tick(GlobalState *gs)
{
    if (s_done || gs->SELF_TEST_MODULE.is_active || gs->SYSTEM_MODULE.is_firmware_update) return;
    /* A pause by the user is no fault of the version. Anything else has to work. */
    if (!gs->SYSTEM_MODULE.mining_paused) {
        int64_t last = asic_stats_last_nonce_us();
        if (!last || esp_timer_get_time() - last > 60 * 1000000LL) return;
    }
    if (++s_healthy_s < PROVE_SECONDS) return;
    s_done = true;
    if (update_guard_is_pending()) {
        ESP_LOGI(TAG, "The new version works. Keeping it.");
        update_guard_cancel();
    }
    clear_other_slots();
}
