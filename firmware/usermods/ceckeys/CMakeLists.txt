# The remote buttons usermod (ceckeys.c); nothing is compiled without CONFIG_HL_USERMOD_CEC_KEYS.
set(srcs)
set(embed)
if(CONFIG_HL_USERMOD_CEC_KEYS)
    set(srcs "ceckeys.c")
    set(embed "ceckeys.js")
endif()
idf_component_register(SRCS ${srcs}
                       PRIV_REQUIRES main nvs_flash esp_http_server espressif__cjson
                       EMBED_TXTFILES ${embed}
                       WHOLE_ARCHIVE)
