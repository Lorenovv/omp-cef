#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include <miniz.h>
#include <sodium.h>

#include "shared/utils.hpp"

struct MpakEntry
{
    std::string path;
    std::vector<uint8_t> data;
};

namespace mpak_detail
{
    inline void WriteU16LE(std::vector<uint8_t>& out, uint16_t v)
    {
        out.push_back(static_cast<uint8_t>(v & 0xFF));
        out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    }

    inline void WriteU32LE(std::vector<uint8_t>& out, uint32_t v)
    {
        out.push_back(static_cast<uint8_t>(v & 0xFF));
        out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
        out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    }

    inline void WriteU64LE(std::vector<uint8_t>& out, uint64_t v)
    {
        for (int i = 0; i < 8; ++i)
        {
            out.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFF));
        }
    }

    inline bool ReadU16LE(const std::vector<uint8_t>& in, size_t& offset, uint16_t& out)
    {
        if (in.size() - offset < 2) return false;
        out = static_cast<uint16_t>(in[offset]) |
              (static_cast<uint16_t>(in[offset + 1]) << 8);
        offset += 2;
        return true;
    }

    inline bool ReadU32LE(const std::vector<uint8_t>& in, size_t& offset, uint32_t& out)
    {
        if (in.size() - offset < 4) return false;
        out = static_cast<uint32_t>(in[offset]) |
              (static_cast<uint32_t>(in[offset + 1]) << 8) |
              (static_cast<uint32_t>(in[offset + 2]) << 16) |
              (static_cast<uint32_t>(in[offset + 3]) << 24);
        offset += 4;
        return true;
    }

    inline bool ReadU64LE(const std::vector<uint8_t>& in, size_t& offset, uint64_t& out)
    {
        if (in.size() - offset < 8) return false;
        out = 0;
        for (int i = 0; i < 8; ++i)
        {
            out |= (static_cast<uint64_t>(in[offset + i]) << (i * 8));
        }
        offset += 8;
        return true;
    }

    inline void SecureClear(std::vector<uint8_t>& buf)
    {
        if (!buf.empty())
        {
            sodium_memzero(buf.data(), buf.size());
            buf.clear();
        }
    }
}

constexpr std::array<uint8_t, 4> MPAK_MAGIC = { 'M', 'P', 'A', 'K' };
constexpr uint8_t MPAK_VERSION = 1;
constexpr size_t MPAK_HEADER_BYTES = 8; // 4 magic + 1 version + 3 reserved
constexpr size_t MPAK_NONCE_BYTES = crypto_aead_xchacha20poly1305_ietf_NPUBBYTES; // 24
constexpr size_t MPAK_KEY_BYTES = crypto_aead_xchacha20poly1305_ietf_KEYBYTES;     // 32
constexpr size_t MPAK_MAC_BYTES = crypto_aead_xchacha20poly1305_ietf_ABYTES;     // 16
constexpr size_t MPAK_MIN_BYTES = MPAK_HEADER_BYTES + MPAK_NONCE_BYTES + MPAK_MAC_BYTES;
constexpr uint64_t MPAK_MAX_UNCOMPRESSED_BYTES = 512ULL * 1024ULL * 1024ULL; // 512 MB

inline bool IsMpakContainer(const std::vector<uint8_t>& data)
{
    return data.size() >= MPAK_HEADER_BYTES &&
        std::equal(MPAK_MAGIC.begin(), MPAK_MAGIC.end(), data.begin());
}

inline bool DeriveMpakKey(
    const std::vector<uint8_t>& master_key,
    std::array<uint8_t, MPAK_KEY_BYTES>& out_key)
{
    if (master_key.empty() || !EnsureSodiumInitialized())
    {
        return false;
    }

    static constexpr uint8_t kDomain[] = "OMPCEF-MPAK-v1-KEY";
    crypto_generichash_state state;
    if (crypto_generichash_init(&state, kDomain, sizeof(kDomain) - 1, out_key.size()) != 0)
    {
        return false;
    }
    crypto_generichash_update(&state, master_key.data(), master_key.size());
    if (crypto_generichash_final(&state, out_key.data(), out_key.size()) != 0)
    {
        sodium_memzero(out_key.data(), out_key.size());
        return false;
    }
    return true;
}

