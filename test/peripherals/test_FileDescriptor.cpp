// detail::FileDescriptor owns the descriptor of GpioInput and I2cDevice, whose destructors and
// moves are its own (defaulted): these tests are their fd ownership, run on /dev/null
// descriptors because a real line or bus needs hardware (test_Devices.cpp has that, opt-in).
#include <fcntl.h>
#include <gtest/gtest.h>
#include <tanh/peripherals/detail/FileDescriptor.h>
#include <unistd.h>

#include <utility>

using thl::peripherals::detail::FileDescriptor;

namespace {

int open_null() {
    const int fd = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
    EXPECT_GE(fd, 0);
    return fd;
}

bool is_open(int fd) {
    return ::fcntl(fd, F_GETFD) != -1;
}

}  // namespace

TEST(FileDescriptor, HoldsNothingByDefault) {
    const FileDescriptor none;
    EXPECT_EQ(none.get(), -1);
    EXPECT_FALSE(none.is_open());
}

TEST(FileDescriptor, ClosesWhenDestroyed) {
    const int fd = open_null();
    {
        const FileDescriptor owner(fd);
        EXPECT_TRUE(owner.is_open());
        EXPECT_EQ(owner.get(), fd);
    }
    EXPECT_FALSE(is_open(fd));
}

TEST(FileDescriptor, AMovedFromOwnerDoesNotCloseTheMovedDescriptor) {
    const int fd = open_null();
    FileDescriptor target;
    {
        FileDescriptor source(fd);
        target = FileDescriptor(std::move(source));
        // The moved-from state is what is tested here.
        // NOLINTBEGIN(bugprone-use-after-move,clang-analyzer-cplusplus.Move)
        EXPECT_EQ(source.get(), -1);
        EXPECT_FALSE(source.is_open());
        // NOLINTEND(bugprone-use-after-move,clang-analyzer-cplusplus.Move)
    }  // the moved-from source is destroyed here
    EXPECT_EQ(target.get(), fd);
    EXPECT_TRUE(is_open(fd));
    target.reset();
    EXPECT_FALSE(is_open(fd));
}

TEST(FileDescriptor, MoveAssignmentClosesTheDescriptorItReplaces) {
    const int first = open_null();
    const int second = open_null();
    FileDescriptor a(first);
    FileDescriptor b(second);
    b = std::move(a);
    EXPECT_FALSE(is_open(second));
    EXPECT_TRUE(is_open(first));
    EXPECT_EQ(b.get(), first);
    EXPECT_EQ(a.get(), -1);  // NOLINT(bugprone-use-after-move,clang-analyzer-cplusplus.Move)
}

TEST(FileDescriptor, ReleaseGivesUpOwnershipWithoutClosing) {
    const int fd = open_null();
    {
        FileDescriptor owner(fd);
        EXPECT_EQ(owner.release(), fd);
        EXPECT_FALSE(owner.is_open());
    }
    EXPECT_TRUE(is_open(fd));
    ::close(fd);
}

TEST(FileDescriptor, ResetClosesTheOldDescriptorAndKeepsTheSameOne) {
    const int first = open_null();
    const int second = open_null();
    FileDescriptor owner(first);
    owner.reset(first);  // the same descriptor: not closed
    EXPECT_TRUE(is_open(first));
    owner.reset(second);
    EXPECT_FALSE(is_open(first));
    EXPECT_EQ(owner.get(), second);
}
