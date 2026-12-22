#ifndef ESP_CRC_H
#define ESP_CRC_H

// Host test stub: the same CRC16 as in the ESP32 ROM.
#include <cstdint>

inline uint16_t esp_crc16_le(uint16_t crc, const uint8_t* data, uint32_t length)
{
    crc = ~crc;
    for (uint32_t i = 0; i < length; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc & 1) ? (crc >> 1) ^ 0x8408 : crc >> 1;
        }
    }
    return ~crc;
}

#endif
