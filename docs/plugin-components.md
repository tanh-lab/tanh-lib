# Plugin components

Use C++20 and CMake 3.25 or newer. These options default to OFF. Each enables its
dependencies. For distributable bundles build static libraries with
`-DBUILD_SHARED_LIBS=OFF` so the product does not depend on a development dylib.

| Option | Target | Responsibility |
| --- | --- | --- |
| TANH_BUILD_PLATFORM | tanh::Platform | Storage paths, shared containers, reveal, UI dispatch, delayed tasks and repeating timers |
| TANH_BUILD_GUI | tanh::GUI | Desktop windows, open/save and message dialogs |
| TANH_BUILD_WEBVIEW | tanh::WebView | Bundled resources, JSON bindings, JavaScript evaluation, view attachment |
| TANH_BUILD_PLUGIN | tanh::Plugin | Processor, editor, parameter, transport and host interfaces |
| TANH_BUILD_CLAP | tanh::CLAP | CLAP audio ports, MIDI 1, MPE, MIDI 2, automation, latency and stream state |
| TANH_BUILD_AUV3 | tanh::AUv3 | Apple extension format through clap-wrapper, requires Xcode |

The GUI chain is independent of the processor chain. CLAP and AUv3 can be headless.
AUv3 is an interface target. Its extension source and bundle rules come from the
pinned clap-wrapper. The build-tree helper `tanh_add_plugin` takes the arguments
of `make_clapfirst_plugins`, supplies the entry point, and links the implementation
library to the adapter. Use `add_subdirectory` for bundle generation. Installed
packages provide component libraries and headers.

On Linux, the standalone example needs X11 and either JACK or PipeWire
development headers. Install ALSA development headers to enable MIDI. For
example, on Ubuntu install `libx11-dev libjack-jackd2-dev libasound2-dev`.
Set `TANH_WITH_EXAMPLES=OFF` for a plugin-only build without a standalone host.

## Try a plugin

From the tanh-lib root on macOS, with Ninja installed, run

```sh
cmake -S . -B build/gain -G Ninja -DBUILD_SHARED_LIBS=OFF \
  -DTANH_BUILD_CLAP=ON -DTANH_WITH_EXAMPLES=ON -DTANH_WITH_TESTS=OFF
cmake --build build/gain --target tanh_gain_clap tanh_gain_standalone tanh_plugin_smoke
build/gain/examples/plugin/tanh_plugin_smoke \
  build/gain/examples/plugin/TanhGain.clap/Contents/MacOS/TanhGain
```

See `examples/plugin/Gain.cpp` for the one product definition per entry point.
The smoke host checks rendering at an automation boundary and state round trips with
partial stream reads and writes. The example uses a stereo effect. Set
`m_input_channels` and `m_output_channels` for the main buses. Instruments opt
into input with `m_instrument_input` and must handle a null input when disconnected.
Set `m_midi` plus `m_midi2` or `m_mpe` to advertise additional dialects. MIDI 2
packets arrive in `midi2()` as host-order words. Transport positions refer to
the current segment. Honor `m_has_beat` even for negative beats and use the
previous tempo estimate for `m_continue_beat`.

## Processor lifecycle

A nonzero initial `m_width` and `m_height` advertise an editor. The processor
owns state independently of editor attachment. Pair each successful `prepare()`
with `release()`. A reset clears pending notes, transient DSP and automation
history while keeping the processor prepared. AU resets are coalesced and
delivered on the next render before the timestamp cache is consulted.

`main_thread()` can run concurrently with audio. Use `Host::request_callback()`
to schedule it. Keep `process()`, `reset()`, parameter reads and writes, and
flush handling free of allocation, blocking and UI calls. For persisted edits
outside parameter automation, call `Host::mark_state_dirty()` on the main thread.
Return the tail in samples from `tail_samples()` and notify changes with
`Host::tail_changed()` on the audio thread. Values at or above `INT32_MAX`
denote an infinite tail.

Request a restart on the main thread when latency changes. CLAP reports the
new value at the next activation. The bundled AUv3 reads live latency on its
main queue and notifies the host via KVO. The AU host retains control of render
resource allocation. A restart request does not rebuild buses or reload the plugin.

Keep parameter descriptors and strings stable for the instance lifetime.
`m_module` groups parameters and `m_unit` supplies the text suffix. Set
`m_stepped` for integer-valued parameters and `m_automatable` to control host
automation. AU ramps become CLAP points at the start, every 16 samples within
each segment and at the exact end. A new point or ramp supersedes the old one.
This is a stepped approximation between endpoints.

## AUv3 build and validation

The Apple build copies the pinned wrapper into the build tree. CMake applies
`cmake/patches/clap-wrapper-auv3.patch` with zero fuzz. When changing the pin,
review the patch against upstream and rerun the tests. The source checkout
stays untouched, including when using a FetchContent override.

Each render starts with silent input until the host supplies valid data.
Render and idle parameter flush are mutually exclusive. On contention the
render returns `kAudioUnitErr_CannotDoInCurrentContext` immediately. The host
may drop that block. The input event budget is 8192 per block including ramp
points. Exceeding it resets transient DSP and returns an error so a lost
note-off cannot leave a voice sounding. The automation output queue propagates
backpressure to the CLAP adapter for retry. The processor interface accepts
MIDI 1 and MIDI 2 channel messages and has no SysEx callback.

Run the macOS tests without installing an extension or registering a component.

