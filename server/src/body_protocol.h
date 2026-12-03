// UDP messages for one body exercise. Values are little-endian.
#ifndef SKISIM_BODY_PROTOCOL_H
#define SKISIM_BODY_PROTOCOL_H
#include <stdint.h>
#include "protocol.h"
#define BODY_MAGIC 0x59424b53u
#define BODY_VERSION 1
#define BODY_PORT 4212
// External hotspots need a third free static address in wifi_local.h.
#ifndef SKI_BODY_IP
#if SKI_WIFI_EXTERNAL_AP
#error "Define SKI_BODY_IP in wifi_local.h for the body unit"
#else
#define SKI_BODY_IP "192.168.4.3"
#endif
#endif
#define BODY_IP SKI_BODY_IP
enum { BODY_START = 1, BODY_COMPLETE = 2, BODY_ACK = 3 };
typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint8_t version;
    uint8_t type;
    uint16_t reserved;
    uint32_t task_id;
} body_message_t;
_Static_assert(sizeof(body_message_t) == 12, "body message size");
#endif
