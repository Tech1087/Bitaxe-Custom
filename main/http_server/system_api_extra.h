#ifndef SYSTEM_API_EXTRA_H_
#define SYSTEM_API_EXTRA_H_

#include "yyjson.h"

typedef struct GlobalState GlobalState;

/* Adds version rolling, ping, Wi-Fi and ASIC statistics to /api/system/info. */
void system_api_add_extra(yyjson_mut_doc *doc, yyjson_mut_val *root, GlobalState *g);
/* Results per core for /api/system/asic/cores. */
void system_api_add_cores(yyjson_mut_doc *doc, yyjson_mut_val *root);

#endif /* SYSTEM_API_EXTRA_H_ */
