#include "meter_persistence.h"

bool meter_persistence_admit(size_t partition_bytes, size_t free_entries, size_t blob_bytes)
{
    enum { kPageBytes = 4096, kEntryBytes = 32, kEntriesPerPage = 126,
           kReservePages = 2, kMinPages = 3, kMaxFlashBytes = 4 * 1024 * 1024,
           kMaxBlobBytes = 4099 };
    if (partition_bytes % kPageBytes || partition_bytes > kMaxFlashBytes ||
        partition_bytes / kPageBytes < kMinPages || blob_bytes > kMaxBlobBytes) return false;
    size_t pages = partition_bytes / kPageBytes;
    if (free_entries > pages * kEntriesPerPage) return false;
    size_t budget = (blob_bytes + kEntryBytes - 1) / kEntryBytes + 2 * pages + 2;
    size_t reserved = kReservePages * kEntriesPerPage;
    return free_entries >= reserved && budget <= free_entries - reserved;
}
