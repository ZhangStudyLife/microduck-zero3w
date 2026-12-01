#pragma once
#include <climits>
#include <openssl/evp.h>
#include <stdexcept>
#include <string>

namespace microduck::speech {
inline std::string base64(const unsigned char* data, size_t size) {
    if (size > size_t(INT_MAX / 4) * 3) throw std::length_error("base64 input too large");
    std::string encoded(4 * ((size + 2) / 3) + 1, '\0');
    const int length = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(encoded.data()),
                                       data, static_cast<int>(size));
    encoded.resize(length);
    return encoded;
}
}
