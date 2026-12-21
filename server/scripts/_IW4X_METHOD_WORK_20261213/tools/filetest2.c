#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <errno.h>
#include <string.h>

int main(void)
{
    FILE *f;
    int e;
    f = fopen("_co.tlg", "wb");
    e = errno;
    printf("fopen(_co.tlg,wb) = %p errno=%d (%s)\n", (void *)f, e, strerror(e));
    if (f) { fputs("x", f); fclose(f); }

    f = fopen("_co2.tlg", "wb");
    e = errno;
    printf("fopen(_co2.tlg,wb) = %p errno=%d (%s)\n", (void *)f, e, strerror(e));
    if (f) fclose(f);

    f = fopen("D:\\__t.tlg", "wb");
    e = errno;
    printf("fopen(D:\\__t.tlg,wb) = %p errno=%d (%s)\n", (void *)f, e, strerror(e));
    if (f) fclose(f);

    { DWORD a = GetFileAttributesA("_co.tlg");
      printf("attrs _co.tlg = %#lx (dir=%d readonly=%d)\n", a,
             (a & FILE_ATTRIBUTE_DIRECTORY) != 0, (a & FILE_ATTRIBUTE_READONLY) != 0); }
    return 0;
}
