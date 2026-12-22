// Host test for PositionLog: find the newest record again after a restart, also after power cuts.
// Build and run from KopalGatecontrollerIDF:
//   c++ -std=gnu++20 -Wall -Wextra -I components/config/include -I components/config/test/stubs \
//       components/config/test/position_log_test.cpp components/config/src/position_log.cpp -o /tmp/position_log_test && /tmp/position_log_test
#include <cassert>
#include <cstdio>
#include <cstdlib>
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

// Start with an empty log and write count records; record n has position n * 10.
static void writeRecords(uint32_t count)
{
    eraseFlash();
    PositionLog log;
    assert(log.begin());
    for (uint32_t n = 1; n <= count; n++) {
        assert(log.write(n * 10, n % 2 == 0));
        if (n % 100 == 0) {
            assert(log.eraseAhead());   // the gate stands still now and then
        }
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

// Go round several times. The sectors must wear evenly.
static void testGoesRound()
{
    std::memset(eraseCount, 0, sizeof(eraseCount));
    writeRecords(3 * kRecords + 1000);
    expectNewest(3 * kRecords + 1000);
    for (const uint32_t count : eraseCount) {
        assert(count == 2 || count == 3);
    }
}

// Without standing still there is no erase: writing stops at the old data and does not damage it.
static void testNoErasedSpaceLeft()
{
    writeRecords(kRecords);
    PositionLog log;
    assert(log.begin());
    uint32_t written = 0;
    while (written < kRecords && log.write((kRecords + written + 1) * 10, (written + 1) % 2 == 0)) {
        written++;
    }
    assert(written == 2 * kPerSector);
    expectNewest(kRecords + written);

    PositionLog again;   // standing still makes room again
    assert(again.begin());
    assert(again.write(1, false));
}

// Drive, stop and cut the power at random moments, also in the middle of a write or an erase.
static void testRandomPowerCuts()
{
    std::srand(1);
    eraseFlash();
    uint32_t saved = 0;      // highest record that was completely written
    int cuts = 0;
    while (saved < 3 * kRecords) {
        PositionLog log;
        bytesUntilPowerCut = std::rand() % 40000;
        assert(log.begin());
        // A record that was being written at the cut may just have been completed.
        const uint32_t found = log.hasRecord() ? log.getPosition() / 10 : 0;
        assert(found == saved || found == saved + 1);
        saved = found;
        while (bytesUntilPowerCut > 0) {
            for (int i = 0; i < 90 && bytesUntilPowerCut > 0; i++) {
                assert(log.write((saved + 1) * 10, (saved + 1) % 2 == 0));
                if (bytesUntilPowerCut > 0) {
                    saved++;
                }
            }
            if (bytesUntilPowerCut > 0) {
                assert(log.eraseAhead());
            }
        }
        cuts++;
    }
    bytesUntilPowerCut = -1;
    std::printf("  %d power cuts in %u records\n", cuts, saved);
}

// Power cut while writing: the damaged record is skipped, and the next one goes behind it.
static void testDamagedNewest()
{
    for (const uint32_t count : {300u, 257u, 256u}) {   // in the middle, first and last of a sector
        writeRecords(count);
        flash[(count - 1) * kRecordSize] ^= 0x01;
        expectNewest(count - 1);

        PositionLog log;
        assert(log.begin());
        assert(log.write(count * 10, count % 2 == 0));
        expectNewest(count);
    }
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

// The search does not read the whole log of 1 MB.
static void testReadsLittle()
{
    writeRecords(30000);
    bytesRead = 0;
    expectNewest(30000);
    assert(bytesRead < 25000);
}

int main()
{
    testEmpty();
    testSameBytesAsBoard();
    testNewestAtEverySpot();
    testContinueAfterRestart();
    testGoesRound();
    testNoErasedSpaceLeft();
    testRandomPowerCuts();
    testDamagedNewest();
    testDamagedFirstOfSector();
    testReadsLittle();
    std::printf("position_log_test: all passed\n");
    return 0;
}
