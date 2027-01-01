#include "github_update.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "autotune.h"
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "firmware_info.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "global_state.h"
#include "http_server.h"
#include "ota_install.h"
#include "ota_security.h"
#include "psa/crypto.h"
#include "update_guard.h"
#include "update_key.h"
#include "version_compare.h"

#define GITHUB "https://github.com/"
#define MANIFEST_MAX 16384
#define IMAGE_MIN (256 * 1024)
#define IMAGE_MAX (4 * 1024 * 1024)
#define REDIRECTS_MAX 5
#define LOCATION_MAX 3072
#define TIMEOUT_MS 15000
#define NOTES_MAX 4000
/* The web interface is part of the original firmware's file since this version. */
#define ORIGINAL_OLDEST "2.15.0"

static const char *TAG = "github_update";

typedef enum { JOB_NONE = 0, JOB_CHECK, JOB_CUSTOM, JOB_ORIGINAL } job_t;

typedef struct {
    char version[32];
    char sha256[65];
    char signature[129];
    uint32_t size;
    char *notes;            /* may be NULL */
} manifest_t;

static GlobalState *s_gs;
static SemaphoreHandle_t s_lock;
static struct {
    job_t job;
    bool checked;
    char step[48];
    int percent;
    char error[120];
    bool restarting;
    char latest[32], original[32];
    uint32_t latest_size;
    char *notes;
} s;

static void lock(void) { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }

static void step(const char *text, int percent)
{
    lock();
    if (text) strlcpy(s.step, text, sizeof(s.step));
    s.percent = percent;
    unlock();
}

/* ---------- download ---------- */

/* Only GitHub itself and the storage it redirects to. */
static bool url_allowed(const char *url)
{
    if (strncmp(url, "https://", 8) != 0) return false;
    const char *host = url + 8;
    size_t len = strcspn(host, "/?#");
    if (memchr(host, '@', len)) return false;
    static const char suffix[] = ".githubusercontent.com";
    if (len == 10 && strncasecmp(host, "github.com", 10) == 0) return true;
    return len > sizeof(suffix) - 1 && strncasecmp(host + len - (sizeof(suffix) - 1), suffix, sizeof(suffix) - 1) == 0;
}

static esp_err_t on_event(esp_http_client_event_t *e)
{
    if (e->event_id == HTTP_EVENT_ON_HEADER && strcasecmp(e->header_key, "Location") == 0) {
        strlcpy((char *)e->user_data, e->header_value, LOCATION_MAX);
    }
    return ESP_OK;
}

/* Opens a URL and follows redirects by hand, so every address is checked. `location`
 * holds the last redirect. With `follow` false, it stops at the first one. */
static esp_http_client_handle_t open_url(const char *first, char *location, bool follow, int *status, int64_t *length)
{
    strlcpy(location, first, LOCATION_MAX);
    char *url = heap_caps_malloc(LOCATION_MAX, MALLOC_CAP_SPIRAM);
    esp_http_client_handle_t client = NULL;
    for (int i = 0; url && i <= REDIRECTS_MAX; i++) {
        strlcpy(url, location, LOCATION_MAX);
        if (!url_allowed(url)) {
            ESP_LOGE(TAG, "Refused an address outside GitHub");
            break;
        }
        location[0] = '\0';
        esp_http_client_config_t config = {
            .url = url, .event_handler = on_event, .user_data = location, .disable_auto_redirect = true,
            .crt_bundle_attach = esp_crt_bundle_attach, .timeout_ms = TIMEOUT_MS, .buffer_size = 4096, .buffer_size_tx = 4096,
            .user_agent = "Bitaxe-Custom",
        };
        client = esp_http_client_init(&config);
        if (!client) break;
        esp_err_t err = esp_http_client_open(client, 0);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "No connection to GitHub: %s", esp_err_to_name(err));
            break;
        }
        *length = esp_http_client_fetch_headers(client);
        *status = esp_http_client_get_status_code(client);
        bool redirect = *status >= 301 && *status <= 308 && location[0];
        if (!redirect || !follow) {
            free(url);
            return client;
        }
        esp_http_client_cleanup(client);
        client = NULL;
    }
    free(url);
    if (client) esp_http_client_cleanup(client);
    return NULL;
}

