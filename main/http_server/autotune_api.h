#ifndef AUTOTUNE_API_H_
#define AUTOTUNE_API_H_

#include <esp_http_server.h>

esp_err_t GET_autotune(httpd_req_t *req);
esp_err_t PATCH_autotune(httpd_req_t *req);
esp_err_t POST_autotune_start(httpd_req_t *req);
esp_err_t POST_autotune_stop(httpd_req_t *req);
esp_err_t POST_autotune_use(httpd_req_t *req);
esp_err_t POST_autotune_restore(httpd_req_t *req);
esp_err_t POST_autotune_clear(httpd_req_t *req);

#endif /* AUTOTUNE_API_H_ */
