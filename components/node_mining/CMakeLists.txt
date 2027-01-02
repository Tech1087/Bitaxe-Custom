idf_component_register(
SRCS
    "gbt_core.cpp"
    "node_http.cpp"
    "node_mining.cpp"

INCLUDE_DIRS
    "include"

PRIV_REQUIRES
    "lwip"
    "yyjson"
    "esp_timer"
)
