#include "camera.h"

// 固定这台直连的相机，修改此文件仅改变客户端的目标，不会给相机写配置。
const struct device camera = {
    .iface = "eth1",
    .ip = "192.168.1.168",
    .port = 80,
    .mac = "bc:07:18:03:c2:f5",
    .user = "admin"
};
