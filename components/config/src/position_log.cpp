#include "config/position_log.h"

#include <cstddef>
#include <vector>

#include "esp_crc.h"
#include "esp_log.h"

static const char* TAG = "poslog";

// Same type and name as in partitions.csv
static constexpr esp_partition_type_t kPartitionType = static_cast<esp_partition_type_t>(0x40);
static constexpr const char* kPartitionName = "poslog";

uint16_t PositionLog::calculateCrc(const Record& record)
{
    return esp_crc16_le(0, reinterpret_cast<const uint8_t*>(&record), offsetof(Record, crc));
}

bool PositionLog::begin()
{
    partition = esp_partition_find_first(kPartitionType, ESP_PARTITION_SUBTYPE_ANY, kPartitionName);
    if (partition == nullptr) {
        ESP_LOGE(TAG, "Partition %s not found", kPartitionName);
        return false;
    }

    const uint32_t recordsPerSector = partition->erase_size / sizeof(Record);
    const uint32_t sectorCount = partition->size / partition->erase_size;

    // 1. The numbers go up inside a sector, so its first record tells how new the sector is.
    uint32_t newestSector = 0;
    Record newestFirst = {};
    for (uint32_t i = 0; i < sectorCount; i++) {
        Record first;
        if (!read(i * recordsPerSector, &first, 1)) {
            return false;
        }
        if (isNewer(first, newestFirst)) {
            newestFirst = first;
            newestSector = i;
        }
    }

    // 2. The newest record is in that sector. Also look in the next one: its first record
    //    can be damaged by a power cut, with good records behind it.
    std::vector<Record> records(recordsPerSector);
    for (const uint32_t sector : {newestSector, (newestSector + 1) % sectorCount}) {
        if (!read(sector * recordsPerSector, records.data(), recordsPerSector)) {
            return false;
        }
        for (uint32_t i = 0; i < recordsPerSector; i++) {
            if (isNewer(records[i], newest)) {
                newest = records[i];
                nextIndex = sector * recordsPerSector + i + 1;
            }
        }
    }
    return true;
}

bool PositionLog::isNewer(const Record& record, const Record& current)
{
    return record.sequence > current.sequence && record.crc == calculateCrc(record);
}

bool PositionLog::read(uint32_t index, Record* records, uint32_t count)
{
    const esp_err_t err = esp_partition_read(partition, index * sizeof(Record), records, count * sizeof(Record));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Reading failed: %s", esp_err_to_name(err));
        partition = nullptr;   // unusable: write() then does nothing
        return false;
    }
    return true;
}

bool PositionLog::write(int64_t position, bool moving)
{
    if (partition == nullptr) {
        return false;
    }

    Record record = {};
    record.position = position;
    record.sequence = newest.sequence + 1;
    record.moving = moving ? 1 : 0;
    record.crc = calculateCrc(record);

    const esp_err_t err = esp_partition_write(partition, nextIndex * sizeof(Record), &record, sizeof(record));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Writing failed: %s", esp_err_to_name(err));
        return false;
    }
    newest = record;
    nextIndex++;
    return true;
}

bool PositionLog::hasRecord() const
{
    return newest.sequence > 0;
}

int64_t PositionLog::getPosition() const
{
    return newest.position;
}

bool PositionLog::getMoving() const
{
    return newest.moving != 0;
}
