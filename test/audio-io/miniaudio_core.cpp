// miniaudio's functions for test_AlsaXrunLog.cpp's ma_log, in a build whose tanh_audio_io is a
// shared library: it keeps its own copy of miniaudio to itself (hidden visibility, the symbol
// policy), so the test compiles one of its own. Only miniaudio's core: no device I/O, decoding,
// encoding, generation, node graph, engine or resource manager, so it needs no system library
// and meets nothing of the library's. A static tanh_audio_io gives the test its copy instead
// (test/audio-io/CMakeLists.txt).
#define MINIAUDIO_IMPLEMENTATION
#define MA_NO_DEVICE_IO
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#define MA_NO_RESOURCE_MANAGER
#include "miniaudio.h"  // IWYU pragma: keep (the implementation is what this file is for)