/* Small text files. The result has to be freed. */
static char *fetch_text(const char *url, size_t max, int *status)
{
    *status = 0;
    char *location = heap_caps_malloc(LOCATION_MAX, MALLOC_CAP_SPIRAM), *text = NULL;
    int64_t length = 0;
    esp_http_client_handle_t client = location ? open_url(url, location, true, status, &length) : NULL;
    if (client && *status == 200) {
        text = heap_caps_malloc(max + 1, MALLOC_CAP_SPIRAM);
        size_t got = 0;
        while (text && got < max) {
            int n = esp_http_client_read(client, text + got, (int)(max - got));
            if (n <= 0) break;
            got += n;
        }
        if (text) text[got] = '\0';
        if (text && (!esp_http_client_is_complete_data_received(client) || got == 0)) {
            free(text);
            text = NULL;
        }
    }
    if (client) esp_http_client_cleanup(client);
    free(location);
    return text;
}

static bool is_version(const char *v)
{
    size_t n = strlen(v);
    if (n == 0 || n > 30) return false;
    for (; *v; v++) {
        if (!isalnum((unsigned char)*v) && !strchr(".-+", *v)) return false;
    }
    return true;
}

/* The release page redirects to the newest version, which saves asking GitHub's API. */
static bool find_original(char *version, size_t size)
{
    char *location = heap_caps_malloc(LOCATION_MAX, MALLOC_CAP_SPIRAM);
    int status = 0;
    int64_t length;
    bool ok = false;
    esp_http_client_handle_t client =
        location ? open_url(GITHUB ORIGINAL_REPO "/releases/latest", location, false, &status, &length) : NULL;
    if (client) {
        const char *tag = strstr(location, "/releases/tag/");
        if (tag) {
            tag += strlen("/releases/tag/");
            if (is_version(tag)) {
                strlcpy(version, tag, size);
                ok = true;
            }
        }
        esp_http_client_cleanup(client);
    }
    free(location);
    return ok;
}

static bool copy_field(const cJSON *root, const char *name, char *out, size_t size)
{
    const cJSON *item = cJSON_GetObjectItem(root, name);
    if (!cJSON_IsString(item) || strlen(item->valuestring) >= size) return false;
    strlcpy(out, item->valuestring, size);
    return true;
}

/* update.json of the newest release. Returns a sentence for the user, or NULL. */
static const char *fetch_manifest(manifest_t *m)
{
    memset(m, 0, sizeof(*m));
    int status;
    char *text = fetch_text(GITHUB FIRMWARE_REPO "/releases/latest/download/update.json", MANIFEST_MAX, &status);
    if (!text) return status == 404 ? "There is no release on GitHub yet." : "GitHub could not be reached. Try again later.";
    cJSON *root = HTTP_json_depth_ok(text) ? cJSON_Parse(text) : NULL;
    free(text);
    const cJSON *size = cJSON_GetObjectItem(root, "size"), *notes = cJSON_GetObjectItem(root, "notes");
    bool ok = copy_field(root, "version", m->version, sizeof(m->version)) && is_version(m->version) &&
              copy_field(root, "sha256", m->sha256, sizeof(m->sha256)) && strlen(m->sha256) == 64 &&
              copy_field(root, "signature", m->signature, sizeof(m->signature)) && strlen(m->signature) == 128 &&
              cJSON_IsNumber(size) && size->valuedouble >= IMAGE_MIN && size->valuedouble <= IMAGE_MAX;
    if (ok) m->size = (uint32_t)size->valuedouble;
    if (ok && cJSON_IsString(notes)) m->notes = strndup(notes->valuestring, NOTES_MAX);
    cJSON_Delete(root);
    return ok ? NULL : "The release on GitHub is not complete.";
}

/* ---------- checking ---------- */

