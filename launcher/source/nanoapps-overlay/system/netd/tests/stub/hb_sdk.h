/* Host stand-in for the SDK header, for tests/test_tether.c: only the file calls
 * hb_tether.c uses, backed by an in-memory file table in the test. */
#ifndef HB_SDK_H
#define HB_SDK_H
#include <stdint.h>
#include <stdbool.h>
uint32_t hb_fs_read(const char *path, void *buf, uint32_t max_size);
bool hb_fs_write(const char *path, const void *data, uint32_t size);
bool hb_fs_mkdir(const char *path);
#endif
