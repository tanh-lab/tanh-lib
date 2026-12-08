#include <tanh/core/AbiNamespace.h>
#include <tanh/peripherals/detail/FileDescriptor.h>

#include <utility>

#if defined(THL_PLATFORM_WINDOWS)
#include <io.h>
#else
#include <unistd.h>
#endif

namespace thl::inline THL_ABI_NAMESPACE::peripherals::detail {

FileDescriptor::~FileDescriptor() {
    reset();
}

FileDescriptor& FileDescriptor::operator=(FileDescriptor&& other) noexcept {
    if (this != &other) { reset(other.release()); }
    return *this;
}

void FileDescriptor::reset(int fd) noexcept {
    const int previous = std::exchange(m_fd, fd);
    if (previous < 0 || previous == fd) { return; }
#if defined(THL_PLATFORM_WINDOWS)
    ::_close(previous);
#else
    ::close(previous);
#endif
}

}  // namespace thl::inline THL_ABI_NAMESPACE::peripherals::detail
