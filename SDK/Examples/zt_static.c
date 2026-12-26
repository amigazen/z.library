/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright 2026 amigazen project
 *
 * zt_static.c - ZTestStatic only: the names of z.library's functions, as
 * ZTest.c calls them, on top of the static zlib.lib.
 *
 * Includes zlib.h itself, so never libraries/z.h, which has the same types.
 */

#include <exec/types.h>
#include <string.h>

#define Z_SOLO                  /* as zlib.lib is built */
#include "zlib.h"

CONST_STRPTR
ZlibVersion(VOID)
{
    return (CONST_STRPTR)zlibVersion();
}

CONST_STRPTR
ZError(LONG err)
{
    return (CONST_STRPTR)zError((int)err);
}

LONG
DeflateInit(z_streamp strm, LONG level)
{
    return (LONG)deflateInit(strm, (int)level);
}

LONG
DeflateInit2(z_streamp strm, LONG level, LONG method, LONG windowBits,
    LONG memLevel, LONG strategy)
{
    return (LONG)deflateInit2(strm, (int)level, (int)method,
        (int)windowBits, (int)memLevel, (int)strategy);
}

LONG
Deflate(z_streamp strm, LONG flush)
{
    return (LONG)deflate(strm, (int)flush);
}

LONG
DeflateEnd(z_streamp strm)
{
    return (LONG)deflateEnd(strm);
}

LONG
DeflateSetDictionary(z_streamp strm, CONST_APTR dictionary, ULONG dictLength)
{
    return (LONG)deflateSetDictionary(strm, (const Bytef *)dictionary,
        (uInt)dictLength);
}

LONG
DeflateCopy(z_streamp dest, z_streamp source)
{
    return (LONG)deflateCopy(dest, source);
}

LONG
DeflateReset(z_streamp strm)
{
    return (LONG)deflateReset(strm);
}

LONG
DeflateParams(z_streamp strm, LONG level, LONG strategy)
{
    return (LONG)deflateParams(strm, (int)level, (int)strategy);
}

LONG
DeflateTune(z_streamp strm, LONG good_length, LONG max_lazy,
    LONG nice_length, LONG max_chain)
{
    return (LONG)deflateTune(strm, (int)good_length, (int)max_lazy,
        (int)nice_length, (int)max_chain);
}

ULONG
DeflateBound(z_streamp strm, ULONG sourceLen)
{
    return (ULONG)deflateBound(strm, (uLong)sourceLen);
}

LONG
DeflatePrime(z_streamp strm, LONG bits, LONG value)
{
    return (LONG)deflatePrime(strm, (int)bits, (int)value);
}

LONG
DeflateSetHeader(z_streamp strm, gz_headerp head)
{
    return (LONG)deflateSetHeader(strm, head);
}

LONG
InflateInit(z_streamp strm)
{
    return (LONG)inflateInit(strm);
}

LONG
InflateInit2(z_streamp strm, LONG windowBits)
{
    return (LONG)inflateInit2(strm, (int)windowBits);
}

LONG
Inflate(z_streamp strm, LONG flush)
{
    return (LONG)inflate(strm, (int)flush);
}

LONG
InflateEnd(z_streamp strm)
{
    return (LONG)inflateEnd(strm);
}

LONG
InflateSetDictionary(z_streamp strm, CONST_APTR dictionary, ULONG dictLength)
{
    return (LONG)inflateSetDictionary(strm, (const Bytef *)dictionary,
        (uInt)dictLength);
}

LONG
InflateGetDictionary(z_streamp strm, UBYTE *dictionary, ULONG *dictLength)
{
    return (LONG)inflateGetDictionary(strm, (Bytef *)dictionary,
        (uInt *)dictLength);
}

LONG
InflateReset(z_streamp strm)
{
    return (LONG)inflateReset(strm);
}

LONG
InflateReset2(z_streamp strm, LONG windowBits)
{
    return (LONG)inflateReset2(strm, (int)windowBits);
}

LONG
InflateSync(z_streamp strm)
{
    return (LONG)inflateSync(strm);
}

LONG
InflateCopy(z_streamp dest, z_streamp source)
{
    return (LONG)inflateCopy(dest, source);
}

