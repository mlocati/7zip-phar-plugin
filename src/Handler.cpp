#include "Phar.h"

#include <wrl/client.h>
#include <wrl/implements.h>

#include <algorithm>
#include <array>
#include <iterator>
#include <new>

using Microsoft::WRL::ClassicCom;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Make;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;

namespace
{
    // {EC48C3D7-386F-4956-A4D7-081525D763F2}
    constexpr GUID HandlerClassId = {0xec48c3d7, 0x386f, 0x4956, {0xa4, 0xd7, 0x08, 0x15, 0x25, 0xd7, 0x63, 0xf2}};

    template <typename F>
    HRESULT guarded(F&& callback) noexcept
    {
        try {
            return callback();
        } catch (const StreamError& e) {
            return e.hr;
        } catch (const std::bad_alloc&) {
            return E_OUTOFMEMORY;
        } catch (...) {
            return E_FAIL;
        }
    }

    void set(PROPVARIANT* value, bool v)
    {
        value->vt = VT_BOOL;
        value->boolVal = v ? VARIANT_TRUE : VARIANT_FALSE;
    }

    void set(PROPVARIANT* value, UINT32 v)
    {
        value->vt = VT_UI4;
        value->ulVal = v;
    }

    void set(PROPVARIANT* value, UINT64 v)
    {
        value->vt = VT_UI8;
        value->uhVal.QuadPart = v;
    }

    void set(PROPVARIANT* value, const std::wstring& v)
    {
        value->bstrVal = SysAllocStringLen(v.data(), static_cast<UINT>(v.size()));
        if (!value->bstrVal) {
            throw std::bad_alloc();
        }
        value->vt = VT_BSTR;
    }

    void setUnixTime(PROPVARIANT* value, UINT32 timestamp)
    {
        ULARGE_INTEGER ticks;
        ticks.QuadPart = (timestamp + 11644473600ULL) * 10000000ULL;
        value->vt = VT_FILETIME;
        value->filetime.dwLowDateTime = ticks.LowPart;
        value->filetime.dwHighDateTime = ticks.HighPart;
    }

