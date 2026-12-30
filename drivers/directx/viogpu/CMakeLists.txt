# PROJECT:  LiberNT VirtIO GPU Miniport
# LICENSE:  GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:  Build file for viogpu.sys, the WDDM display-only miniport of the VirtIO GPU

remove_definitions(-DDXGKDDI_INTERFACE_VERSION=0x1052)
add_definitions(-DDXGKDDI_INTERFACE_VERSION=0x11007)

include_directories(BEFORE ${LIBERNT_SOURCE_DIR}/sdk/lib/drivers/virtio)

add_library(viogpu MODULE viogpu.c device.c viogpu.rc)
set_module_type(viogpu kernelmodedriver)
target_link_libraries(viogpu displib virtio ${PSEH_LIB})
add_importlibs(viogpu ntoskrnl hal)
add_cd_file(TARGET viogpu DESTINATION libernt/system32/drivers FOR all)
add_driver_inf(viogpu viogpu.inf)
