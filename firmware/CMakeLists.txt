cmake_minimum_required(VERSION 3.16)

set(EXTRA_COMPONENT_DIRS components usermods)   # usermods/<name>: one component per usermod (main/usermod.h)
# The captive-portal DNS server (main/net.c: while the setup AP is up it answers every name with 192.168.4.1, so
# joining the board's network pops the setup page by itself) is an ESP-IDF example component. Espressif has never
# published it to the component registry, but it ships inside the IDF, so take it from the IDF in use rather than
# keeping a copy of their code here. That also keeps it in step with whatever IDF version is building.
set(hl_dns_dir "$ENV{IDF_PATH}/examples/protocols/http_server/captive_portal/components")
if(NOT EXISTS "${hl_dns_dir}/dns_server/CMakeLists.txt")
    message(FATAL_ERROR "hdmilight: the dns_server example component is not at ${hl_dns_dir}. It ships with "
                        "ESP-IDF under examples/protocols/http_server/captive_portal; if this IDF moved it, "
                        "point hl_dns_dir in firmware/CMakeLists.txt at its new location.")
endif()
list(APPEND EXTRA_COMPONENT_DIRS "${hl_dns_dir}")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# The UVC host driver is a pinned registry release plus a patch from patches/ (bulk payload boundaries for the
# MS2130), generated here so it exists before the component manager resolves override_path.
# patches/usb_host_uvc/README.md says why it is needed.
include("${CMAKE_CURRENT_LIST_DIR}/cmake/patched_component.cmake")
hl_patched_component(usb_host_uvc 2.6.0 148198b9610e1ca32c36ae396177050a9b8adba0f57ab46f5faa2a258e538b96)
project(hdmilight_v3)