static bool from_hex(const char *hex, uint8_t *out, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        unsigned v;
        if (!isxdigit((unsigned char)hex[2 * i]) || !isxdigit((unsigned char)hex[2 * i + 1]) ||
            sscanf(hex + 2 * i, "%2x", &v) != 1) return false;
        out[i] = (uint8_t)v;
    }
    return true;
}

static bool have_key(void) { return strlen(UPDATE_PUBLIC_KEY) == 130; }

/* The signature covers version, size and checksum together, so an old signed image
 * cannot be passed off as a new version. */
static bool signature_ok(const manifest_t *m)
{
    uint8_t key[65], sig[64];
    char text[160];
    int len = snprintf(text, sizeof(text), "Bitaxe-Custom update\n%s\n%u\n%s\n", m->version, (unsigned)m->size, m->sha256);
    if (!have_key() || !from_hex(UPDATE_PUBLIC_KEY, key, sizeof(key)) || !from_hex(m->signature, sig, sizeof(sig))) return false;
    if (psa_crypto_init() != PSA_SUCCESS) return false;
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attr, 256);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_VERIFY_MESSAGE);
    psa_set_key_algorithm(&attr, PSA_ALG_ECDSA(PSA_ALG_SHA_256));
    psa_key_id_t id = 0;
    if (psa_import_key(&attr, key, sizeof(key), &id) != PSA_SUCCESS) return false;
    psa_status_t st = psa_verify_message(id, PSA_ALG_ECDSA(PSA_ALG_SHA_256), (const uint8_t *)text, len, sig, sizeof(sig));
    psa_destroy_key(id);
    return st == PSA_SUCCESS;
}

/* Downloads the image while mining goes on. `sha256` may be NULL. */
static const char *download(const char *url, uint32_t size, const char *sha256, ota_blocks_t *b)
{
    const char *error = NULL;
    char *location = heap_caps_malloc(LOCATION_MAX, MALLOC_CAP_SPIRAM);
    int status = 0;
    int64_t length = 0;
    esp_http_client_handle_t client = location ? open_url(url, location, true, &status, &length) : NULL;
    memset(b, 0, sizeof(*b));
    if (!client) error = "GitHub could not be reached. Try again later.";
    else if (status != 200) error = "The firmware file is missing on GitHub.";
    else if (length < IMAGE_MIN || length > IMAGE_MAX || (size && length != size)) error = "The firmware file on GitHub has the wrong size.";
    else if (!ota_blocks_alloc(b, (size_t)length)) error = "There is not enough free memory. Restart the miner and try again.";

    psa_hash_operation_t hash = PSA_HASH_OPERATION_INIT;
    if (!error && (psa_crypto_init() != PSA_SUCCESS || psa_hash_setup(&hash, PSA_ALG_SHA_256) != PSA_SUCCESS)) error = "The checksum could not be worked out.";
    size_t got = 0;
    while (!error && got < b->total_len) {
        size_t off = got % OTA_BLOCK_SIZE, want = OTA_BLOCK_SIZE - off;
        if (want > b->total_len - got) want = b->total_len - got;
        if (want > 8192) want = 8192;
        uint8_t *to = b->blocks[got / OTA_BLOCK_SIZE] + off;
        int n = esp_http_client_read(client, (char *)to, (int)want);
        if (n <= 0 || psa_hash_update(&hash, to, n) != PSA_SUCCESS) {
            error = "The download stopped early. Try again.";
            break;
        }
        got += n;
        step(NULL, (int)(got * 100ULL / b->total_len));
    }
    if (!error) {
        uint8_t digest[32], expected[32];
        size_t n;
        bool ok = psa_hash_finish(&hash, digest, sizeof(digest), &n) == PSA_SUCCESS;
        if (sha256) ok = ok && from_hex(sha256, expected, sizeof(expected)) && memcmp(digest, expected, sizeof(digest)) == 0;
        if (!ok) error = "The file does not match its checksum, so it was not installed.";
    }
    psa_hash_abort(&hash);
    if (client) esp_http_client_cleanup(client);
    free(location);
    if (error) ota_blocks_free(b);
    return error;
}

