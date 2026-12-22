// Host test for PositionLog: find the newest record again after a restart.
// Build and run from KopalGatecontrollerIDF:
//   c++ -std=gnu++20 -Wall -Wextra -I components/config/include -I components/config/test/stubs \
//       components/config/test/position_log_test.cpp components/config/src/position_log.cpp -o /tmp/position_log_test && /tmp/position_log_test
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>

#include "config/position_log.h"
#include "esp_crc.h"

static constexpr uint32_t kRecordSize = 16;
static constexpr uint32_t kPerSector = 256;
static constexpr uint32_t kSectors = 256;
static constexpr uint32_t kRecords = kPerSector * kSectors;

static void eraseFlash()
{
    std::memset(flash, 0xff, sizeof(flash));
}

static void eraseSector(uint32_t sector)
{
    std::memset(flash + sector * 4096, 0xff, 4096);
}

// Start with an empty log and write count records; record n has position n * 10.
static void writeRecords(uint32_t count)
{
    eraseFlash();
    PositionLog log;
    assert(log.begin());
    for (uint32_t n = 1; n <= count; n++) {
        assert(log.write(n * 10, n % 2 == 0));
    }
}

// Restart: a new PositionLog must find record n.
static void expectNewest(uint32_t n)
{
    PositionLog log;
    assert(log.begin());
    assert(log.hasRecord());
    assert(log.getPosition() == n * 10);
    assert(log.getMoving() == (n % 2 == 0));
}

static void testEmpty()
{
    eraseFlash();
    PositionLog log;
    assert(log.begin());
    assert(!log.hasRecord());
}

// Same bytes as read back from the real board on 2026-12-22 (position -100, record 1, moving).
static void testSameBytesAsBoard()
{
    eraseFlash();
    PositionLog log;
    assert(log.begin());
    assert(log.write(-100, true));
    const uint8_t board[16] = {0x9c, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 1, 0, 0, 0, 1, 0, 0xc8, 0xf8};
    assert(std::memcmp(flash, board, sizeof(board)) == 0);
}

// Around the edges of a sector, and a completely full log.
static void testNewestAtEverySpot()
{
    for (const uint32_t count : {1u, 2u, 255u, 256u, 257u, 511u, 512u, 513u, 30000u, kRecords - 1, kRecords}) {
        writeRecords(count);
        expectNewest(count);
    }
}

// After a restart the next record goes behind the newest one.
static void testContinueAfterRestart()
{
    writeRecords(256);
    PositionLog log;
    assert(log.begin());
    assert(log.write(2570, false));
    expectNewest(257);
}

// The ring went round: new records at the start, an erased gap, older records behind it.
static void testWrappedRound()
{
    for (const uint32_t newSectors : {1u, 100u, 254u}) {
        writeRecords(kRecords);
        static uint8_t old[kFlashSize];
        std::memcpy(old, flash, sizeof(flash));

        // Lap 2: put the same records at the start again, with higher numbers, in a log that starts at kRecords
        eraseFlash();
        std::memcpy(flash + kFlashSize - kRecordSize, old + kFlashSize - kRecordSize, kRecordSize);
        for (uint32_t i = 0; i < newSectors * kPerSector - 10; i++) {
            struct { int64_t position; uint32_t sequence; uint16_t moving; uint16_t crc; } r;
            r.sequence = kRecords + 1 + i;
            r.position = static_cast<int64_t>(r.sequence) * 10;
            r.moving = r.sequence % 2 == 0;
            r.crc = esp_crc16_le(0, reinterpret_cast<const uint8_t*>(&r), 14);
            std::memcpy(flash + i * kRecordSize, &r, kRecordSize);
        }
        const uint32_t behindGap = (newSectors + 1) * 4096;
        std::memcpy(flash + behindGap, old + behindGap, kFlashSize - behindGap);
        expectNewest(kRecords + newSectors * kPerSector - 10);
    }
}

// The newest record is the last one of the partition and the gap is at the start.
static void testGapAtStart()
{
    writeRecords(kRecords);
    eraseSector(0);
    eraseSector(1);
    expectNewest(kRecords);
}

// Power cut while writing: the damaged record is skipped.
static void testDamagedNewest()
{
    writeRecords(300);
    flash[299 * kRecordSize] ^= 0x01;
    expectNewest(299);
}

// The first record of a sector is damaged, with good records behind it.
static void testDamagedFirstOfSector()
{
    writeRecords(300);
    flash[256 * kRecordSize] ^= 0x01;
    expectNewest(300);

    writeRecords(20);   // also in the very first sector
    flash[0] ^= 0x01;
    expectNewest(20);
}

// The search only reads the start of each sector and two whole sectors.
static void testReadsLittle()
{
    writeRecords(30000);
    bytesRead = 0;
    expectNewest(30000);
    assert(bytesRead == kSectors * kRecordSize + 2 * 4096);
}

int main()
{
    testEmpty();
    testSameBytesAsBoard();
    testNewestAtEverySpot();
    testContinueAfterRestart();
    testWrappedRound();
    testGapAtStart();
    testDamagedNewest();
    testDamagedFirstOfSector();
    testReadsLittle();
    std::printf("position_log_test: all passed\n");
    return 0;
}
