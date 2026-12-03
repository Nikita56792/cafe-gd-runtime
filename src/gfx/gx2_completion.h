#pragma once
#include <gx2/event.h>

// Cemu 2.6 exports GX2DrawDone as void although WUT declares BOOL. Its
// return register cannot prove completion. Check the actual submitted/retired
// timestamps after the drain on both Cemu and physical hardware.
inline bool gx2DrainCompleted() {
    GX2DrawDone();
    const OSTime submitted=GX2GetLastSubmittedTimeStamp();
    return GX2GetRetiredTimeStamp()>=submitted;
}
