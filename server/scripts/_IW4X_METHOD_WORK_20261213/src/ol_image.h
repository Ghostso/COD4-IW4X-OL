#pragma once
#include <stddef.h>
#include <stdint.h>

/* Footer appended to codol_dedi.exe after the engine image.  64 bytes. */
#pragma pack(push, 1)
typedef struct OlFooter {
    char     magic[8];      /* "OLENG319" */
    uint32_t version;       /* 1 */
    uint32_t reserved;
    uint64_t offset;        /* file offset of image data */
    uint64_t size;          /* image data size */
    uint8_t  sha256[32];    /* SHA-256 of image data */
} OlFooter;
#pragma pack(pop)

typedef struct OlBlob {
    uint64_t offset;
    uint64_t size;
    uint8_t  sha256[32];
} OlBlob;

/* Locate the appended engine blob in the given executable.  Returns 0 on success. */
int ol_blob_locate(const wchar_t *exe_path, OlBlob *out);

/* Read the blob into a freshly VirtualAlloc'd buffer (caller: VirtualFree). */
int ol_blob_read(const wchar_t *exe_path, const OlBlob *blob, void **data);

/* SHA-256 using BCrypt.  Returns 0 on success. */
int ol_sha256(const void *data, size_t len, uint8_t out[32]);

/* Map a PE32 image at its preferred base.  Returns 0 on success. */
int ol_map_image(const void *image, size_t size, void **base, char *err, size_t errlen);

/* Install a PE32 image into memory that is already mapped at its preferred
 * base (the host's .eng arena).  Copies headers and every section. */
int ol_install_image(void *image_base, const void *image, size_t size, char *err, size_t errlen);

/* Header facts of the image (for diagnostics). */
typedef struct OlPeInfo {
    uint32_t image_base;
    uint32_t size_of_image;
    uint32_t entry_rva;
    uint16_t machine;
    uint16_t section_count;
    uint32_t section_rva[16];
    uint32_t section_vsize[16];
    uint32_t section_rawsize[16];
    char     section_name[16][9];
} OlPeInfo;

int ol_pe_info(const void *image, size_t size, OlPeInfo *out, char *err, size_t errlen);
