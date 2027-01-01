#include "autotune_api.h"

#include <math.h>
#include <stddef.h>
#include <stdlib.h>

#include "autotune.h"
#include "cJSON.h"
#include "http_server.h"
#include "yyjson_utils.h"

static esp_err_t answer(httpd_req_t *req, bool ok, const char *error)
{
    if (!ok) {
        HTTP_send_json_error(req, "400 Bad Request", error ? error : "That did not work.");
        return ESP_OK;
    }
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"message\":\"ok\"}");
}

esp_err_t GET_autotune(httpd_req_t *req)
{
    const yyjson_alc *alc = yyjson_psram_alc();
    yyjson_mut_doc *doc = yyjson_mut_doc_new(alc);
    if (!doc) return httpd_resp_send_500(req);
    yyjson_mut_val *root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    autotune_add_details(doc, root);

    size_t len = 0;
    char *json = yyjson_mut_write_opts(doc, YYJSON_WRITE_INF_AND_NAN_AS_NULL, alc, &len, NULL);
    esp_err_t res;
    if (json) {
        httpd_resp_set_type(req, "application/json");
        res = httpd_resp_send(req, json, len);
        yyjson_alc_free(alc, json);
    } else {
        res = httpd_resp_send_500(req);
    }
    yyjson_mut_doc_free(doc);
    return res;
}

static cJSON *read_json(httpd_req_t *req)
{
    char *buf = HTTP_receive_body(req);
    if (!buf) return NULL;
    cJSON *root = cJSON_Parse(buf);
    free(buf);
    if (cJSON_IsObject(root)) return root;
    cJSON_Delete(root);
    answer(req, false, "Invalid JSON");
    return NULL;
}

static const struct {
    const char *name;
    size_t offset;
    double scale;
} FIELDS[] = {
    {"power", offsetof(at_limits_t, power_dw), 10},
    {"chipTemp", offsetof(at_limits_t, temp_c), 1},
    {"vrTemp", offsetof(at_limits_t, vr_c), 1},
    {"errors", offsetof(at_limits_t, error_cpct), 100},
    {"minMhz", offsetof(at_limits_t, min_mhz), 1},
    {"maxMhz", offsetof(at_limits_t, max_mhz), 1},
    {"stepMhz", offsetof(at_limits_t, step_mhz), 1},
    {"minMv", offsetof(at_limits_t, min_mv), 1},
    {"maxMv", offsetof(at_limits_t, max_mv), 1},
    {"stepMv", offsetof(at_limits_t, step_mv), 1},
    {"testSeconds", offsetof(at_limits_t, test_s), 1},
    {"longMinutes", offsetof(at_limits_t, long_min), 1},
    {"mode", offsetof(at_limits_t, mode), 1},
};

esp_err_t PATCH_autotune(httpd_req_t *req)
{
    cJSON *root = read_json(req);
    if (!root) return ESP_OK;

    at_limits_t limits;
    autotune_get_config(&limits, NULL);
    const char *error = NULL;
    for (size_t i = 0; i < sizeof(FIELDS) / sizeof(FIELDS[0]) && !error; i++) {
        const cJSON *item = cJSON_GetObjectItem(root, FIELDS[i].name);
        if (!item) continue;
        double v = cJSON_IsNumber(item) ? item->valuedouble * FIELDS[i].scale : NAN;
        if (!(v >= 0 && v <= UINT16_MAX)) {
            error = "Every limit has to be a number in its range.";
            break;
        }
        *(uint16_t *)((char *)&limits + FIELDS[i].offset) = (uint16_t)lround(v);
    }
    cJSON_Delete(root);
    return answer(req, !error && autotune_set_limits(&limits, &error), error);
}

esp_err_t POST_autotune_start(httpd_req_t *req)
{
    const char *error;
    bool ok = autotune_start(&error);
    return answer(req, ok, error);
}

esp_err_t POST_autotune_stop(httpd_req_t *req)
{
    autotune_stop();
    return answer(req, true, NULL);
}

esp_err_t POST_autotune_use(httpd_req_t *req)
{
    cJSON *root = read_json(req);
    if (!root) return ESP_OK;
    const cJSON *mhz = cJSON_GetObjectItem(root, "mhz"), *mv = cJSON_GetObjectItem(root, "mv");
    const char *error = "Clock and voltage are needed.";
    bool ok = cJSON_IsNumber(mhz) && cJSON_IsNumber(mv) && mhz->valueint > 0 && mhz->valueint <= UINT16_MAX &&
              mv->valueint > 0 && mv->valueint <= UINT16_MAX &&
              autotune_use((uint16_t)mhz->valueint, (uint16_t)mv->valueint, &error);
    cJSON_Delete(root);
    return answer(req, ok, error);
}

esp_err_t POST_autotune_restore(httpd_req_t *req)
{
    const char *error;
    bool ok = autotune_restore(&error);
    return answer(req, ok, error);
}

esp_err_t POST_autotune_clear(httpd_req_t *req)
{
    const char *error;
    bool ok = autotune_clear(&error);
    return answer(req, ok, error);
}
