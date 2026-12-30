#include "Phar.h"

#include <bcrypt.h>

#include <algorithm>
#include <cstring>
#include <optional>
#include <string_view>

namespace
{
    // PHP has no limit: this one avoids scanning huge files that are not phars.
    constexpr uint64_t MaxStubSize = 16 * 1024 * 1024;
    // Same limit as PHP.
    constexpr uint32_t MaxManifestSize = 100 * 1024 * 1024;
    constexpr uint32_t MinManifestSize = 18;
    constexpr uint32_t MinEntrySize = 28;
    constexpr uint16_t MinApiVersion = 0x1000;
    constexpr uint16_t MinApiVersionWithDirs = 0x1110;
    constexpr uint16_t ApiVersionMask = 0xFFF0;
    constexpr uint32_t HasSignature = 0x00010000;
    constexpr uint32_t ChunkSize = 256 * 1024;

    uint32_t le32(const uint8_t* p)
    {
        return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24;
    }

    void check(HRESULT hr)
    {
        if (FAILED(hr)) {
            throw StreamError{hr};
        }
    }

    class Reader
    {
    public:
        explicit Reader(IInStream* stream) : stream(stream)
        {
            check(stream->Seek(0, STREAM_SEEK_END, &size));
        }

        size_t readSome(uint64_t offset, uint8_t* data, size_t length)
        {
            check(stream->Seek(static_cast<INT64>(offset), STREAM_SEEK_SET, nullptr));
            size_t total = 0;
            while (total < length) {
                UINT32 processed = 0;
                check(stream->Read(data + total, static_cast<UINT32>(length - total), &processed));
                if (processed == 0) {
                    break;
                }
                total += processed;
            }
            return total;
        }

        bool read(uint64_t offset, uint8_t* data, size_t length)
        {
            return readSome(offset, data, length) == length;
        }

        uint64_t size = 0;

    private:
        IInStream* stream;
    };

    class ManifestParser
    {
    public:
        explicit ManifestParser(const std::vector<uint8_t>& data) : p(data.data()), end(p + data.size()) {}

        size_t remaining() const { return end - p; }

        bool u32(uint32_t& value)
        {
            if (remaining() < 4) {
                return false;
            }
            value = le32(p);
            p += 4;
            return true;
        }

        bool u16be(uint16_t& value)
        {
            if (remaining() < 2) {
                return false;
            }
            value = static_cast<uint16_t>(p[0] << 8 | p[1]);
            p += 2;
            return true;
        }

        bool string(std::string& value)
        {
            uint32_t length;
            if (!u32(length) || length > remaining()) {
                return false;
            }
            value.assign(reinterpret_cast<const char*>(p), length);
            p += length;
            return true;
        }

        bool skipString()
        {
            uint32_t length;
            if (!u32(length) || length > remaining()) {
                return false;
            }
            p += length;
            return true;
        }

    private:
        const uint8_t* p;
        const uint8_t* end;
    };

    // Tar and zip based phars, and the ones compressed as a whole, are for the 7-Zip built-in handlers.
    bool isOtherFormat(const uint8_t* data, size_t length)
    {
        const auto hasAt = [&](size_t offset, std::string_view magic) {
            return length >= offset + magic.size() && memcmp(data + offset, magic.data(), magic.size()) == 0;
        };
        return hasAt(0, "PK\x03\x04") || hasAt(0, "\x1F\x8B\x08") || hasAt(0, "BZh") || hasAt(257, "ustar");
    }

