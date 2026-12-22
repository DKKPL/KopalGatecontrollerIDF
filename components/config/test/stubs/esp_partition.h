#ifndef ESP_PARTITION_H
#define ESP_PARTITION_H

// Host test stub: the poslog partition is an array. As in real flash, a write can only turn bits from 1 to 0.
#include <cstdint>
#include <cstring>

typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERR_INVALID_SIZE 0x104

typedef int esp_partition_type_t;
#define ESP_PARTITION_SUBTYPE_ANY 0xff

struct esp_partition_t {
    uint32_t size;
    uint32_t erase_size;
};

inline constexpr uint32_t kFlashSize = 1024 * 1024;
inline uint8_t flash[kFlashSize];
inline uint32_t bytesRead = 0;
inline uint32_t eraseCount[kFlashSize / 4096];

// Power cut: after this many written or erased bytes nothing changes any more; -1 = no cut.
inline int64_t bytesUntilPowerCut = -1;

inline bool hasPower()
{
    if (bytesUntilPowerCut > 0) {
        bytesUntilPowerCut--;
        return true;
    }
    return bytesUntilPowerCut < 0;
}

inline const esp_partition_t* esp_partition_find_first(esp_partition_type_t, int, const char*)
{
    static const esp_partition_t partition = {kFlashSize, 4096};
    return &partition;
}

inline esp_err_t esp_partition_read(const esp_partition_t*, uint32_t offset, void* data, uint32_t size)
{
    if (offset + size > kFlashSize) {
        return ESP_ERR_INVALID_SIZE;
    }
    std::memcpy(data, flash + offset, size);
    bytesRead += size;
    return ESP_OK;
}

inline esp_err_t esp_partition_write(const esp_partition_t*, uint32_t offset, const void* data, uint32_t size)
{
    if (offset + size > kFlashSize) {
        return ESP_ERR_INVALID_SIZE;
    }
    for (uint32_t i = 0; i < size && hasPower(); i++) {
        flash[offset + i] &= static_cast<const uint8_t*>(data)[i];
    }
    return ESP_OK;
}

inline esp_err_t esp_partition_erase_range(const esp_partition_t*, uint32_t offset, uint32_t size)
{
    for (uint32_t i = 0; i < size && hasPower(); i++) {
        flash[offset + i] = 0xff;
    }
    eraseCount[offset / 4096]++;
    return ESP_OK;
}

#endif
