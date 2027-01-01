#ifndef GITHUB_UPDATE_H_
#define GITHUB_UPDATE_H_

#include <esp_http_server.h>

typedef struct GlobalState GlobalState;

/* Looks for new versions on GitHub and installs them, and brings back the original
 * firmware. Nothing is downloaded unless the user asks for it. */
void github_update_init(GlobalState *gs);

esp_err_t GET_update(httpd_req_t *req);
esp_err_t POST_update_check(httpd_req_t *req);
esp_err_t POST_update_install(httpd_req_t *req);

#endif /* GITHUB_UPDATE_H_ */
