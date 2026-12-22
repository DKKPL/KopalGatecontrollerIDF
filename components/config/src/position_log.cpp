#include "config/position_log.h"

#include <algorithm>
#include <cstddef>
#include <vector>

#include "esp_crc.h"
#include "esp_log.h"

static const char* TAG = "poslog";

// Same type and name as in partitions.csv
static constexpr esp_partition_type_t kPartitionType = static_cast<esp_partition_type_t>(0x40);
static constexpr const char* kPartitionName = "poslog";

// Erased sectors kept ready: at least 512 records. At one save per 20 pulses this is 10,000 pulses of movement.
static constexpr uint32_t kSectorsAhead = 2;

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

    recordsPerSector = partition->erase_size / sizeof(Record);
    sectorCount = partition->size / partition->erase_size;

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

    // 3. Step over spots that a power cut left half written, up to the end of the sector.
    while (nextIndex % recordsPerSector != 0) {
        Record record;
        if (!read(nextIndex, &record, 1)) {
            return false;
        }
        if (isEmpty(&record, 1)) {
            break;
        }
        nextIndex++;
    }
    nextIndex %= recordsPerSector * sectorCount;   // behind the last sector comes the first

    // 4. The gate stands still at startup: finish an erase that a power cut stopped.
    return eraseAhead();
}

bool PositionLog::eraseAhead()
{
    if (partition == nullptr) {
        return false;
    }

    std::vector<Record> records(recordsPerSector);
    const uint32_t firstSector = (nextIndex + recordsPerSector - 1) / recordsPerSector;   // first one not in use yet
    for (uint32_t i = 0; i < kSectorsAhead; i++) {
        const uint32_t sector = (firstSector + i) % sectorCount;
        if (!read(sector * recordsPerSector, records.data(), recordsPerSector)) {
            return false;
        }
        if (isEmpty(records.data(), recordsPerSector)) {
            continue;
        }
        const esp_err_t err = esp_partition_erase_range(partition, sector * partition->erase_size, partition->erase_size);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Erasing failed: %s", esp_err_to_name(err));
            return false;
        }
    }
    return true;
}

bool PositionLog::isEmpty(const Record* records, uint32_t count)
{
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(records);
    return std::all_of(bytes, bytes + count * sizeof(Record), [](uint8_t byte) { return byte == 0xff; });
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

    // Never write over old data: that would give an unreadable record.
    Record record;
    if (!read(nextIndex, &record, 1)) {
        return false;
    }
    if (!isEmpty(&record, 1)) {
        ESP_LOGE(TAG, "No erased space left, position not saved");
        return false;
    }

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
    nextIndex = (nextIndex + 1) % (recordsPerSector * sectorCount);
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
