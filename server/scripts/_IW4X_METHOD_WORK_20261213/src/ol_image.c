#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "ol_image.h"

static void set_err(char *err, size_t n, const char *msg)
{
    if (err && n) {
        strncpy(err, msg, n - 1);
        err[n - 1] = 0;
    }
}

int ol_blob_locate(const wchar_t *exe_path, OlBlob *out)
{
    HANDLE h;
    LARGE_INTEGER size, pos;
    DWORD got = 0;
    OlFooter f;

    if (!exe_path || !out) return ERROR_INVALID_PARAMETER;
    h = CreateFileW(exe_path, GENERIC_READ, FILE_SHARE_READ, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return (int)GetLastError();

    if (!GetFileSizeEx(h, &size)) { CloseHandle(h); return (int)GetLastError(); }
    if (size.QuadPart < (LONGLONG)sizeof(OlFooter)) { CloseHandle(h); return ERROR_INVALID_DATA; }

    pos.QuadPart = size.QuadPart - (LONGLONG)sizeof(OlFooter);
    if (!SetFilePointerEx(h, pos, NULL, FILE_BEGIN) ||
        !ReadFile(h, &f, (DWORD)sizeof(f), &got, NULL) ||
        got != sizeof(f)) {
        CloseHandle(h);
        return ERROR_INVALID_DATA;
    }
    CloseHandle(h);

    if (memcmp(f.magic, "OLENG319", 8) != 0) return ERROR_INVALID_DATA;
    if (f.version != 1) return ERROR_INVALID_DATA;
    if (f.offset + f.size + (uint64_t)sizeof(OlFooter) != (uint64_t)size.QuadPart)
        return ERROR_INVALID_DATA;

    out->offset = f.offset;
    out->size = f.size;
    memcpy(out->sha256, f.sha256, 32);
    return 0;
}

int ol_blob_read(const wchar_t *exe_path, const OlBlob *blob, void **data)
{
    HANDLE h;
    LARGE_INTEGER pos;
    DWORD got = 0;
    void *buf;

    if (!exe_path || !blob || !data || blob->size == 0 || blob->size > (1ull << 31))
        return ERROR_INVALID_PARAMETER;

    buf = VirtualAlloc((LPVOID)(uintptr_t)0x20000000u, (SIZE_T)blob->size,
                       MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!buf)
        buf = VirtualAlloc(NULL, (SIZE_T)blob->size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!buf) return (int)GetLastError();

    h = CreateFileW(exe_path, GENERIC_READ, FILE_SHARE_READ, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        VirtualFree(buf, 0, MEM_RELEASE);
        return (int)GetLastError();
    }
    pos.QuadPart = (LONGLONG)blob->offset;
    if (!SetFilePointerEx(h, pos, NULL, FILE_BEGIN) ||
        !ReadFile(h, buf, (DWORD)blob->size, &got, NULL) ||
        got != (DWORD)blob->size) {
        CloseHandle(h);
        VirtualFree(buf, 0, MEM_RELEASE);
        return ERROR_INVALID_DATA;
    }
    CloseHandle(h);
    *data = buf;
    return 0;
}

int ol_sha256(const void *data, size_t len, uint8_t out[32])
{
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_HASH_HANDLE hash = NULL;
    DWORD hash_len = 32, cb = 0;
    NTSTATUS st;
    const uint8_t *p = (const uint8_t *)data;

    st = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0);
    if (st < 0) return (int)st;
    st = BCryptGetProperty(alg, BCRYPT_HASH_LENGTH, (PUCHAR)&hash_len, sizeof(hash_len), &cb, 0);
    if (st < 0 || hash_len != 32) { BCryptCloseAlgorithmProvider(alg, 0); return (int)st; }
    st = BCryptCreateHash(alg, &hash, NULL, 0, NULL, 0, 0);
    if (st < 0) { BCryptCloseAlgorithmProvider(alg, 0); return (int)st; }
    while (len) {
        ULONG chunk = len > 0x08000000u ? 0x08000000u : (ULONG)len;
        st = BCryptHashData(hash, (PUCHAR)p, chunk, 0);
        if (st < 0) break;
        p += chunk;
        len -= chunk;
    }
    if (st >= 0) st = BCryptFinishHash(hash, out, 32, 0);
    BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(alg, 0);
    return st < 0 ? (int)st : 0;
}

