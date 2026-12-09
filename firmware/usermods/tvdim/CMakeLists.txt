# The TV dimming usermod (tvdim.c); nothing is compiled without CONFIG_HL_USERMOD_TV_DIM.
set(srcs)
set(embed)
if(CONFIG_HL_USERMOD_TV_DIM)
    set(srcs "tvdim.c")
    set(embed "tvdim.js")
endif()
idf_component_register(SRCS ${srcs}
                       PRIV_REQUIRES main gsv nvs_flash esp_http_server espressif__cjson
                       EMBED_TXTFILES ${embed}
                       WHOLE_ARCHIVE)
