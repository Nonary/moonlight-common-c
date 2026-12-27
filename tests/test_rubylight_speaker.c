// Controller speaker of Rubylight-protocol hosts (Moonshine): SDP offer, 0x5533 PCM, and the
// 0x5535 report that the host needs every few seconds to keep sending it.
#include "../src/ControlStream.c"

#include <stdio.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); return 1; } } while (0)

static struct {
    int calls;
    uint16_t slot, flags, frames;
    uint64_t owner, position;
    uint32_t generation, sequence;
    uint8_t firstByte;
} got;

static void speaker(uint16_t slot, uint64_t owner, uint32_t generation, uint32_t sequence,
                    uint64_t position, uint16_t flags, const uint8_t* pcm, uint16_t frames) {
    got.calls++;
    got.slot = slot; got.owner = owner; got.generation = generation; got.sequence = sequence;
    got.position = position; got.flags = flags; got.frames = frames; got.firstByte = pcm[0];
}

// A 2.5 ms block, as Moonshine sends it.
static uint8_t block[12 + 120 * 4];
static size_t makeBlock(uint8_t pad, uint32_t sequence) {
    memset(block, 0x11, sizeof(block));
    block[0] = 1; block[1] = 1; block[2] = pad; block[3] = 0;
    block[4] = (uint8_t)sequence; block[5] = (uint8_t)(sequence >> 8);
    block[6] = (uint8_t)(sequence >> 16); block[7] = (uint8_t)(sequence >> 24);
    block[8] = 120; block[9] = 0; block[10] = 0; block[11] = 0;
    return sizeof(block);
}

static int testOffer(void) {
    // The line of Moonshine's DESCRIBE answer.
    CHECK(MlRlSpeakerOffered("v=0\na=x-rl-audio.codecs:3\n"
        "a=x-rl-control:0x5532,0x5547,0x5531,0x5533,0x5534,0x5535,0x5538\n"));
    CHECK(MlRlSpeakerOffered("a=x-rl-control:0x5533,0x5535\r\na=other:1\r\n"));
    CHECK(MlRlSpeakerOffered("a=x-rl-control:0x5535,0x5533"));
    // Both messages are needed: the host only plays for a client that reports its pad.
    CHECK(!MlRlSpeakerOffered("a=x-rl-control:0x5533,0x5534\n"));
    CHECK(!MlRlSpeakerOffered("a=x-rl-control:0x5535\n"));
    CHECK(!MlRlSpeakerOffered("a=x-rl-control:0x55330,0x5535\n"));
    CHECK(!MlRlSpeakerOffered("a=x-rl-controls:0x5533,0x5535\n"));
    CHECK(!MlRlSpeakerOffered("a=x-rl-control:0x5533\na=y:0x5535\n"));
    CHECK(!MlRlSpeakerOffered("a=x-rl-control:\na=x-rl-roaming:1\n"));
    CHECK(!MlRlSpeakerOffered(""));
    CHECK(!MlRlSpeakerOffered(NULL));
    return 0;
}

