#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Exports.h>

#include <utility>

namespace thl::inline THL_ABI_NAMESPACE::peripherals::detail {

/// Owns one C library file descriptor (from open()): closes it when destroyed or reset, and a
/// move leaves -1 behind, so exactly one owner closes it. The by-value member of GpioInput and
/// I2cDevice, whose moves are its moves; not API.
class TANH_API FileDescriptor {
public:
    FileDescriptor() noexcept = default;
    /// Takes ownership of @p fd (-1: none).
    explicit FileDescriptor(int fd) noexcept : m_fd(fd) {}
    ~FileDescriptor();  ///< Closes the descriptor held, if any.

    /// Takes over the descriptor of @p other, which is left with none.
    FileDescriptor(FileDescriptor&& other) noexcept : m_fd(other.release()) {}
    /// Closes the descriptor held and takes over the one of @p other, which is left with none.
    FileDescriptor& operator=(FileDescriptor&& other) noexcept;
    FileDescriptor(const FileDescriptor&) = delete;
    FileDescriptor& operator=(const FileDescriptor&) = delete;

    /// The descriptor, or -1.
    [[nodiscard]] int get() const noexcept { return m_fd; }
    /// True while a descriptor is held.
    [[nodiscard]] bool is_open() const noexcept { return m_fd >= 0; }
    /// Gives up ownership without closing: the descriptor, or -1.
    [[nodiscard]] int release() noexcept { return std::exchange(m_fd, -1); }
    /// Closes the descriptor held, if any (unless it is @p fd), and takes ownership of @p fd.
    void reset(int fd = -1) noexcept;

private:
    int m_fd{-1};
};

}  // namespace thl::inline THL_ABI_NAMESPACE::peripherals::detail
