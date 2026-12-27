//
// OpenDescriptors.h
// AES67 core - test support
//
#pragma once

#include <fcntl.h>

namespace AES67 {
namespace TestSupport {

/// How many descriptors this process has open, of the first thousand: what is
/// never closed shows in the difference. What is closed twice does not, unless
/// something else has got its number in between.
inline int openDescriptors() {
    int open = 0;
    for (int fd = 0; fd < 1000; ++fd) open += ::fcntl(fd, F_GETFD) >= 0 ? 1 : 0;
    return open;
}

} // namespace TestSupport
} // namespace AES67