inline bool EncodeMpakArchive(
    const std::vector<MpakEntry>& entries,
    const std::vector<uint8_t>& master_key,
    std::vector<uint8_t>& out_archive)
{
    out_archive.clear();

    std::array<uint8_t, MPAK_KEY_BYTES> key{};
    if (!DeriveMpakKey(master_key, key))
    {
        return false;
    }

    if (entries.size() > (std::numeric_limits<uint32_t>::max)())
    {
        sodium_memzero(key.data(), key.size());
        return false;
    }

    std::vector<uint8_t> raw_stream;
    mpak_detail::WriteU32LE(raw_stream, static_cast<uint32_t>(entries.size()));

    for (const auto& entry : entries)
    {
        if (entry.path.empty() ||
            entry.path.size() > (std::numeric_limits<uint16_t>::max)() ||
            entry.data.size() > (std::numeric_limits<uint32_t>::max)())
        {
            mpak_detail::SecureClear(raw_stream);
            sodium_memzero(key.data(), key.size());
            return false;
        }

        mpak_detail::WriteU16LE(raw_stream, static_cast<uint16_t>(entry.path.size()));
        raw_stream.insert(raw_stream.end(), entry.path.begin(), entry.path.end());
        mpak_detail::WriteU32LE(raw_stream, static_cast<uint32_t>(entry.data.size()));
        raw_stream.insert(raw_stream.end(), entry.data.begin(), entry.data.end());

        if (raw_stream.size() > MPAK_MAX_UNCOMPRESSED_BYTES)
        {
            mpak_detail::SecureClear(raw_stream);
            sodium_memzero(key.data(), key.size());
            return false;
        }
    }

    mz_ulong src_len = static_cast<mz_ulong>(raw_stream.size());
    mz_ulong dst_len = mz_compressBound(src_len);

    std::vector<uint8_t> compressed_payload;
    compressed_payload.reserve(8 + static_cast<size_t>(dst_len));
    mpak_detail::WriteU64LE(compressed_payload, static_cast<uint64_t>(raw_stream.size()));
    compressed_payload.resize(8 + static_cast<size_t>(dst_len));

    int z_res = mz_compress2(
        compressed_payload.data() + 8,
        &dst_len,
        raw_stream.data(),
        src_len,
        6);

    mpak_detail::SecureClear(raw_stream);

    if (z_res != MZ_OK)
    {
        mpak_detail::SecureClear(compressed_payload);
        sodium_memzero(key.data(), key.size());
        return false;
    }

    compressed_payload.resize(8 + static_cast<size_t>(dst_len));

    std::array<uint8_t, MPAK_HEADER_BYTES> header = {
        MPAK_MAGIC[0], MPAK_MAGIC[1], MPAK_MAGIC[2], MPAK_MAGIC[3],
        MPAK_VERSION, 0, 0, 0
    };

    std::array<uint8_t, MPAK_NONCE_BYTES> nonce{};
    randombytes_buf(nonce.data(), nonce.size());

    out_archive.resize(MPAK_HEADER_BYTES + MPAK_NONCE_BYTES + compressed_payload.size() + MPAK_MAC_BYTES);
    std::memcpy(out_archive.data(), header.data(), header.size());
    std::memcpy(out_archive.data() + MPAK_HEADER_BYTES, nonce.data(), nonce.size());

    unsigned long long ciphertext_len = 0;
    const int enc_res = crypto_aead_xchacha20poly1305_ietf_encrypt(
        out_archive.data() + MPAK_HEADER_BYTES + MPAK_NONCE_BYTES,
        &ciphertext_len,
        compressed_payload.data(),
        static_cast<unsigned long long>(compressed_payload.size()),
        header.data(),
        static_cast<unsigned long long>(header.size()),
        nullptr,
        nonce.data(),
        key.data());

    mpak_detail::SecureClear(compressed_payload);
    sodium_memzero(key.data(), key.size());

    if (enc_res != 0)
    {
        mpak_detail::SecureClear(out_archive);
        return false;
    }

    out_archive.resize(MPAK_HEADER_BYTES + MPAK_NONCE_BYTES + static_cast<size_t>(ciphertext_len));
    return true;
}

