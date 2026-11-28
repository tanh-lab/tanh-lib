#pragma once

// tanh::Net: the parts this build has. TANH_NET_ENABLED alone does not mean HTTP: that is
// TANH_NET_HTTP_ENABLED (and OSC is TANH_NET_OSC_ENABLED).

#include "net/Endpoint.h"
#include "net/Sha256.h"

// The UDP transport is not built for Emscripten.
#if !defined(THL_PLATFORM_EMSCRIPTEN)
#include "net/Udp.h"
#endif

#if defined(TANH_NET_HTTP_ENABLED)
#include "net/AndroidHttp.h"
#include "net/AssetStore.h"
#include "net/HttpClient.h"
#endif

#if defined(TANH_NET_OSC_ENABLED)
#include "net/osc.h"
#endif
