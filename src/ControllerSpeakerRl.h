// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Controller speaker of Rubylight-protocol hosts, such as Moonshine. The host
// lists the control messages it knows in its DESCRIBE answer, for example
// "a=x-rl-control:0x5533,0x5534,0x5535".
//
// - 0x5533, host to client: speaker PCM, with the header of ML_HAPTICS_PACKET_TYPE
//   (check it with MlHapticsValidate()). The sequence starts at 0 for each pad
//   that the host creates, and does not advance during silence.
// - 0x5534, client to host: microphone PCM. Not implemented here.
// - 0x5535, both ways: the state of a pad's sound. The host sends the speaker
//   only for 4 seconds after a report, so the client repeats it. Reports are
//   reliable, so one every 3 seconds is enough.
#define ML_RL_SPEAKER_PACKET_TYPE 0x5533
#define ML_RL_AUDIO_STATUS_PACKET_TYPE 0x5535
#define ML_RL_AUDIO_STATUS_SIZE 8
#define ML_RL_AUDIO_STATUS_PLAYS 0x01
#define ML_RL_AUDIO_STATUS_INTERVAL_MS 3000

// Payload: version=1, operation=1 (client state), controller, flags, reserved=0.
static inline void MlRlAudioStatusBuild(uint8_t p[ML_RL_AUDIO_STATUS_SIZE], uint8_t controller, uint8_t flags) {
  memset(p, 0, ML_RL_AUDIO_STATUS_SIZE);
  p[0] = 1;
  p[1] = 1;
  p[2] = controller;
  p[4] = flags;
}

// Whether the host offers both the speaker and the report that starts it.
static inline int MlRlSpeakerOffered(const char* sdp) {
  static const char prefix[] = "a=x-rl-control:";
  const size_t idLength = 6; // 0x5533
  while (sdp) {
    if (strncmp(sdp, prefix, sizeof(prefix) - 1) == 0) {
      const char* id = sdp + sizeof(prefix) - 1;
      int speaker = 0, status = 0;
      for (;;) {
        const size_t length = strcspn(id, ",\r\n");
        if (length == idLength) {
          speaker |= strncmp(id, "0x5533", idLength) == 0;
          status |= strncmp(id, "0x5535", idLength) == 0;
        }
        if (id[length] != ',') break;
        id += length + 1;
      }
      return speaker && status;
    }
    sdp = strchr(sdp, '\n');
    if (sdp) ++sdp;
  }
  return 0;
}
