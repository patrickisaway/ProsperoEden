#pragma once
#include <stddef.h>
#include <stdint.h>
#define PS5_SHM_READ 0x1
#define PS5_SHM_EXEC 0x4
#define PS5_SHM_WRITE 0x2
struct ps5_shm_stats { uint64_t objects, object_bytes, views, view_bytes, ranges, range_bytes, committed_bytes; };
extern "C" {
int ps5_vrange_reserve(size_t bytes, void *hint, size_t alignment, void **base);
int ps5_vrange_release(void *base, size_t bytes);
int ps5_vrange_commit(void *address, size_t bytes, int protection);
int ps5_vrange_commit_copy(void *address, size_t bytes, int protection, const void *contents);
int ps5_vrange_decommit(void *address, size_t bytes);
void ps5_shm_live(struct ps5_shm_stats *stats);
}
