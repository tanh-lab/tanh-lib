#pragma once

// tanh::Net: the parts this build has (TANH_NET_HTTP, TANH_NET_OSC).

#include "net/Endpoint.h"

// The UDP transport is not built for Emscripten.
#if !defined(THL_PLATFORM_EMSCRIPTEN)
#include "net/Udp.h"
#endif

#if defined(TANH_NET_HTTP_ENABLED)
#include "net/AndroidHttp.h"
#include "net/AssetStore.h"
#include "net/HttpClient.h"
#include "net/Sha256.h"
#endif

#if defined(TANH_NET_OSC_ENABLED)
#include "net/osc.h"
#endif
