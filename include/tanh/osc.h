#pragma once

#include "osc/Dispatcher.h"
#include "osc/Endpoint.h"
#include "osc/Message.h"

// The transport, and with it the State bridge, is not built for Emscripten.
#if !defined(THL_PLATFORM_EMSCRIPTEN)
#include "osc/Udp.h"
#if defined(TANH_STATE_ENABLED)
#include "osc/StateOscBridge.h"
#endif
#endif
