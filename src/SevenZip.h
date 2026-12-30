// Binary interface between 7-Zip and its plugins: only what this plugin needs.
// Independently written: see "Provenance" in README.md.
#pragma once

#include <windows.h>
#include <unknwn.h>
#include <propidl.h>

struct __declspec(uuid("23170F69-40C1-278A-0000-000000050000")) IProgress : IUnknown
{
    STDMETHOD(SetTotal)(UINT64 total) PURE;
    STDMETHOD(SetCompleted)(const UINT64* completed) PURE;
};

struct __declspec(uuid("23170F69-40C1-278A-0000-000300010000")) ISequentialInStream : IUnknown
{
    STDMETHOD(Read)(void* data, UINT32 size, UINT32* processed) PURE;
};

struct __declspec(uuid("23170F69-40C1-278A-0000-000300020000")) ISequentialOutStream : IUnknown
{
    STDMETHOD(Write)(const void* data, UINT32 size, UINT32* processed) PURE;
};

struct __declspec(uuid("23170F69-40C1-278A-0000-000300030000")) IInStream : ISequentialInStream
{
    STDMETHOD(Seek)(INT64 offset, UINT32 origin, UINT64* newPosition) PURE;
};

struct __declspec(uuid("23170F69-40C1-278A-0000-000400040000")) ICompressProgressInfo : IUnknown
{
    STDMETHOD(SetRatioInfo)(const UINT64* inSize, const UINT64* outSize) PURE;
};

struct __declspec(uuid("23170F69-40C1-278A-0000-000400050000")) ICompressCoder : IUnknown
{
    STDMETHOD(Code)(ISequentialInStream* in, ISequentialOutStream* out, const UINT64* inSize, const UINT64* outSize, ICompressProgressInfo* progress) PURE;
};

struct __declspec(uuid("23170F69-40C1-278A-0000-000400600000")) ICompressCodecsInfo : IUnknown
{
    STDMETHOD(GetNumMethods)(UINT32* count) PURE;
    STDMETHOD(GetProperty)(UINT32 index, PROPID id, PROPVARIANT* value) PURE;
    STDMETHOD(CreateDecoder)(UINT32 index, const GUID* iid, void** coder) PURE;
    STDMETHOD(CreateEncoder)(UINT32 index, const GUID* iid, void** coder) PURE;
};

struct __declspec(uuid("23170F69-40C1-278A-0000-000400610000")) ISetCompressCodecsInfo : IUnknown
{
    STDMETHOD(SetCompressCodecsInfo)(ICompressCodecsInfo* codecs) PURE;
};

struct __declspec(uuid("23170F69-40C1-278A-0000-000600100000")) IArchiveOpenCallback : IUnknown
{
    STDMETHOD(SetTotal)(const UINT64* files, const UINT64* bytes) PURE;
    STDMETHOD(SetCompleted)(const UINT64* files, const UINT64* bytes) PURE;
};

struct __declspec(uuid("23170F69-40C1-278A-0000-000600200000")) IArchiveExtractCallback : IProgress
{
    STDMETHOD(GetStream)(UINT32 index, ISequentialOutStream** stream, INT32 askMode) PURE;
    STDMETHOD(PrepareOperation)(INT32 askMode) PURE;
    STDMETHOD(SetOperationResult)(INT32 result) PURE;
};

struct __declspec(uuid("23170F69-40C1-278A-0000-000600600000")) IInArchive : IUnknown
{
    STDMETHOD(Open)(IInStream* stream, const UINT64* maxCheckStartPosition, IArchiveOpenCallback* callback) PURE;
    STDMETHOD(Close)() PURE;
    STDMETHOD(GetNumberOfItems)(UINT32* count) PURE;
    STDMETHOD(GetProperty)(UINT32 index, PROPID id, PROPVARIANT* value) PURE;
    STDMETHOD(Extract)(const UINT32* indices, UINT32 count, INT32 testMode, IArchiveExtractCallback* callback) PURE;
    STDMETHOD(GetArchiveProperty)(PROPID id, PROPVARIANT* value) PURE;
    STDMETHOD(GetNumberOfProperties)(UINT32* count) PURE;
    STDMETHOD(GetPropertyInfo)(UINT32 index, BSTR* name, PROPID* id, VARTYPE* type) PURE;
    STDMETHOD(GetNumberOfArchiveProperties)(UINT32* count) PURE;
    STDMETHOD(GetArchivePropertyInfo)(UINT32 index, BSTR* name, PROPID* id, VARTYPE* type) PURE;
};

namespace HandlerProp
{
    enum : PROPID { Name = 0, ClassID = 1, Extension = 2, AddExtension = 3, Update = 4, Flags = 11 };
}

namespace MethodProp
{
    enum : PROPID { ID = 0 };
}

namespace MethodId
{
    constexpr UINT64 Deflate = 0x40108;
    constexpr UINT64 BZip2 = 0x40202;
}

namespace ItemProp
{
    enum : PROPID
    {
        Path = 3,
        IsDir = 6,
        Size = 7,
        PackSize = 8,
        MTime = 12,
        CRC = 19,
        Method = 22,
        Comment = 28,
        PhySize = 44,
        HeadersSize = 45,
        Characts = 47,
        PosixAttrib = 53,
        Error = 55,
        ErrorFlags = 71,
    };
}

namespace ErrorFlag
{
    enum : UINT32 { HeadersError = 1 << 1, UnexpectedEnd = 1 << 5, CrcError = 1 << 10 };
}

namespace AskMode
{
    enum : INT32 { Extract = 0, Test = 1, Skip = 2 };
}

namespace OperationResult
{
    enum : INT32 { OK = 0, UnsupportedMethod = 1, DataError = 2, CRCError = 3, UnexpectedEnd = 5 };
}