    std::optional<uint64_t> findStubEnd(Reader& reader)
    {
        // PHP matches it case-insensitively
        static constexpr std::string_view token = "__halt_compiler();";
        const auto sameChar = [](uint8_t a, char b) {
            return (a >= 'A' && a <= 'Z' ? a + ('a' - 'A') : a) == static_cast<uint8_t>(b);
        };
        std::vector<uint8_t> buffer(ChunkSize);
        const uint64_t limit = (std::min)(reader.size, MaxStubSize);
        for (uint64_t offset = 0; offset + token.size() <= limit; offset += ChunkSize - (token.size() - 1)) {
            const size_t length = reader.readSome(offset, buffer.data(), buffer.size());
            if (offset == 0 && isOtherFormat(buffer.data(), length)) {
                return std::nullopt;
            }
            const auto end = buffer.begin() + length;
            const auto found = std::search(buffer.begin(), end, token.begin(), token.end(), sameChar);
            if (found != end) {
                return offset + (found - buffer.begin()) + token.size();
            }
        }
        return std::nullopt;
    }

    std::optional<uint64_t> findManifest(Reader& reader)
    {
        const auto stubEnd = findStubEnd(reader);
        if (!stubEnd) {
            return std::nullopt;
        }
        uint8_t tail[5] = {};
        const size_t length = reader.readSome(*stubEnd, tail, sizeof(tail));
        if (length < 3 || (tail[0] != ' ' && tail[0] != '\n') || tail[1] != '?' || tail[2] != '>') {
            return stubEnd;
        }
        if (length >= 4 && tail[3] == '\n') {
            return *stubEnd + 4;
        }
        if (length >= 4 && tail[3] == '\r') {
            return length >= 5 && tail[4] == '\n' ? std::optional(*stubEnd + 5) : std::nullopt;
        }
        return *stubEnd + 3;
    }

    bool parseManifest(const std::vector<uint8_t>& data, Phar& phar, uint32_t& flags)
    {
        ManifestParser parser(data);
        uint32_t count;
        if (!parser.u32(count) || count == 0 || !parser.u16be(phar.apiVersion) || !parser.u32(flags)) {
            return false;
        }
        const uint16_t apiVersion = phar.apiVersion & ApiVersionMask;
        if (apiVersion < MinApiVersion) {
            return false;
        }
        if (!parser.string(phar.alias) || !parser.skipString() || count > parser.remaining() / MinEntrySize) {
            return false;
        }
        phar.entries.reserve(count);
        uint64_t offset = phar.headersSize;
        for (uint32_t i = 0; i < count; i++) {
            PharEntry entry;
            if (!parser.string(entry.name) || entry.name.empty()) {
                return false;
            }
            if (!parser.u32(entry.size) || !parser.u32(entry.timestamp) || !parser.u32(entry.packSize)
                || !parser.u32(entry.crc) || !parser.u32(entry.flags) || !parser.skipString()) {
                return false;
            }
            if (apiVersion >= MinApiVersionWithDirs && entry.name.back() == '/') {
                entry.isDir = true;
                entry.name.pop_back();
            }
            entry.offset = offset;
            offset += entry.packSize;
            phar.entries.push_back(std::move(entry));
        }
        phar.dataEnd = offset;
        return true;
    }

    PharEntry stubEntry(uint32_t size)
    {
        PharEntry entry;
        // Same name used by PHP in the tar and zip based phars
        entry.name = ".phar/stub.php";
        entry.size = entry.packSize = size;
        entry.isStub = true;
        return entry;
    }