    std::wstring fromUtf8(const std::string& s)
    {
        const int length = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
        std::wstring result(length, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), result.data(), length);
        return result;
    }

    std::wstring methodName(const PharEntry& entry)
    {
        switch (entry.compression()) {
            case 0:
                return L"Store";
            case PharEntry::Gz:
                return L"Deflate";
            case PharEntry::Bz2:
                return L"BZip2";
            default:
                return L"Unknown";
        }
    }

    uint32_t updateCrc(uint32_t crc, const uint8_t* data, size_t length)
    {
        static const auto table = [] {
            std::array<uint32_t, 256> t{};
            for (uint32_t i = 0; i < t.size(); i++) {
                uint32_t c = i;
                for (int bit = 0; bit < 8; bit++) {
                    c = c & 1 ? c >> 1 ^ 0xEDB88320 : c >> 1;
                }
                t[i] = c;
            }
            return t;
        }();
        for (size_t i = 0; i < length; i++) {
            crc = table[(crc ^ data[i]) & 0xFF] ^ crc >> 8;
        }
        return crc;
    }

    class EntryInStream : public RuntimeClass<RuntimeClassFlags<ClassicCom>, ISequentialInStream>
    {
    public:
        EntryInStream(IInStream* stream, uint32_t size) : stream(stream), remaining(size) {}

        IFACEMETHODIMP Read(void* data, UINT32 size, UINT32* processed) override
        {
            UINT32 count = 0;
            const HRESULT hr = stream->Read(data, (std::min)(size, remaining), &count);
            remaining -= count;
            if (processed) {
                *processed = count;
            }
            return hr;
        }

    private:
        ComPtr<IInStream> stream;
        uint32_t remaining;
    };

    // Computes size and CRC, forwards the data (if not just testing), reports the progress.
    class EntryOutStream : public RuntimeClass<RuntimeClassFlags<ClassicCom>, ISequentialOutStream>
    {
    public:
        EntryOutStream(ISequentialOutStream* target, IProgress* progress, UINT64 progressBase)
            : target(target), progress(progress), progressBase(progressBase)
        {
        }

        IFACEMETHODIMP Write(const void* data, UINT32 size, UINT32* processed) override
        {
            if (processed) {
                *processed = 0;
            }
            const auto bytes = static_cast<const uint8_t*>(data);
            for (UINT32 done = 0; target && done < size;) {
                UINT32 count = 0;
                error = target->Write(bytes + done, size - done, &count);
                if (SUCCEEDED(error) && count == 0) {
                    error = E_FAIL;
                }
                if (FAILED(error)) {
                    return error;
                }
                done += count;
            }
            crc = updateCrc(crc, bytes, size);
            written += size;
            if (processed) {
                *processed = size;
            }
            const UINT64 completed = progressBase + written;
            error = progress->SetCompleted(&completed);
            return error;
        }

        uint32_t finalCrc() const { return ~crc; }

        UINT64 written = 0;
        HRESULT error = S_OK;

    private:
        ComPtr<ISequentialOutStream> target;
        ComPtr<IProgress> progress;
        UINT64 progressBase;
        uint32_t crc = 0xFFFFFFFF;
    };

    struct PropertyInfo
    {
        PROPID id;
        VARTYPE type;
    };

    constexpr PropertyInfo itemProperties[] = {
        {ItemProp::Path, VT_BSTR},
        {ItemProp::IsDir, VT_BOOL},
        {ItemProp::Size, VT_UI8},
        {ItemProp::PackSize, VT_UI8},
        {ItemProp::MTime, VT_FILETIME},
        {ItemProp::PosixAttrib, VT_UI4},
        {ItemProp::CRC, VT_UI4},
        {ItemProp::Method, VT_BSTR},
    };

    constexpr PropertyInfo archiveProperties[] = {
        {ItemProp::HeadersSize, VT_UI8},
        {ItemProp::Method, VT_BSTR},
        {ItemProp::Characts, VT_BSTR},
        {ItemProp::Comment, VT_BSTR},
    };

    template <size_t N>
    HRESULT describeProperty(const PropertyInfo (&properties)[N], UINT32 index, BSTR* name, PROPID* id, VARTYPE* type)
    {
        if (index >= N) {
            return E_INVALIDARG;
        }
        *name = nullptr;
        *id = properties[index].id;
        *type = properties[index].type;
        return S_OK;
    }

    class PharHandler : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IInArchive, ISetCompressCodecsInfo>
    {
    public:
        IFACEMETHODIMP SetCompressCodecsInfo(ICompressCodecsInfo* info) override
        {
            codecs = info;
            return S_OK;
        }

        IFACEMETHODIMP Open(IInStream* newStream, const UINT64*, IArchiveOpenCallback*) override
        {
            return guarded([&] {
                Close();
                Phar newPhar;
                if (!readPhar(newStream, newPhar)) {
                    return S_FALSE;
                }
                phar = std::move(newPhar);
                stream = newStream;
                return S_OK;
            });
        }

        IFACEMETHODIMP Close() override
        {
            phar = {};
            stream.Reset();
            return S_OK;
        }

        IFACEMETHODIMP GetNumberOfItems(UINT32* count) override
        {
            *count = static_cast<UINT32>(phar.entries.size());
            return S_OK;
        }

        IFACEMETHODIMP GetProperty(UINT32 index, PROPID id, PROPVARIANT* prop) override
        {
            return guarded([&] {
                PropVariantInit(prop);
                if (index >= phar.entries.size()) {
                    return E_INVALIDARG;
                }
                const PharEntry& entry = phar.entries[index];
                switch (id) {
                    case ItemProp::Path: {
                        std::wstring path = fromUtf8(entry.name);
                        std::replace(path.begin(), path.end(), L'/', L'\\');
                        set(prop, path);
                        break;
                    }
                    case ItemProp::IsDir:
                        set(prop, entry.isDir);
                        break;
                    case ItemProp::Size:
                        if (!entry.isDir) {
                            set(prop, static_cast<UINT64>(entry.size));
                        }
                        break;
                    case ItemProp::PackSize:
                        if (!entry.isDir) {
                            set(prop, static_cast<UINT64>(entry.packSize));
                        }
                        break;
                    case ItemProp::MTime:
                        if (!entry.isStub) {
                            setUnixTime(prop, entry.timestamp);
                        }
                        break;
                    case ItemProp::PosixAttrib: {
                        if (entry.isStub) {
                            break;
                        }
                        constexpr UINT32 directory = 0040000, regularFile = 0100000;
                        const UINT32 permissions = entry.flags & PharEntry::PermissionsMask;
                        // Like PHP does
                        set(prop, entry.isDir ? directory | 0777 : regularFile | permissions);
                        break;
                    }
                    case ItemProp::CRC:
                        if (!entry.isDir && !entry.isStub) {
                            set(prop, entry.crc);
                        }
                        break;
                    case ItemProp::Method:
                        if (!entry.isDir) {
                            set(prop, methodName(entry));
                        }
                        break;
                }
                return S_OK;
            });
        }

        IFACEMETHODIMP Extract(const UINT32* indices, UINT32 count, INT32 testMode, IArchiveExtractCallback* callback) override
        {
            return guarded([&]() -> HRESULT {
                const bool all = count == 0xFFFFFFFF;
                if (all) {
                    count = static_cast<UINT32>(phar.entries.size());
                }
                UINT64 total = 0;
                for (UINT32 i = 0; i < count; i++) {
                    const UINT32 index = all ? i : indices[i];
                    if (index >= phar.entries.size()) {
                        return E_INVALIDARG;
                    }
                    total += phar.entries[index].size;
                }
                HRESULT hr = callback->SetTotal(total);
                UINT64 completed = 0;
                for (UINT32 i = 0; i < count && SUCCEEDED(hr); i++) {
                    const UINT32 index = all ? i : indices[i];
                    hr = callback->SetCompleted(&completed);
                    if (SUCCEEDED(hr)) {
                        hr = extractEntry(index, testMode != 0, callback, completed);
                    }
                    completed += phar.entries[index].size;
                }
                return hr;
            });
        }

        IFACEMETHODIMP GetArchiveProperty(PROPID id, PROPVARIANT* prop) override
        {
            return guarded([&] {
                PropVariantInit(prop);
                if (!stream) {
                    return S_OK;
                }
                switch (id) {
                    case ItemProp::PhySize:
                        // The signature is at the very end of the file, and it isn't part of the entries data
                        set(prop, hasSignature() ? (std::max)(phar.fileSize, phar.dataEnd) : phar.dataEnd);
                        break;
                    case ItemProp::HeadersSize:
                        set(prop, phar.headersSize);
                        break;
                    case ItemProp::Method:
                        set(prop, methods());
                        break;
                    case ItemProp::Characts:
                        set(prop, characteristics());
                        break;
                    case ItemProp::Comment:
                        if (!phar.alias.empty()) {
                            set(prop, L"Phar alias: " + fromUtf8(phar.alias));
                        }
                        break;
                    case ItemProp::ErrorFlags:
                        if (const UINT32 flags = errorFlags()) {
                            set(prop, flags);
                        }
                        break;
                    case ItemProp::Error:
                        if (phar.signatureStatus == SignatureStatus::Mismatch) {
                            set(prop, std::wstring(L"The phar signature does not match"));
                        } else if (phar.signatureStatus == SignatureStatus::Broken) {
                            set(prop, std::wstring(L"The phar signature is missing or broken"));
                        }
                        break;
                }
                return S_OK;
            });
        }

        IFACEMETHODIMP GetNumberOfProperties(UINT32* count) override
        {
            *count = static_cast<UINT32>(std::size(itemProperties));
            return S_OK;
        }

        IFACEMETHODIMP GetPropertyInfo(UINT32 index, BSTR* name, PROPID* id, VARTYPE* type) override
        {
            return describeProperty(itemProperties, index, name, id, type);
        }

        IFACEMETHODIMP GetNumberOfArchiveProperties(UINT32* count) override
        {
            *count = static_cast<UINT32>(std::size(archiveProperties));
            return S_OK;
        }

        IFACEMETHODIMP GetArchivePropertyInfo(UINT32 index, BSTR* name, PROPID* id, VARTYPE* type) override
        {
            return describeProperty(archiveProperties, index, name, id, type);
        }

    private:
        bool hasSignature() const { return phar.signatureStatus != SignatureStatus::None; }

        UINT32 errorFlags() const
        {
            if (phar.isTruncated()) {
                return ErrorFlag::UnexpectedEnd;
            }
            switch (phar.signatureStatus) {
                case SignatureStatus::Mismatch:
                    return ErrorFlag::CrcError;
                case SignatureStatus::Broken:
                    return ErrorFlag::HeadersError;
                default:
                    return 0;
            }
        }

        std::wstring methods() const
        {
            std::wstring result;
            for (const uint32_t compression : {0u, PharEntry::Gz, PharEntry::Bz2}) {
                const auto entry = std::find_if(phar.entries.begin(), phar.entries.end(), [&](const PharEntry& e) {
                    return !e.isDir && !e.isStub && e.compression() == compression;
                });
                if (entry != phar.entries.end()) {
                    result += (result.empty() ? L"" : L" ") + methodName(*entry);
                }
            }
            return result;
        }

        std::wstring characteristics() const
        {
            const auto digit = [&](int shift) { return std::to_wstring(phar.apiVersion >> shift & 0xF); };
            std::wstring result = L"API " + digit(12) + L"." + digit(8) + L"." + digit(4) + L", ";
            switch (phar.signatureStatus) {
                case SignatureStatus::None:
                    return result + L"not signed";
                case SignatureStatus::Valid:
                    return result + phar.signatureType + L" signature: OK";
                case SignatureStatus::Mismatch:
                    return result + phar.signatureType + L" signature: MISMATCH";
                case SignatureStatus::NotVerified:
                    return result + phar.signatureType + L" signature: NOT VERIFIED";
                default:
                    return result + L"broken signature";
            }
        }

        HRESULT extractEntry(UINT32 index, bool testMode, IArchiveExtractCallback* callback, UINT64 completed)
        {
            const INT32 askMode = testMode ? AskMode::Test : AskMode::Extract;
            const PharEntry& entry = phar.entries[index];
            ComPtr<ISequentialOutStream> target;
            HRESULT hr = callback->GetStream(index, &target, askMode);
            if (FAILED(hr) || (!testMode && !target && !entry.isDir)) {
                return hr;
            }
            hr = callback->PrepareOperation(askMode);
            if (FAILED(hr)) {
                return hr;
            }
            INT32 result = OperationResult::OK;
            if (!entry.isDir) {
                hr = decode(entry, target.Get(), callback, completed, result);
                if (FAILED(hr)) {
                    return hr;
                }
            }
            target.Reset();
            return callback->SetOperationResult(result);
        }

        HRESULT decode(const PharEntry& entry, ISequentialOutStream* target, IProgress* progress, UINT64 completed, INT32& result)
        {
            HRESULT hr = stream->Seek(static_cast<INT64>(entry.offset), STREAM_SEEK_SET, nullptr);
            if (FAILED(hr)) {
                return hr;
            }
            const auto in = Make<EntryInStream>(stream.Get(), entry.packSize);
            const auto out = Make<EntryOutStream>(target, progress, completed);
            if (!in || !out) {
                return E_OUTOFMEMORY;
            }
            if (entry.compression() == 0) {
                hr = copy(in.Get(), out.Get());
            } else if (entry.size != 0 || entry.packSize != 0) {
                ComPtr<ICompressCoder> decoder;
                hr = createDecoder(entry.compression(), decoder);
                if (FAILED(hr)) {
                    return hr;
                }
                if (!decoder) {
                    result = OperationResult::UnsupportedMethod;
                    return S_OK;
                }
                const UINT64 packSize = entry.packSize, size = entry.size;
                hr = decoder->Code(in.Get(), out.Get(), &packSize, &size, nullptr);
            }
            if (FAILED(out->error)) {
                return out->error;
            }
            if (FAILED(hr) && hr != E_FAIL && hr != E_NOTIMPL) {
                return hr;
            }
            if (entry.offset + entry.packSize > phar.fileSize) {
                result = OperationResult::UnexpectedEnd;
            } else if (hr != S_OK || out->written != entry.size) {
                result = OperationResult::DataError;
            } else if (!entry.isStub && out->finalCrc() != entry.crc) {
                result = OperationResult::CRCError;
            }
            return S_OK;
        }

        static HRESULT copy(ISequentialInStream* in, ISequentialOutStream* out)
        {
            std::vector<uint8_t> buffer(256 * 1024);
            for (;;) {
                UINT32 count = 0;
                HRESULT hr = in->Read(buffer.data(), static_cast<UINT32>(buffer.size()), &count);
                if (FAILED(hr) || count == 0) {
                    return hr;
                }
                hr = out->Write(buffer.data(), count, nullptr);
                if (FAILED(hr)) {
                    return hr;
                }
            }
        }

        // Uses the decoders of 7-Zip itself; decoder is left empty if there isn't a suitable one.
        HRESULT createDecoder(uint32_t compression, ComPtr<ICompressCoder>& decoder) const
        {
            if (!codecs || (compression != PharEntry::Gz && compression != PharEntry::Bz2)) {
                return S_OK;
            }
            const UINT64 wanted = compression == PharEntry::Gz ? MethodId::Deflate : MethodId::BZip2;
            UINT32 count = 0;
            HRESULT hr = codecs->GetNumMethods(&count);
            for (UINT32 i = 0; i < count && SUCCEEDED(hr); i++) {
                PROPVARIANT id;
                PropVariantInit(&id);
                hr = codecs->GetProperty(i, MethodProp::ID, &id);
                const bool found = SUCCEEDED(hr) && id.vt == VT_UI8 && id.uhVal.QuadPart == wanted;
                PropVariantClear(&id);
                if (found) {
                    return codecs->CreateDecoder(i, &__uuidof(ICompressCoder), reinterpret_cast<void**>(decoder.GetAddressOf()));
                }
            }
            return hr;
        }

        ComPtr<ICompressCodecsInfo> codecs;
        ComPtr<IInStream> stream;
        Phar phar;
    };
}

