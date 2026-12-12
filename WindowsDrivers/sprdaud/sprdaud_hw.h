#pragma once
#include <ntddk.h>

#ifdef __cplusplus
extern "C" {
#endif

NTSTATUS SprdAudHwInit(void);
void SprdAudHwCleanup(void);

/* Safe at <= DISPATCH_LEVEL: signals the serialized hardware worker thread to
 * start or stop the UMS9230 speaker audio path without UAF/race hazards. */
void SprdAudHwRequestStream(BOOLEAN Run, ULONG SampleRate, ULONG Channels, ULONG BitsPerSample);

/* Called from 5ms WaveRT timer callback at DISPATCH_LEVEL to feed VBC FIFO. */
void SprdAudHwFeedPcm(const SHORT *StereoPcm, ULONG Frames);

/* Called from Topology property handlers when Volume/Mute slider moves. */
void SprdAudHwSetVolume(ULONG Channel, LONG DbFixed16_16);
LONG SprdAudHwGetVolume(ULONG Channel);
void SprdAudHwSetMute(BOOLEAN Muted);
BOOLEAN SprdAudHwGetMute(void);

void SprdAudLogVal(PCWSTR Name, ULONG Val);

#ifdef __cplusplus
}
#endif
