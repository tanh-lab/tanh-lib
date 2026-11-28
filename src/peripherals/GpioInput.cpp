#include <tanh/core/AbiNamespace.h>
#include <tanh/peripherals/GpioInput.h>
#include <tanh/peripherals/detail/FileDescriptor.h>

#include <chrono>
#include <optional>
#include <stdexcept>
#include <string>

#if defined(THL_PLATFORM_LINUX)
#include <fcntl.h>
#include <linux/gpio.h>
#include <sys/ioctl.h>
#include <sys/poll.h>
#include <sys/types.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <system_error>
#include <thread>
#endif

namespace thl::inline THL_ABI_NAMESPACE::peripherals {

#if defined(THL_PLATFORM_LINUX)

GpioInput::GpioInput(const std::string& chip_path,
                     unsigned line,
                     const GpioInputSettings& settings) {
    // Only for the request: the line gets a descriptor of its own, which stays valid.
    const detail::FileDescriptor chip(::open(chip_path.c_str(), O_RDONLY | O_CLOEXEC));
    if (!chip.is_open()) {
        const int error = errno;
        throw std::system_error(error,
                                std::generic_category(),
                                "GpioInput: could not open " + chip_path);
    }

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

    if (::ioctl(chip.get(), GPIO_V2_GET_LINE_IOCTL, &request) < 0) {
        const int error = errno;
        throw std::system_error(
            error,
            std::generic_category(),
            "GpioInput: could not request line " + std::to_string(line) + " of " + chip_path);
    }
    m_fd.reset(request.fd);
}

bool GpioInput::read() const {
    if (!m_fd.is_open()) { throw std::runtime_error("GpioInput: no line (moved from)"); }
    gpio_v2_line_values values{};
    values.mask = 1;
    if (::ioctl(m_fd.get(), GPIO_V2_LINE_GET_VALUES_IOCTL, &values) < 0) {
        const int error = errno;
        throw std::system_error(error,
                                std::generic_category(),
                                "GpioInput: could not read the line");
    }
    return (values.bits & 1u) != 0;
}

std::optional<bool> GpioInput::wait_for_edge(std::chrono::milliseconds timeout) {
    if (!m_fd.is_open()) { return std::nullopt; }
    pollfd descriptor{.fd = m_fd.get(), .events = POLLIN, .revents = 0};
    const int ready = ::poll(&descriptor, 1, static_cast<int>(timeout.count()));
    if (ready == 0 || (ready < 0 && errno == EINTR)) { return std::nullopt; }
    if (ready < 0 || (descriptor.revents & POLLIN) == 0) {
        // The line is gone (POLLERR, POLLHUP): wait out the timeout, so that a caller's
        // loop does not spin.
        std::this_thread::sleep_for(timeout);
        return std::nullopt;
    }
    gpio_v2_line_event event{};
    if (::read(m_fd.get(), &event, sizeof(event)) != static_cast<ssize_t>(sizeof(event))) {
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

bool GpioInput::read() const {
    throw std::runtime_error("GpioInput: GPIO character devices are only available on Linux");
}

std::optional<bool> GpioInput::wait_for_edge(std::chrono::milliseconds /*timeout*/) {
    return std::nullopt;
}

#endif

// The line is the descriptor's: closing it releases the line, a move moves it.
GpioInput::~GpioInput() = default;
GpioInput::GpioInput(GpioInput&& other) noexcept = default;
GpioInput& GpioInput::operator=(GpioInput&& other) noexcept = default;

}  // namespace thl::inline THL_ABI_NAMESPACE::peripherals
