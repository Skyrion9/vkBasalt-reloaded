#pragma once

#include <string>

namespace vkBasalt
{
    // MD5 (RFC 1321) of input as 32 lowercase hex characters. Used to fingerprint game executables and to make
    // config ids unique, not for security.
    std::string md5Hash(const std::string& input);
} // namespace vkBasalt
