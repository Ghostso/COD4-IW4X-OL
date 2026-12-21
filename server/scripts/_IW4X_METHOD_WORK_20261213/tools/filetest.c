/* Standalone check: does the CRT in this process open localization.txt? */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>

int main(void)
{
    FILE *f;
    wchar_t cwd[512];
    GetCurrentDirectoryW(512, cwd);
    wprintf(L"cwd = %s\n", cwd);
    f = fopen("localization.txt", "rb");
    wprintf(L"fopen(localization.txt) = %p\n", (void *)f);
    if (f) {
        char buf[64];
        size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        buf[n] = 0;
        printf("first bytes: %.40s\n", buf);
        fclose(f);
    }
    f = fopen("_co.tlg", "wb");
    printf("fopen(_co.tlg,wb) = %p\n", (void *)f);
    if (f) fclose(f);
    return 0;
}
