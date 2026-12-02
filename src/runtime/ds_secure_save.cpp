#include "runtime/ds_manager.h"

#include "platform/vfs.h"
#include "runtime/file_ini_manager.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#elif defined(__APPLE__)
#include <ifaddrs.h>
#include <net/if_dl.h>
#elif defined(__linux__) && !defined(__EMSCRIPTEN__)
#include <fstream>
#endif

namespace gms {
namespace {

#if !defined(__EMSCRIPTEN__)
// SHA-1 is part of the original secure map file format.
std::string sha1_hex(std::string_view input) {
    const std::uint64_t bits = static_cast<std::uint64_t>(input.size()) * 8u;
    std::vector<std::uint8_t> message(input.begin(), input.end());
    message.push_back(0x80);
    while (message.size() % 64u != 56u) message.push_back(0);
    for (int shift = 56; shift >= 0; shift -= 8) {
        message.push_back(static_cast<std::uint8_t>(bits >> shift));
    }

    std::array<std::uint32_t, 5> state{0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u, 0xc3d2e1f0u};
    for (std::size_t offset = 0; offset < message.size(); offset += 64) {
        std::array<std::uint32_t, 80> words{};
        for (std::size_t i = 0; i < 64; ++i) {
            words[i / 4] = (words[i / 4] << 8) | message[offset + i];
        }
        for (std::size_t i = 16; i < words.size(); ++i) {
            words[i] = std::rotl(words[i-3] ^ words[i-8] ^ words[i-14] ^ words[i-16], 1);
        }
        auto [a, b, c, d, e] = state;
        for (std::size_t i = 0; i < words.size(); ++i) {
            std::uint32_t f, k;
            if (i < 20) {
                f = (b & c) | (~b & d);
                k = 0x5a827999u;
            } else if (i < 40) {
                f = b ^ c ^ d;
                k = 0x6ed9eba1u;
            } else if (i < 60) {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8f1bbcdcu;
            } else {
                f = b ^ c ^ d;
                k = 0xca62c1d6u;
            }
            const std::uint32_t next = std::rotl(a, 5) + f + e + k + words[i];
            e = d;
            d = c;
            c = std::rotl(b, 30);
            b = a;
            a = next;
        }
        state[0] += a;
        state[1] += b;
        state[2] += c;
        state[3] += d;
        state[4] += e;
    }

    constexpr char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(40);
    for (const std::uint32_t word : state) {
        for (int shift = 28; shift >= 0; shift -= 4) result.push_back(hex[(word >> shift) & 15u]);
    }
    return result;
}

std::string device_identifier() {
#if defined(_WIN32)
    char id[1024]{};
    DWORD size = sizeof(id);
    const LSTATUS status = RegGetValueA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Cryptography", "MachineGuid",
                                        RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, id, &size);
    return status == ERROR_SUCCESS ? id : "NOT SUPPORTED";
#elif defined(__APPLE__)
    ifaddrs* interfaces = nullptr;
    if (getifaddrs(&interfaces) != 0) return {};
    std::string id;
    for (const ifaddrs* entry = interfaces; entry != nullptr; entry = entry->ifa_next) {
        if (entry->ifa_addr == nullptr || entry->ifa_addr->sa_family != AF_LINK ||
            std::strcmp(entry->ifa_name, "en0") != 0) continue;
        const auto* link = reinterpret_cast<const sockaddr_dl*>(entry->ifa_addr);
        if (link->sdl_alen != 6) continue;
        const auto* address = reinterpret_cast<const unsigned char*>(LLADDR(link));
        char text[18]{};
        std::snprintf(text, sizeof(text), "%02X:%02X:%02X:%02X:%02X:%02X",
                      address[0], address[1], address[2], address[3], address[4], address[5]);
        id = sha1_hex(text);
        break;
    }
    freeifaddrs(interfaces);
    return id;
#elif defined(__linux__)
    // The Linux runner includes trailing newlines in its hash.
    for (const char* path : {"/etc/machine-id", "/var/lib/dbus/machine-id"}) {
        std::ifstream file(path, std::ios::binary);
        if (!file) continue;
        char id[257]{};
        file.read(id, sizeof(id) - 1);
        return id;
    }
    return "NOT YET SUPPORTED";
#else
    return {};
#endif
}

std::string native_save_prefix(const std::string& id) {
    if (id.empty()) return {};
    const std::size_t index = static_cast<unsigned char>(id[2 % id.size()]) % id.size();
    const unsigned int value = static_cast<unsigned char>(id[index]) ^ (index % 2 == 0 ? 0x29u : 0x9au);
    char salt[4]{};
    std::snprintf(salt, sizeof(salt), "%03u", value);
    std::string salted = id;
    salted.insert(index, salt);
    // Both SHA-1 inputs include their C string terminator.
    const std::string id_digest = sha1_hex({salted.c_str(), salted.size() + 1});
    const std::string salt_digest = sha1_hex({salt, sizeof(salt)});
    std::string prefix;
    prefix.reserve(80);
    for (std::size_t i = 0; i < id_digest.size(); i += 8) {
        prefix.append(id_digest, i, 8);
        prefix.append(salt_digest, i, 8);
    }
    return prefix;
}
#endif

std::string_view secure_save_prefix() {
#if defined(__EMSCRIPTEN__)
    // getEncryptedUDID() in the HTML5 runner double-hashes its reversed, fixed JS Number string.
    return "6496af6d018f7edd220d024fc6ca533a8eaf848b";
#else
    static const std::string prefix = native_save_prefix(device_identifier());
    return prefix;
#endif
}

} // namespace

std::string DsManager::encode_secure_map(std::int32_t id) const {
    if (!exists(id, DsType::Map)) return {};
    std::string file(secure_save_prefix());
    if (file.empty()) return {};
    std::string json = encode_map_json(id, false, true);
#if !defined(__EMSCRIPTEN__)
    json.push_back('\0');
#endif
    file += FileIniManager::base64_encode_bytes(reinterpret_cast<const std::uint8_t*>(json.data()), json.size());
    return file;
}

bool DsManager::map_secure_save(std::int32_t id, const VirtualFileSystem* vfs, std::string_view filename) const {
    if (vfs == nullptr) return false;
    const std::string file = encode_secure_map(id);
    if (file.empty()) return false;
    return static_cast<bool>(vfs->write_save_file(filename, {reinterpret_cast<const std::uint8_t*>(file.data()), file.size()}));
}

std::int32_t DsManager::map_secure_load(const VirtualFileSystem* vfs, std::string_view filename) {
    if (vfs == nullptr) return -1;
    const auto bytes = vfs->read_save_file(filename);
    if (!bytes || bytes.value().empty()) return -1;
    return decode_secure_map({reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size()});
}

std::int32_t DsManager::decode_secure_map(std::string_view file, std::size_t* consumed) {
    const std::string_view prefix = secure_save_prefix();
    if (consumed) *consumed = std::min(file.size(), prefix.size());
    if (prefix.empty() || !file.starts_with(prefix)) return -1;
    if (consumed) *consumed = file.size();
    file = file.substr(0, file.find('\0'));
    auto json = FileIniManager::base64_decode_bytes(file.substr(prefix.size()));
    if (json.empty()) return -1;
    // Native buffer saves can contain padding beyond the JSON terminator.
    const std::string_view text(reinterpret_cast<const char*>(json.data()), json.size());
    return json_decode(text.substr(0, text.find('\0')));
}

} // namespace gms
