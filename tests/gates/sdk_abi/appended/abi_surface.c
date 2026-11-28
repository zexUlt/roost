#include <stdint.h>

typedef struct fixture_info {
    uint32_t struct_size;
    uint32_t first;
    uint32_t second;
    uint32_t appended;
} fixture_info;

void fixture_surface(fixture_info* value) { (void)value; }
