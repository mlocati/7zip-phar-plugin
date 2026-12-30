#pragma once

#include "SevenZip.h"

#include <cstdint>
#include <string>
#include <vector>

struct PharEntry
{
    static constexpr uint32_t CompressionMask = 0xF000;
    static constexpr uint32_t Gz = 0x1000;
    static constexpr uint32_t Bz2 = 0x2000;
    static constexpr uint32_t PermissionsMask = 0x1FF;

    std::string name;
    uint32_t size = 0;
    uint32_t packSize = 0;
    uint32_t timestamp = 0;
    uint32_t crc = 0;
    uint32_t flags = 0;
    uint64_t offset = 0;
    bool isDir = false;
    bool isStub = false;

    uint32_t compression() const { return flags & CompressionMask; }
};

enum class SignatureStatus
{
    None,
    Valid,
    Mismatch,
    Broken,
    NotVerified,
};

struct Phar
{
    std::vector<PharEntry> entries;
    std::string alias;
    uint16_t apiVersion = 0;
    uint64_t fileSize = 0;
    uint64_t headersSize = 0;
    uint64_t dataEnd = 0;
    SignatureStatus signatureStatus = SignatureStatus::None;
    const wchar_t* signatureType = L"";

    bool isTruncated() const { return dataEnd > fileSize; }
};

struct StreamError
{
    HRESULT hr;
};

// Returns false if the stream is not a native phar; throws StreamError on I/O errors.
bool readPhar(IInStream* stream, Phar& phar);