    std::optional<std::vector<uint8_t>> hashStart(Reader& reader, uint64_t length, const wchar_t* algorithm, size_t digestSize)
    {
        BCRYPT_ALG_HANDLE provider = nullptr;
        if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&provider, algorithm, nullptr, 0))) {
            return std::nullopt;
        }
        struct Handles
        {
            BCRYPT_ALG_HANDLE provider;
            BCRYPT_HASH_HANDLE hash = nullptr;
            ~Handles()
            {
                if (hash) {
                    BCryptDestroyHash(hash);
                }
                BCryptCloseAlgorithmProvider(provider, 0);
            }
        } handles{provider};
        if (!BCRYPT_SUCCESS(BCryptCreateHash(provider, &handles.hash, nullptr, 0, nullptr, 0, 0))) {
            return std::nullopt;
        }
        std::vector<uint8_t> buffer(ChunkSize);
        for (uint64_t offset = 0; offset < length;) {
            const auto chunk = static_cast<ULONG>((std::min)(length - offset, static_cast<uint64_t>(ChunkSize)));
            if (!reader.read(offset, buffer.data(), chunk)
                || !BCRYPT_SUCCESS(BCryptHashData(handles.hash, buffer.data(), chunk, 0))) {
                return std::nullopt;
            }
            offset += chunk;
        }
        std::vector<uint8_t> digest(digestSize);
        if (!BCRYPT_SUCCESS(BCryptFinishHash(handles.hash, digest.data(), static_cast<ULONG>(digest.size()), 0))) {
            return std::nullopt;
        }
        return digest;
    }

    void checkSignature(Reader& reader, Phar& phar)
    {
        phar.signatureStatus = SignatureStatus::Broken;
        uint8_t trailer[8];
        if (reader.size < phar.dataEnd + sizeof(trailer) || !reader.read(reader.size - sizeof(trailer), trailer, sizeof(trailer))
            || memcmp(trailer + 4, "GBMB", 4) != 0) {
            return;
        }

        static constexpr struct
        {
            uint32_t id;
            const wchar_t* name;
            const wchar_t* algorithm;
            size_t digestSize;
        } types[] = {
            {0x01, L"MD5", BCRYPT_MD5_ALGORITHM, 16},
            {0x02, L"SHA-1", BCRYPT_SHA1_ALGORITHM, 20},
            {0x03, L"SHA-256", BCRYPT_SHA256_ALGORITHM, 32},
            {0x04, L"SHA-512", BCRYPT_SHA512_ALGORITHM, 64},
            {0x10, L"OpenSSL", nullptr, 0},
            {0x11, L"OpenSSL SHA-256", nullptr, 0},
            {0x12, L"OpenSSL SHA-512", nullptr, 0},
        };
        const uint32_t id = le32(trailer);
        const auto type = std::find_if(std::begin(types), std::end(types), [&](const auto& t) { return t.id == id; });
        if (type == std::end(types)) {
            return;
        }
        phar.signatureType = type->name;
        if (!type->algorithm) {
            // The public key is in a separate file
            phar.signatureStatus = SignatureStatus::NotVerified;
            return;
        }
        if (reader.size < phar.dataEnd + sizeof(trailer) + type->digestSize) {
            return;
        }
        const uint64_t signedSize = reader.size - sizeof(trailer) - type->digestSize;
        std::vector<uint8_t> expected(type->digestSize);
        if (!reader.read(signedSize, expected.data(), expected.size())) {
            return;
        }
        const auto actual = hashStart(reader, signedSize, type->algorithm, type->digestSize);
        phar.signatureStatus = !actual ? SignatureStatus::NotVerified
            : *actual == expected      ? SignatureStatus::Valid
                                       : SignatureStatus::Mismatch;
    }
}

bool readPhar(IInStream* stream, Phar& phar)
{
    Reader reader(stream);
    const auto manifestOffset = findManifest(reader);
    if (!manifestOffset) {
        return false;
    }
    uint8_t rawSize[4];
    if (!reader.read(*manifestOffset, rawSize, sizeof(rawSize))) {
        return false;
    }
    const uint32_t manifestSize = le32(rawSize);
    if (manifestSize < MinManifestSize || manifestSize > MaxManifestSize) {
        return false;
    }
    phar.fileSize = reader.size;
    phar.headersSize = *manifestOffset + sizeof(rawSize) + manifestSize;
    if (phar.headersSize > reader.size) {
        return false;
    }
    std::vector<uint8_t> manifest(manifestSize);
    uint32_t flags = 0;
    if (!reader.read(*manifestOffset + sizeof(rawSize), manifest.data(), manifest.size())
        || !parseManifest(manifest, phar, flags)) {
        return false;
    }
    phar.entries.insert(phar.entries.begin(), stubEntry(static_cast<uint32_t>(*manifestOffset)));
    if (flags & HasSignature) {
        checkSignature(reader, phar);
    }
    return true;
}