STDAPI CreateObject(const GUID* classId, const GUID* interfaceId, void** object)
{
    *object = nullptr;
    if (*classId != HandlerClassId) {
        return CLASS_E_CLASSNOTAVAILABLE;
    }
    const auto handler = Make<PharHandler>();
    return handler ? handler.CopyTo(*interfaceId, object) : E_OUTOFMEMORY;
}

STDAPI GetNumberOfFormats(UINT32* count)
{
    *count = 1;
    return S_OK;
}

STDAPI GetHandlerProperty2(UINT32 index, PROPID id, PROPVARIANT* value)
{
    return guarded([&] {
        PropVariantInit(value);
        if (index != 0) {
            return E_INVALIDARG;
        }
        switch (id) {
            case HandlerProp::Name:
                set(value, std::wstring(L"Phar"));
                break;
            case HandlerProp::ClassID:
                // 7-Zip wants the raw bytes of the GUID in a BSTR
                value->bstrVal = SysAllocStringByteLen(reinterpret_cast<const char*>(&HandlerClassId), sizeof(HandlerClassId));
                if (!value->bstrVal) {
                    return E_OUTOFMEMORY;
                }
                value->vt = VT_BSTR;
                break;
            case HandlerProp::Extension:
                set(value, std::wstring(L"phar"));
                break;
            case HandlerProp::Update:
                set(value, false);
                break;
            case HandlerProp::Flags:
                set(value, UINT32{0});
                break;
        }
        return S_OK;
    });
}
