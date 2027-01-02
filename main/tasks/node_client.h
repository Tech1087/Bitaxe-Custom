#ifndef NODE_CLIENT_H_
#define NODE_CLIENT_H_

#include <stdbool.h>
#include <stdint.h>
#include "node_mining.h"

typedef struct GlobalState GlobalState;

/* Status of the node behind the pool entry `pool_idx`. False if it never ran. */
bool node_client_get_status(uint16_t pool_idx, node_status_t *out);

#endif /* NODE_CLIENT_H_ */