/* ---------- the job ---------- */

static const char *check(void)
{
    manifest_t m;
    char original[32] = "";
    step("Asking GitHub", 0);
    const char *error = fetch_manifest(&m);
    bool have_original = find_original(original, sizeof(original));
    if (!error && have_key() && !signature_ok(&m)) error = "The release on GitHub has no valid signature.";
    lock();
    free(s.notes);
    s.notes = error ? NULL : m.notes;
    strlcpy(s.latest, error ? "" : m.version, sizeof(s.latest));
    s.latest_size = error ? 0 : m.size;
    strlcpy(s.original, have_original ? original : "", sizeof(s.original));
    s.checked = true;
    unlock();
    if (error) free(m.notes);
    return error;
}

static const char *install(job_t job)
{
    static char url[256];
    ota_blocks_t image;
    const char *error;
    if (job == JOB_CUSTOM) {
        manifest_t m;
        step("Asking GitHub", 0);
        error = fetch_manifest(&m);
        free(m.notes);
        if (error) return error;
        if (!signature_ok(&m)) return "The release on GitHub has no valid signature, so it was not installed.";
        if (version_compare(m.version, esp_app_get_description()->version) <= 0) return "You already have the newest version.";
        snprintf(url, sizeof(url), GITHUB FIRMWARE_REPO "/releases/download/%s/esp-miner.bin", m.version);
        step("Downloading", 0);
        error = download(url, m.size, m.sha256, &image);
        if (error) return error;
        /* The signed version must be the one inside the file as well. */
        const esp_app_desc_t *d = (const esp_app_desc_t *)(image.blocks[0] + sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t));
        if (!firmware_image_is_custom(image.blocks[0], OTA_BLOCK_SIZE) || strncmp(d->version, m.version, sizeof(d->version)) != 0) {
            ota_blocks_free(&image);
            return "The file on GitHub is not the version it says, so it was not installed.";
        }
    } else {
        char version[32];
        step("Asking GitHub", 0);
        if (!find_original(version, sizeof(version))) return "GitHub could not be reached. Try again later.";
        if (version_compare(version, ORIGINAL_OLDEST) < 0) return "No suitable version of the original firmware was found.";
        snprintf(url, sizeof(url), GITHUB ORIGINAL_REPO "/releases/download/%s/esp-miner.bin", version);
        step("Downloading", 0);
        error = download(url, 0, NULL, &image);
        if (error) return error;
    }

    step("Installing. Mining stops for about a minute.", 0);
    s_gs->SYSTEM_MODULE.is_firmware_update = true;
    strlcpy(s_gs->SYSTEM_MODULE.firmware_update_filename, "esp-miner.bin", sizeof(s_gs->SYSTEM_MODULE.firmware_update_filename));
    if (ota_install(s_gs, &image, &error) != ESP_OK) return error;
    /* The original has no tuner to watch over a raised clock. */
    if (job == JOB_ORIGINAL) autotune_leave();
    lock();
    s.restarting = true;
    unlock();
    step("Installed. The miner is restarting.", 100);
    ESP_LOGI(TAG, "Installed from GitHub, restarting");
    vTaskDelay(pdMS_TO_TICKS(4000));    /* the page reads the result, and settings reach flash */
    esp_restart();
    return NULL;
}

static void job_task(void *arg)
{
    job_t job = (job_t)(uintptr_t)arg;
    const char *error = job == JOB_CHECK ? check() : install(job);
    if (error) ESP_LOGW(TAG, "%s", error);
    lock();
    strlcpy(s.error, error ? error : "", sizeof(s.error));
    s.step[0] = '\0';
    s.percent = 0;
    s.job = JOB_NONE;
    unlock();
    vTaskDelete(NULL);
}