LONG
InflatePrime(z_streamp strm, LONG bits, LONG value)
{
    return (LONG)inflatePrime(strm, (int)bits, (int)value);
}

LONG
InflateGetHeader(z_streamp strm, gz_headerp head)
{
    return (LONG)inflateGetHeader(strm, head);
}

LONG
InflateValidate(z_streamp strm, LONG check)
{
    return (LONG)inflateValidate(strm, (int)check);
}

ULONG
Adler32(ULONG adler, CONST_APTR buf, ULONG len)
{
    return (ULONG)adler32((uLong)adler, (const Bytef *)buf, (uInt)len);
}

ULONG
CRC32(ULONG crc, CONST_APTR buf, ULONG len)
{
    return (ULONG)crc32((uLong)crc, (const Bytef *)buf, (uInt)len);
}

ULONG
Adler32Combine(ULONG adler1, ULONG adler2, LONG len2)
{
    return (ULONG)adler32_combine((uLong)adler1, (uLong)adler2,
        (z_off_t)len2);
}

ULONG
CRC32Combine(ULONG crc1, ULONG crc2, LONG len2)
{
    return (ULONG)crc32_combine((uLong)crc1, (uLong)crc2, (z_off_t)len2);
}

ULONG
CRC32CombineGen(LONG len2)
{
    return (ULONG)crc32_combine_gen((z_off_t)len2);
}

ULONG
CRC32CombineOp(ULONG crc1, ULONG crc2, ULONG op)
{
    return (ULONG)crc32_combine_op((uLong)crc1, (uLong)crc2, (uLong)op);
}

/*
 * zlib.lib has no compress() and uncompress(): the same steps here, with the
 * allocator ZTest.c gives every stream.
 */
extern VOID zt_stream_setup(z_streamp strm);

LONG
Compress2(APTR dest, ULONG *destLen, CONST_APTR source, ULONG sourceLen,
    LONG level)
{
    z_stream strm;
    int rc;

    zt_stream_setup(&strm);
    rc = deflateInit(&strm, (int)level);
    if (rc != Z_OK) {
        return (LONG)rc;
    }
    strm.next_in = (Bytef *)source;
    strm.avail_in = (uInt)sourceLen;
    strm.next_out = (Bytef *)dest;
    strm.avail_out = (uInt)*destLen;
    rc = deflate(&strm, Z_FINISH);
    *destLen = (ULONG)strm.total_out;
    deflateEnd(&strm);
    return (LONG)(rc == Z_STREAM_END ? Z_OK : rc == Z_OK ? Z_BUF_ERROR : rc);
}

LONG
Compress(APTR dest, ULONG *destLen, CONST_APTR source, ULONG sourceLen)
{
    return Compress2(dest, destLen, source, sourceLen,
        (LONG)Z_DEFAULT_COMPRESSION);
}

ULONG
CompressBound(ULONG sourceLen)
{
    return sourceLen + (sourceLen >> 12) + (sourceLen >> 14)
        + (sourceLen >> 25) + 13UL;
}

LONG
Uncompress2(APTR dest, ULONG *destLen, CONST_APTR source, ULONG *sourceLen)
{
    z_stream strm;
    uInt room;
    int rc;

    zt_stream_setup(&strm);
    room = (uInt)*destLen;
    strm.next_in = (Bytef *)source;
    strm.avail_in = (uInt)*sourceLen;
    rc = inflateInit(&strm);
    if (rc != Z_OK) {
        return (LONG)rc;
    }
    strm.next_out = (Bytef *)dest;
    strm.avail_out = room;
    rc = inflate(&strm, Z_FINISH);
    *sourceLen -= (ULONG)strm.avail_in;
    *destLen = (ULONG)strm.total_out;
    room = strm.avail_out;
    inflateEnd(&strm);
    if (rc == Z_STREAM_END) {
        return (LONG)Z_OK;
    }
    /* input that stops short is bad data; a full buffer is not */
    return (LONG)(rc == Z_NEED_DICT || (rc == Z_BUF_ERROR && room != 0)
        ? Z_DATA_ERROR : rc);
}

LONG
Uncompress(APTR dest, ULONG *destLen, CONST_APTR source, ULONG sourceLen)
{
    return Uncompress2(dest, destLen, source, &sourceLen);
}
