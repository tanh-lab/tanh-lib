#pragma once

// OSC 1.0 (TANH_NET_OSC): the codec, address patterns, the Router and, with State, the bridge.

#include "osc/Message.h"
#include "osc/Router.h"

// The bridge sends through the UDP transport, which is not built for Emscripten.
#if defined(TANH_STATE_ENABLED) && !defined(THL_PLATFORM_EMSCRIPTEN)
#include "osc/StateOscBridge.h"
#endif
