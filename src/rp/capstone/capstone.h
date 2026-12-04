// Forwarding header so builds whose include paths only contain src/rp (the
// task harness compile line) still reach the vendored Capstone headers. The
// real headers include each other relative to their own directory, so the
// nested includes keep resolving inside third_party.
#pragma once
#include "../../third_party/capstone/include/capstone/capstone.h"