static int testReceive(void) {
    size_t size = makeBlock(2, 5);
    ControllerSpeakerPcmCallback = speaker;
    RlSpeakerOffered = true;
    rlSpeakerReset();

    // No pad plays its speaker yet.
    rlSpeakerReceive(block, size);
    CHECK(got.calls == 0);

    rlSpeakerSetOwner(2, 77);
    rlSpeakerReceive(block, size);
    CHECK(got.calls == 1 && got.slot == 2 && got.owner == 77 && got.sequence == 5);
    CHECK(got.position == 5 * 120 && got.flags == 0 && got.frames == 120 && got.firstByte == 0x11);
    CHECK(got.generation != 0);
    const uint32_t first = got.generation;

    // Late blocks keep their generation: the renderer drops them by sequence.
    makeBlock(2, 9); rlSpeakerReceive(block, size);
    makeBlock(2, 8); rlSpeakerReceive(block, size);
    CHECK(got.calls == 3 && got.sequence == 8 && got.generation == first);

    // The host counts from zero again after it creates the pad anew.
    makeBlock(2, 5000); rlSpeakerReceive(block, size);
    CHECK(got.generation == first);
    makeBlock(2, 0); rlSpeakerReceive(block, size);
    CHECK(got.generation == first + 1 && got.position == 0);

    // A wrapped sequence is not a restart.
    rlSpeakerSetOwner(3, 5);
    makeBlock(3, UINT32_MAX); rlSpeakerReceive(block, size);
    const uint32_t wrapped = got.generation;
    makeBlock(3, 0); rlSpeakerReceive(block, size);
    CHECK(got.generation == wrapped && got.position == (uint64_t)UINT32_MAX * 120 + 120);

    // A new local renderer starts a new generation, and pads do not share theirs.
    rlSpeakerSetOwner(2, 78);
    makeBlock(2, 1); rlSpeakerReceive(block, size);
    CHECK(got.owner == 78 && got.generation == first + 2);

    // Malformed blocks, and hosts that did not offer the message.
    int calls = got.calls;
    makeBlock(2, 2);
    rlSpeakerReceive(block, size - 1);
    rlSpeakerReceive(block, 3);
    block[0] = 2; rlSpeakerReceive(block, size);
    makeBlock(16, 2); rlSpeakerReceive(block, size);
    makeBlock(2, 2);
    RlSpeakerOffered = false; rlSpeakerReceive(block, size); RlSpeakerOffered = true;
    ControllerSpeakerPcmCallback = NULL; rlSpeakerReceive(block, size); ControllerSpeakerPcmCallback = speaker;
    CHECK(got.calls == calls);

    // Generations keep growing over a reconnect: the renderer may outlive it.
    rlSpeakerReset();
    rlSpeakerSetOwner(2, 78);
    makeBlock(2, 0); rlSpeakerReceive(block, size);
    CHECK(got.generation > first + 2);
    return 0;
}

static int testReports(void) {
    uint8_t reports[MAX_GAMEPADS][ML_RL_AUDIO_STATUS_SIZE];
    const uint8_t pad2[] = {1, 1, 2, 0, 1, 0, 0, 0};
    const uint8_t pad5[] = {1, 1, 5, 0, 1, 0, 0, 0};
    RlSpeakerOffered = true;
    rlSpeakerReset();

    CHECK(rlSpeakerDueReports(1000, reports) == 0);
    // A pad is reported at once, then every 3 seconds.
    rlSpeakerSetOwner(2, 77);
    CHECK(rlSpeakerDueReports(1100, reports) == 1 && memcmp(reports[0], pad2, sizeof(pad2)) == 0);
    CHECK(rlSpeakerDueReports(1200, reports) == 0);
    CHECK(rlSpeakerDueReports(4099, reports) == 0);
    CHECK(rlSpeakerDueReports(4100, reports) == 1);
    // Another pad does not wait for the next report.
    rlSpeakerSetOwner(5, 78);
    CHECK(rlSpeakerDueReports(4200, reports) == 2);
    CHECK(memcmp(reports[0], pad2, sizeof(pad2)) == 0 && memcmp(reports[1], pad5, sizeof(pad5)) == 0);
    // Neither does a new renderer on a known pad: the host may have created the pad anew.
    rlSpeakerSetOwner(5, 79);
    CHECK(rlSpeakerDueReports(4300, reports) == 2);
    // Unplugged pads are not reported.
    rlSpeakerSetActivePads(1 << 5);
    CHECK(rlSpeakerDueReports(7300, reports) == 1 && memcmp(reports[0], pad5, sizeof(pad5)) == 0);
    rlSpeakerSetOwner(5, 0);
    CHECK(rlSpeakerDueReports(10300, reports) == 0);
    // Nothing goes to a host without the message.
    rlSpeakerSetOwner(2, 80);
    RlSpeakerOffered = false;
    CHECK(rlSpeakerDueReports(13300, reports) == 0);
    return 0;
}

int main(void) {
    if (testOffer() || testReceive() || testReports()) return 1;
    puts("PASS: Rubylight controller speaker offer, PCM and reports");
    return 0;
}
