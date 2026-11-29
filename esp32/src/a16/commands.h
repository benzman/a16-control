// Command names -> codes, same names as the Python library and the HA services.
#pragma once

#include "a16_protocol.h"

namespace a16 {

// IR key names ("menu"), command names ("power_on"), "source_<id>",
// "preset_a_<n>", "preset_b_<n>", "speaker_<n>" and raw "0xNN".
// Returns the command code, or -1 if the name is unknown.
int resolveCommand(const char* name);

const Speaker* speakerById(int id);
const Named* sourceByLabel(const char* label);  // label as reported in IN=

}  // namespace a16
