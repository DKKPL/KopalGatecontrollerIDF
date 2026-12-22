#ifndef CONFIG_POSITION_LOG_H
#define CONFIG_POSITION_LOG_H

#include <cstdint>

#include "esp_partition.h"

/**
 * @brief Keeps the gate position in the poslog flash partition, to know it after a power cut.
 *        Records are written one after another; the one with the highest sequence number is the newest.
 */
class PositionLog {
public:
    /**
     * @brief Find the partition and the newest record; call once at startup.
     * @return false when the partition is missing or unreadable
     */
    bool begin();

    /**
     * @brief Write one record after the newest one.
     * @param moving true while the motor runs, false when the gate stands still
     */
    bool write(int64_t position, bool moving);

    /**
     * @brief Whether there is a saved position.
     */
    bool hasRecord() const;
    /**
     * @brief The newest saved position, in pulses (0 = closed).
     */
    int64_t getPosition() const;
    /**
     * @brief Whether the gate was moving when the newest position was saved.
     */
    bool getMoving() const;

private:
    /**
     * @brief One record in flash, 16 bytes.
     */
    struct Record {
        int64_t position;    ///< pulses, 0 = closed
        uint32_t sequence;   ///< goes up by 1 with every record, starts at 1
        uint16_t moving;     ///< 1 = the gate was moving
        uint16_t crc;        ///< checksum of the fields above
    };
    static_assert(sizeof(Record) == 16);

    /**
     * @brief Checksum of a record, without its crc field.
     */
    static uint16_t calculateCrc(const Record& record);

    /**
     * @brief Whether a record is valid and has a higher sequence number than current.
     */
    static bool isNewer(const Record& record, const Record& current);

    /**
     * @brief Read records from flash, starting at record number index.
     */
    bool read(uint32_t index, Record* records, uint32_t count);

    const esp_partition_t* partition = nullptr;
    Record newest = {};       ///< sequence 0 = no record yet
    uint32_t nextIndex = 0;   ///< where the next record goes, counted in records
};

#endif // CONFIG_POSITION_LOG_H