int ol_pe_info(const void *image, size_t size, OlPeInfo *out, char *err, size_t errlen)
{
    const uint8_t *p = (const uint8_t *)image;
    const IMAGE_DOS_HEADER *dos;
    const IMAGE_NT_HEADERS32 *nt;
    const IMAGE_SECTION_HEADER *sec;
    WORD i;

    if (!image || !out) return ERROR_INVALID_PARAMETER;
    memset(out, 0, sizeof(*out));
    if (size < sizeof(IMAGE_DOS_HEADER)) { set_err(err, errlen, "image too small"); return ERROR_BAD_FORMAT; }
    dos = (const IMAGE_DOS_HEADER *)p;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) { set_err(err, errlen, "no MZ"); return ERROR_BAD_FORMAT; }
    if (dos->e_lfanew <= 0 || (size_t)dos->e_lfanew + sizeof(IMAGE_NT_HEADERS32) > size) {
        set_err(err, errlen, "bad e_lfanew"); return ERROR_BAD_FORMAT;
    }
    nt = (const IMAGE_NT_HEADERS32 *)(p + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) { set_err(err, errlen, "no PE"); return ERROR_BAD_FORMAT; }
    if (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
        set_err(err, errlen, "not PE32"); return ERROR_BAD_FORMAT;
    }
    out->image_base = nt->OptionalHeader.ImageBase;
    out->size_of_image = nt->OptionalHeader.SizeOfImage;
    out->entry_rva = nt->OptionalHeader.AddressOfEntryPoint;
    out->machine = nt->FileHeader.Machine;
    out->section_count = nt->FileHeader.NumberOfSections;
    {
        size_t need = (size_t)dos->e_lfanew + sizeof(IMAGE_NT_HEADERS32) +
                      (size_t)nt->FileHeader.NumberOfSections * sizeof(IMAGE_SECTION_HEADER);
        if (need > size) { set_err(err, errlen, "section table outside image"); return ERROR_BAD_FORMAT; }
        if (nt->OptionalHeader.SizeOfHeaders > nt->OptionalHeader.SizeOfImage) {
            set_err(err, errlen, "SizeOfHeaders > SizeOfImage"); return ERROR_BAD_FORMAT;
        }
    }
    sec = IMAGE_FIRST_SECTION(nt);
    for (i = 0; i < nt->FileHeader.NumberOfSections && i < 16; ++i) {
        int k;
        for (k = 0; k < 8; ++k) out->section_name[i][k] = (char)sec[i].Name[k];
        out->section_name[i][8] = 0;
        out->section_rva[i] = sec[i].VirtualAddress;
        out->section_vsize[i] = sec[i].Misc.VirtualSize;
        out->section_rawsize[i] = sec[i].SizeOfRawData;
    }
    return 0;
}