```sh
cmake -S . -B build/plugin-tests -G Xcode -DBUILD_SHARED_LIBS=OFF \
  -DTANH_BUILD_AUV3=ON -DTANH_WITH_TESTS=ON -DTANH_WITH_EXAMPLES=OFF
cmake --build build/plugin-tests --config Debug --target tanh_gain_auv3 tanh_gain_clap \
  tanh_plugin_smoke tanh_plugin_transport_test tanh_plugin_lifecycle_test \
  tanh_auv3_render_test tanh_auv3_unit_test
ctest --test-dir build/plugin-tests -C Debug -R '^Plugin\.' --no-tests=error --output-on-failure
```

`Plugin.AUv3Unit` instantiates the Apple audio unit using the same static entry
as iOS. `Plugin.AUv3Render` exercises the render adapter directly, including
disconnected input, repeated timestamps, interrupted ramps and event overflow.
Run device and DAW tests separately for process isolation and host scheduling.

## UI integration

`cmake/plugin-components.cmake` selects the source files for each platform.
Keep window management in `src/gui/window`, file pickers in `src/gui/dialogs`,
and native view attachment in `src/webview`. Desktop targets share CHOC window
and WebView code. Android and browser targets share callback handling and
provide their own host integrations. Keep OS headers out of the public API.

Call `platform::initialize_ui` on the UI thread. The app or DAW drives its event
loop. Window and view creation, attachment, evaluation and destruction run on that
thread. Each resource callback returns bytes and a MIME type. Supply a document
for `/`. Bindings receive a JSON argument array and return a JSON value.
Only expose trusted bundled resources to privileged bindings.

Desktop uses CHOC internally. Linux needs GTK 3 and WebKitGTK 4.1 for WebView
and an X11 host for plugin embedding. iOS uses WKWebView and UIKit. Pass an
NSWindow or UIViewController as the Apple dialog parent. On iOS an export
requires a file already written to the supplied path. Opening imports a copy.

### Repeating timers

Keep a `thl::platform::Timer` alive on the UI thread. Call
`timer.start(16, callback)` with a positive interval in milliseconds. Starting it
again replaces the previous callback. The next interval starts when the current
callback returns. Stopping, restarting or destroying a timer inside its callback
is safe. Timers depend on the UI event loop. Keep audio scheduling on the audio thread.

### Android

Include `android/java/tanhlab/tanhlib/ui/UiBridge.java` in the app's Java
sources and merge `android/consumer-rules.pro` into its R8 rules. The installed
package puts these under `share/tanh/android`. No AndroidX dependency is needed.

After loading your native library, call one initializer on the main thread in
`Activity.onCreate`. Pass the current JNI environment and Activity. Each entry
point also initializes the components below it. Check its boolean result.

| Highest component linked | Initializer |
| --- | --- |
| Platform | `thl::platform::initialize_android(env, activity)` |
| GUI | `thl::gui::initialize_android_gui(env, activity)` |
| WebView | `thl::gui::initialize_android_webview(env, activity)` |

Initialize before starting workers. Repeat on Activity recreation to refresh
the weak Activity reference. Attach `view.handle()` to a Java ViewGroup with
`gui::attach_view` and destroy the C++ view on the UI thread during Activity
teardown. Use a FrameLayout for the host. A WebView resource request may run
on a background thread after closing starts. Fetch from immutable owned data
and avoid capturing a raw editor pointer. JavaScript bindings run on the UI thread.

The Storage Access Framework picker copies selected content into unique cache
directories. Persist any files you need before the cache is purged. For export
write the source file first, set `FileRequest::save` and pass the source path.
A successful export reports that source path. Cancellation returns an empty list.
Application data uses the app's private files directory.

### Emscripten

Call `thl::gui::initialize_browser_webview()` after the document body exists.
For smaller builds use `thl::gui::initialize_browser_gui()` or
`thl::platform::initialize_browser()`. Run on the browser main thread.
The browser implementation attaches a same-origin iframe to the body.
To reparent it, pass a null-terminated CSS selector as the parent argument.
Reparenting can reload the page on browsers without `moveBefore`.

The resource callback supplies the root HTML and local script, stylesheet,
image and source URLs referenced directly by that document. Bundle nested
imports and dynamic assets separately. Only load trusted content. The iframe
has access to the parent document. Applications with a restrictive CSP must
allow the embedded scripts and blob URLs they use.

Call file selection from a user gesture. Imports land in the Emscripten virtual
filesystem. Save exports an existing file via the browser download mechanism.
Success means the download was requested. Browser APIs cannot confirm that the
user saved the file. The default filesystem is in memory.

### Lifecycle tests

Configure with `-DTANH_BUILD_WEBVIEW=ON -DTANH_UI_LIFECYCLE_TEST=ON` and build
`tanh_ui_lifecycle`. The desktop test needs a graphical session. It opens two
windows, loads bundled HTML and JavaScript, exercises timer replacement and
cancellation, and checks a JavaScript round trip. On macOS and Linux it also
opens and cancels native open and save panels. Run on Linux under a display
server, for example `xvfb-run -a ./tanh_ui_lifecycle`. With tests enabled the
desktop test is registered as `UI.Lifecycle`.

For iOS, build the same target with the Xcode generator and the simulator SDK.
The test app shows the bridge result and timer status. Choose a file or cancel
the document picker to check its callback. On Web, use `emcmake cmake`, build
the target, serve the build directory over HTTP and open
`tanh_ui_lifecycle.html`. A successful run displays “UI lifecycle passed”.