inline bool DecodeMpakArchive(
    const std::vector<uint8_t>& archive,
    const std::vector<uint8_t>& master_key,
    std::vector<MpakEntry>& out_entries)
{
    out_entries.clear();

    if (archive.size() < MPAK_MIN_BYTES || !IsMpakContainer(archive))
    {
        return false;
    }

    if (archive[4] != MPAK_VERSION || archive[5] != 0 || archive[6] != 0 || archive[7] != 0)
    {
        return false;
    }

    std::array<uint8_t, MPAK_KEY_BYTES> key{};
    if (!DeriveMpakKey(master_key, key))
    {
        return false;
    }

    const uint8_t* header = archive.data();
    const uint8_t* nonce = archive.data() + MPAK_HEADER_BYTES;
    const uint8_t* ciphertext = archive.data() + MPAK_HEADER_BYTES + MPAK_NONCE_BYTES;
    const size_t ciphertext_len = archive.size() - MPAK_HEADER_BYTES - MPAK_NONCE_BYTES;

    std::vector<uint8_t> compressed_payload(ciphertext_len - MPAK_MAC_BYTES);
    unsigned long long decrypted_len = 0;

    const int dec_res = crypto_aead_xchacha20poly1305_ietf_decrypt(
        compressed_payload.data(),
        &decrypted_len,
        nullptr,
        ciphertext,
        static_cast<unsigned long long>(ciphertext_len),
        header,
        static_cast<unsigned long long>(MPAK_HEADER_BYTES),
        nonce,
        key.data());

    sodium_memzero(key.data(), key.size());

    if (dec_res != 0 || decrypted_len < 8)
    {
        mpak_detail::SecureClear(compressed_payload);
        return false;
    }

    compressed_payload.resize(static_cast<size_t>(decrypted_len));

    size_t offset = 0;
    uint64_t uncompressed_size = 0;
    if (!mpak_detail::ReadU64LE(compressed_payload, offset, uncompressed_size))
    {
        mpak_detail::SecureClear(compressed_payload);
        return false;
    }

    if (uncompressed_size < 4 || uncompressed_size > MPAK_MAX_UNCOMPRESSED_BYTES)
    {
        mpak_detail::SecureClear(compressed_payload);
        return false;
    }

    std::vector<uint8_t> raw_stream(static_cast<size_t>(uncompressed_size));
    mz_ulong dst_len = static_cast<mz_ulong>(uncompressed_size);
    const mz_ulong src_len = static_cast<mz_ulong>(compressed_payload.size() - offset);

    const int z_res = mz_uncompress(
        raw_stream.data(),
        &dst_len,
        compressed_payload.data() + offset,
        src_len);

    mpak_detail::SecureClear(compressed_payload);

    if (z_res != MZ_OK || static_cast<uint64_t>(dst_len) != uncompressed_size)
    {
        mpak_detail::SecureClear(raw_stream);
        return false;
    }

    size_t raw_offset = 0;
    uint32_t entry_count = 0;
    if (!mpak_detail::ReadU32LE(raw_stream, raw_offset, entry_count))
    {
        mpak_detail::SecureClear(raw_stream);
        return false;
    }

    out_entries.reserve(std::min<size_t>(entry_count, 16384));

    for (uint32_t i = 0; i < entry_count; ++i)
    {
        uint16_t path_len = 0;
        if (!mpak_detail::ReadU16LE(raw_stream, raw_offset, path_len) || path_len == 0)
        {
            out_entries.clear();
            mpak_detail::SecureClear(raw_stream);
            return false;
        }

        if (raw_stream.size() - raw_offset < path_len)
        {
            out_entries.clear();
            mpak_detail::SecureClear(raw_stream);
            return false;
        }

        std::string path(reinterpret_cast<const char*>(raw_stream.data() + raw_offset), path_len);
        raw_offset += path_len;

        if (path.find('\0') != std::string::npos || path.find("..") != std::string::npos)
        {
            out_entries.clear();
            mpak_detail::SecureClear(raw_stream);
            return false;
        }

        uint32_t data_len = 0;
        if (!mpak_detail::ReadU32LE(raw_stream, raw_offset, data_len))
        {
            out_entries.clear();
            mpak_detail::SecureClear(raw_stream);
            return false;
        }

        if (raw_stream.size() - raw_offset < data_len)
        {
            out_entries.clear();
            mpak_detail::SecureClear(raw_stream);
            return false;
        }

        MpakEntry entry;
        entry.path = std::move(path);
        entry.data.assign(raw_stream.begin() + static_cast<std::ptrdiff_t>(raw_offset),
                          raw_stream.begin() + static_cast<std::ptrdiff_t>(raw_offset + data_len));
        raw_offset += data_len;

        out_entries.push_back(std::move(entry));
    }

    mpak_detail::SecureClear(raw_stream);

    if (raw_offset != static_cast<size_t>(uncompressed_size))
    {
        out_entries.clear();
        return false;
    }

    return true;
}
