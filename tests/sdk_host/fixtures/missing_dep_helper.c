/* The library missing_dep needs; it is built, so that the link works, and
 * lives where the loader does not look. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((visibility("default")))
#endif
int sdk_host_missing_dependency(void);

int sdk_host_missing_dependency(void) { return 0; }
