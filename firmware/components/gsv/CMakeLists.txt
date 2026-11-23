# Wraps ../../../gsv2001 (the Gscoolink splitter SDK recreated from product firmwares, plus its application layer)
# as an ESP-IDF component.
set(GSV_DIR ${CMAKE_CURRENT_LIST_DIR}/../../../gsv2001)
file(GLOB GSV_SRCS ${GSV_DIR}/sdk/*.c ${GSV_DIR}/app/*.c)
idf_component_register(SRCS ${GSV_SRCS}
                       INCLUDE_DIRS ${GSV_DIR}/sdk ${GSV_DIR}/app)
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -Wno-unused-parameter -Wno-error)
