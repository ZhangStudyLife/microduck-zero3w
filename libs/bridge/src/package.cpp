#include "wire.hpp"
#include <minizip/unzip.h>
#include <json-c/json.h>
#include <openssl/evp.h>
#include <algorithm>
#include <memory>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace microduck::bridge::wire {
namespace {
using Bytes = std::vector<uint8_t>;
struct Temp {
    int fd = memfd_create("mdb1-zip", MFD_CLOEXEC);
    ~Temp() {
        if (fd >= 0)
            close(fd);
    }
};
struct Reader {
    unzFile archive;
    ~Reader() {
        if (archive)
            unzClose(archive);
    }
};
json_object* field(json_object* obj, const char* name, json_type kind) {
    json_object* result = nullptr;
    require(json_object_object_get_ex(obj, name, &result) && json_object_is_type(result, kind),
            "invalid OTA metadata");
    return result;
}
std::string string(json_object* obj, const char* name) {
    auto* p = field(obj, name, json_type_string);
    return std::string(json_object_get_string(p), std::size_t(json_object_get_string_len(p)));
}
uint64_t number(json_object* obj, const char* name) {
    return json_object_get_uint64(field(obj, name, json_type_int));
}
std::string digest(const Bytes& bytes) {
    unsigned char hash[EVP_MAX_MD_SIZE]{};
    unsigned n = 0;
    require(EVP_Digest(bytes.data(), bytes.size(), hash, &n, EVP_sha256(), nullptr) == 1 && n == 32,
            "sha256 unavailable");
    char out[65]{};
    for (std::size_t i = 0; i < n; i++)
        std::snprintf(out + i * 2, 3, "%02x", hash[i]);
    return out;
}
} // namespace
Package read_package(int fd) {
    struct stat st{};
    require(fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size <= package_limit,
            "invalid OTA file");
    // Snapshot the caller-provided descriptor before parsing. No pathname access or disk extraction.
    Temp snapshot;
    Bytes raw(std::size_t(st.st_size));
    require(snapshot.fd >= 0 && pread(fd, raw.data(), raw.size(), 0) == st.st_size &&
                write(snapshot.fd, raw.data(), raw.size()) == st.st_size,
            "OTA read failed");
    Reader reader{unzOpen64(("/proc/self/fd/" + std::to_string(snapshot.fd)).c_str())};
    unzFile z = reader.archive;
    unz_global_info64 info{};
    require(z && unzGetGlobalInfo64(z, &info) == UNZ_OK && info.number_entry == 3, "expected A/B OTA zip");
    Package pkg;
    Bytes manifest;
    for (int i = 0; i < 3; ++i) {
        require((i ? unzGoToNextFile(z) : unzGoToFirstFile(z)) == UNZ_OK, "invalid zip directory");
        unz_file_info64 f{};
        char buf[32]{};
        require(unzGetCurrentFileInfo64(z, &f, buf, sizeof(buf), nullptr, 0, nullptr, 0) == UNZ_OK &&
                    f.size_filename < sizeof(buf) && !(f.flag & 1) && f.uncompressed_size &&
                    f.uncompressed_size <= 57344,
                "invalid zip member");
        std::string name(buf, f.size_filename);
        require(name == "A.bin" || name == "B.bin" || name == "manifest.json", "unexpected zip member");
        auto& v = name == "manifest.json" ? manifest : pkg.images[name == "B.bin"];
        require(v.empty() && unzOpenCurrentFile(z) == UNZ_OK, "duplicate or unreadable member");
        v.resize(f.uncompressed_size);
        std::size_t used = 0;
        while (used < v.size()) {
            const auto n = unzReadCurrentFile(z, v.data() + used, v.size() - used);
            require(n > 0, "truncated zip member");
            used += std::size_t(n);
        }
        require(unzCloseCurrentFile(z) == UNZ_OK, "zip CRC mismatch");
    }
    std::unique_ptr<json_tokener, decltype(&json_tokener_free)> parser(json_tokener_new(),
                                                                       &json_tokener_free);
    require(bool(parser), "manifest parser");
    json_tokener_set_flags(parser.get(), JSON_TOKENER_STRICT);
    std::unique_ptr<json_object, decltype(&json_object_put)> json(
        json_tokener_parse_ex(parser.get(), reinterpret_cast<const char*>(manifest.data()),
                              int(manifest.size())),
        &json_object_put);
    require(json_tokener_get_error(parser.get()) == json_tokener_success &&
                json_tokener_get_parse_end(parser.get()) == manifest.size(),
            "invalid manifest JSON");
    auto* m = json.get();
    require(m && number(m, "format") == 1 && string(m, "board") == "MDB1", "wrong board or OTA format");
    const auto revision = string(m, "revision"), version = string(m, "firmware");
    require(revision.size() == 40 && revision.find_first_not_of("0123456789abcdef") == std::string::npos,
            "bad commit");
    pkg.revision = std::stoul(revision.substr(0, 8), nullptr, 16);
    auto* images = field(m, "images", json_type_object);
    for (int i = 0; i < 2; i++) {
        const auto& v = pkg.images[i];
        const uint32_t base = i ? b : a;
        auto* image = field(images, i ? "B" : "A", json_type_object);
        require(v.size() >= 512 && !(v.size() & 3) && number(image, "size") == v.size() &&
                    number(image, "base") == base && string(image, "sha256") == digest(v),
                "image size/address/hash mismatch");
        auto* p = v.data();
        auto sp = u32(p), pc = u32(p + 4), fw = u32(p + 32);
        require(sp > 0x20000000 && sp <= 0x200117f0 && !(sp & 7) && (pc & 1) && pc >= base + 256 &&
                    pc < base + v.size() && u32(p + 28) == board && u32(p + 36) == pkg.revision &&
                    u32(p + 40) == base,
                "bad image vectors or identity");
        require(version == "v" + std::to_string(fw >> 16) + "." + std::to_string((fw >> 8) & 255) + "." +
                               std::to_string(fw & 255),
                "firmware version mismatch");
        pkg.firmware = fw;
    }
    return pkg;
}
} // namespace microduck::bridge::wire