static const char *start_job(job_t job)
{
    const char *error = NULL;
    lock();
    if (s.job != JOB_NONE || s_gs->SYSTEM_MODULE.is_firmware_update) error = "An update is already running.";
    else {
        s.job = job;
        s.error[0] = '\0';
        /* Writes to flash, so its stack has to be internal memory. It only exists while needed. */
        if (xTaskCreate(job_task, "github_update", 8192, (void *)(uintptr_t)job, 4, NULL) != pdPASS) {
            s.job = JOB_NONE;
            error = "There is not enough free memory. Restart the miner and try again.";
        }
    }
    unlock();
    return error;
}

void github_update_init(GlobalState *gs)
{
    s_gs = gs;
    s_lock = xSemaphoreCreateMutex();
}

/* ---------- web interface ---------- */

static esp_err_t answer(httpd_req_t *req, const char *status, const char *error)
{
    if (error) {
        HTTP_send_json_error(req, status, error);
        return ESP_OK;
    }
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"message\":\"ok\"}");
}

esp_err_t GET_update(httpd_req_t *req)
{
    const char *running = esp_app_get_description()->version;
    cJSON *root = cJSON_CreateObject();
    lock();
    cJSON_AddStringToObject(root, "version", running);
    cJSON_AddStringToObject(root, "base", FIRMWARE_BASE);
    cJSON_AddStringToObject(root, "repo", FIRMWARE_REPO);
    cJSON_AddBoolToObject(root, "canVerify", have_key());
    cJSON_AddNumberToObject(root, "job", s.job);
    cJSON_AddStringToObject(root, "step", s.step);
    cJSON_AddNumberToObject(root, "percent", s_gs->SYSTEM_MODULE.is_firmware_update ? s_gs->SYSTEM_MODULE.firmware_update_percent : s.percent);
    cJSON_AddBoolToObject(root, "restarting", s.restarting);
    cJSON_AddStringToObject(root, "error", s.error);
    cJSON_AddBoolToObject(root, "checked", s.checked);
    cJSON_AddStringToObject(root, "latest", s.latest);
    cJSON_AddNumberToObject(root, "latestSize", s.latest_size);
    cJSON_AddBoolToObject(root, "newer", s.latest[0] && version_compare(s.latest, running) > 0);
    cJSON_AddStringToObject(root, "notes", s.notes ? s.notes : "");
    cJSON_AddStringToObject(root, "original", s.original);
    cJSON_AddBoolToObject(root, "onTrial", update_guard_is_pending());
    cJSON_AddNumberToObject(root, "clearsIn", update_guard_seconds_left());
    unlock();
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json) return httpd_resp_send_500(req);
    httpd_resp_set_type(req, "application/json");
    esp_err_t res = httpd_resp_sendstr(req, json);
    free(json);
    return res;
}

esp_err_t POST_update_check(httpd_req_t *req) { return answer(req, "409 Conflict", start_job(JOB_CHECK)); }

esp_err_t POST_update_install(httpd_req_t *req)
{
    if (!ota_security_is_update_allowed()) return answer(req, "403 Forbidden", "Press the BOOT button to unlock updates for 2 minutes.");
    wifi_mode_t mode;
    if (esp_wifi_get_mode(&mode) == ESP_OK && mode != WIFI_MODE_STA) return answer(req, "409 Conflict", "Connect the miner to your Wi-Fi first.");

    char *buf = HTTP_receive_body(req);
    if (!buf) return ESP_OK;
    cJSON *root = cJSON_Parse(buf);
    free(buf);
    const cJSON *what = cJSON_GetObjectItem(root, "firmware");
    job_t job = !cJSON_IsString(what)                          ? JOB_NONE
                : strcmp(what->valuestring, "custom") == 0     ? JOB_CUSTOM
                : strcmp(what->valuestring, "original") == 0   ? JOB_ORIGINAL
                                                               : JOB_NONE;
    cJSON_Delete(root);
    if (job == JOB_NONE) return answer(req, "400 Bad Request", "Say which firmware to install.");
    if (job == JOB_CUSTOM && !have_key()) return answer(req, "409 Conflict", "This build cannot check updates from GitHub. Upload a file instead.");
    return answer(req, "409 Conflict", start_job(job));
}
