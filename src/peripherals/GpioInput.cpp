#include <tanh/core/AbiNamespace.h>
#include <tanh/peripherals/GpioInput.h>

#include <chrono>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#if defined(THL_PLATFORM_LINUX)
#include <fcntl.h>
#include <linux/gpio.h>
#include <sys/ioctl.h>
#include <sys/poll.h>
#include <sys/types.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <thread>
#endif

namespace thl::inline THL_ABI_NAMESPACE::peripherals {

#if defined(THL_PLATFORM_LINUX)

namespace {

std::string describe_errno(const std::string& what) {
    return "GpioInput: " + what + ": " + std::strerror(errno);
}

}  // namespace

GpioInput::GpioInput(const std::string& chip_path,
                     unsigned line,
                     const GpioInputSettings& settings) {
    const int chip_fd = ::open(chip_path.c_str(), O_RDONLY | O_CLOEXEC);
    if (chip_fd < 0) { throw std::runtime_error(describe_errno("could not open " + chip_path)); }

    gpio_v2_line_request request{};
    request.offsets[0] = line;
    request.num_lines = 1;
    // Both edges, so wait_for_edge() sees every change; with ACTIVE_LOW the kernel reports
    // levels and edges in logical terms (rising = became active).
    request.config.flags =
        GPIO_V2_LINE_FLAG_INPUT | GPIO_V2_LINE_FLAG_EDGE_RISING | GPIO_V2_LINE_FLAG_EDGE_FALLING;
    if (settings.m_active_low) { request.config.flags |= GPIO_V2_LINE_FLAG_ACTIVE_LOW; }
    switch (settings.m_bias) {
        case Bias::None: request.config.flags |= GPIO_V2_LINE_FLAG_BIAS_DISABLED; break;
        case Bias::PullUp: request.config.flags |= GPIO_V2_LINE_FLAG_BIAS_PULL_UP; break;
        case Bias::PullDown: request.config.flags |= GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN; break;
    }
    if (settings.m_debounce_us > 0) {
        request.config.num_attrs = 1;
        request.config.attrs[0].attr.id = GPIO_V2_LINE_ATTR_ID_DEBOUNCE;
        request.config.attrs[0].attr.debounce_period_us = settings.m_debounce_us;
        request.config.attrs[0].mask = 1;  // the request's only line
    }
    std::strncpy(request.consumer, "tanh", sizeof(request.consumer) - 1);

    const int result = ::ioctl(chip_fd, GPIO_V2_GET_LINE_IOCTL, &request);
    const std::string error =
        result < 0
            ? describe_errno("could not request line " + std::to_string(line) + " of " + chip_path)
            : std::string{};
    ::close(chip_fd);  // the line's own descriptor stays valid
    if (result < 0) { throw std::runtime_error(error); }
    m_fd = request.fd;
}

GpioInput::~GpioInput() {
    if (m_fd >= 0) { ::close(m_fd); }
}

bool GpioInput::read() const {
    if (m_fd < 0) { throw std::runtime_error("GpioInput: no line (moved from)"); }
    gpio_v2_line_values values{};
    values.mask = 1;
    if (::ioctl(m_fd, GPIO_V2_LINE_GET_VALUES_IOCTL, &values) < 0) {
        throw std::runtime_error(describe_errno("could not read the line"));
    }
    return (values.bits & 1u) != 0;
}

std::optional<bool> GpioInput::wait_for_edge(std::chrono::milliseconds timeout) {
    if (m_fd < 0) { return std::nullopt; }
    pollfd descriptor{.fd = m_fd, .events = POLLIN, .revents = 0};
    const int ready = ::poll(&descriptor, 1, static_cast<int>(timeout.count()));
    if (ready == 0 || (ready < 0 && errno == EINTR)) { return std::nullopt; }
    if (ready < 0 || (descriptor.revents & POLLIN) == 0) {
        // The line is gone (POLLERR, POLLHUP): wait out the timeout, so that a caller's
        // loop does not spin.
        std::this_thread::sleep_for(timeout);
        return std::nullopt;
    }
    gpio_v2_line_event event{};
    if (::read(m_fd, &event, sizeof(event)) != static_cast<ssize_t>(sizeof(event))) {
        return std::nullopt;
    }
    return event.id == GPIO_V2_LINE_EVENT_RISING_EDGE;
}

#else

GpioInput::GpioInput(const std::string& /*chip_path*/,
                     unsigned /*line*/,
                     const GpioInputSettings& /*settings*/) {
    throw std::runtime_error("GpioInput: GPIO character devices are only available on Linux");
}

GpioInput::~GpioInput() = default;

bool GpioInput::read() const {
    throw std::runtime_error("GpioInput: GPIO character devices are only available on Linux");
}

std::optional<bool> GpioInput::wait_for_edge(std::chrono::milliseconds /*timeout*/) {
    return std::nullopt;
}

#endif

GpioInput::GpioInput(GpioInput&& other) noexcept : m_fd(std::exchange(other.m_fd, -1)) {}

GpioInput& GpioInput::operator=(GpioInput&& other) noexcept {
    if (this != &other) {
        const GpioInput released(std::move(*this));
        m_fd = std::exchange(other.m_fd, -1);
    }
    return *this;
}

}  // namespace thl::inline THL_ABI_NAMESPACE::peripherals
