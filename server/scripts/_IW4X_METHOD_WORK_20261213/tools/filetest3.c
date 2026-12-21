#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <io.h>
#include <fcntl.h>
#include <sys/stat.h>
int main(void){
    int fd;
    FILE *f;
    f = fopen("_co3.tlg","wb"); printf("fopen before fmode=%p errno=%d\n",(void*)f,errno); if(f)fclose(f);
    _set_fmode(_O_BINARY);
    f = fopen("_co4.tlg","wb"); printf("fopen after fmode=%p errno=%d\n",(void*)f,errno); if(f)fclose(f);
    fd = _open("_co5.tlg", _O_CREAT|_O_WRONLY|_O_BINARY, _S_IREAD|_S_IWRITE);
    printf("_open=%d errno=%d\n", fd, errno);
    if(fd>=0) _close(fd);
    { HANDLE h = CreateFileA("_co6.tlg", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
      printf("CreateFileA=%p err=%lu\n", h, GetLastError()); if(h!=INVALID_HANDLE_VALUE) CloseHandle(h); }
    return 0;
}