int ol_install_image(void *image_base, const void *image, size_t size, char *err, size_t errlen)
{
    const uint8_t *p = (const uint8_t *)image;
    const IMAGE_DOS_HEADER *dos;
    const IMAGE_NT_HEADERS32 *nt;
    const IMAGE_SECTION_HEADER *sec;
    OlPeInfo tmp;
    DWORD soh, soi, i;

    if (!image || !image_base) return ERROR_INVALID_PARAMETER;
    if (ol_pe_info(image, size, &tmp, err, errlen) != 0) return ERROR_BAD_FORMAT;

    dos = (const IMAGE_DOS_HEADER *)p;
    nt = (const IMAGE_NT_HEADERS32 *)(p + dos->e_lfanew);
    soh = nt->OptionalHeader.SizeOfHeaders;
    soi = nt->OptionalHeader.SizeOfImage;

    if (nt->OptionalHeader.ImageBase != (DWORD)(uintptr_t)image_base) {
        snprintf(err, errlen, "image base %#x does not match arena %#x",
                 (unsigned)nt->OptionalHeader.ImageBase, (unsigned)(uintptr_t)image_base);
        return ERROR_BAD_FORMAT;
    }
    if (soh > size || soi == 0 || soh > soi) {
        snprintf(err, errlen, "bad header sizes");
        return ERROR_BAD_FORMAT;
    }

    sec = IMAGE_FIRST_SECTION(nt);
    for (i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        DWORD va = sec[i].VirtualAddress;
        DWORD vs = sec[i].Misc.VirtualSize;
        DWORD rs = sec[i].SizeOfRawData;
        DWORD rp = sec[i].PointerToRawData;
        DWORD copy = rs < vs ? rs : vs;
        if ((uint64_t)va + vs > (uint64_t)soi) {
            snprintf(err, errlen, "section %lu outside image", (unsigned long)i);
            return ERROR_BAD_FORMAT;
        }
        if (copy && (uint64_t)rp + copy > (uint64_t)size) {
            snprintf(err, errlen, "section %lu raw range exceeds image", (unsigned long)i);
            return ERROR_BAD_FORMAT;
        }
        if (copy) memcpy((uint8_t *)image_base + va, p + rp, copy);
    }
    /* The engine can inspect its own PE header (image base, size, checksum). */
    memcpy(image_base, p, soh);
    return 0;
}

int ol_map_image(const void *image, size_t size, void **base_out, char *err, size_t errlen)
{
    const uint8_t *p = (const uint8_t *)image;
    const IMAGE_DOS_HEADER *dos;
    const IMAGE_NT_HEADERS32 *nt;
    const IMAGE_SECTION_HEADER *sec;
    void *base;
    DWORD soh, soi, i;
    OlPeInfo tmp;

    if (!image || !base_out) return ERROR_INVALID_PARAMETER;
    if (ol_pe_info(image, size, &tmp, err, errlen) != 0) return ERROR_BAD_FORMAT;

    dos = (const IMAGE_DOS_HEADER *)p;
    nt = (const IMAGE_NT_HEADERS32 *)(p + dos->e_lfanew);
    soh = nt->OptionalHeader.SizeOfHeaders;
    soi = nt->OptionalHeader.SizeOfImage;
    if (soh > size || soi == 0 || soi > 0x40000000u || soh > soi) {
        set_err(err, errlen, "bad header sizes"); return ERROR_BAD_FORMAT;
    }

    base = VirtualAlloc((LPVOID)(uintptr_t)nt->OptionalHeader.ImageBase, soi,
                        MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (!base) {
        /* ol_start() reserves the range before the CRT heap exists; commit it. */
        base = VirtualAlloc((LPVOID)(uintptr_t)nt->OptionalHeader.ImageBase, soi,
                            MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    }
    if (!base) {
        snprintf(err, errlen, "VirtualAlloc(%#x) failed: %lu",
                 (unsigned)nt->OptionalHeader.ImageBase, GetLastError());
        return (int)GetLastError();
    }
    memset(base, 0, soi);
    memcpy(base, p, soh);

    sec = IMAGE_FIRST_SECTION(nt);
    for (i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        DWORD va = sec[i].VirtualAddress;
        DWORD vs = sec[i].Misc.VirtualSize;
        DWORD rs = sec[i].SizeOfRawData;
        DWORD rp = sec[i].PointerToRawData;
        DWORD copy = rs < vs ? rs : vs;
        if (va >= soi) continue;
        if (copy > soi - va) copy = soi - va;
        if (copy && (uint64_t)rp + copy > (uint64_t)size) {
            snprintf(err, errlen, "section %lu raw range exceeds image", (unsigned long)i);
            VirtualFree(base, 0, MEM_RELEASE);
            return ERROR_BAD_FORMAT;
        }
        if (copy) memcpy((uint8_t *)base + va, p + rp, copy);
    }
    *base_out = base;
    return 0;
}
