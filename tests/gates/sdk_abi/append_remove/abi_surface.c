/* Fixture "append_remove" of tools/check_sdk_abi.sh. */
#include <stdint.h>

typedef struct fixture_info {
    uint32_t struct_size;
    uint32_t first;
    uint32_t second;
    uint32_t fourth;
    uint32_t fifth;
} fixture_info;

typedef struct fixture_host {
    uint32_t struct_size;
    uint32_t sdk_minor;
    int32_t (*call)(const struct fixture_host* host, uint32_t code);
} fixture_host;

const fixture_info* fixture_query(void) { return 0; }

int32_t fixture_init(const fixture_host* host, void** ctx) {
    (void)host;
    (void)ctx;
    return 0;
}
