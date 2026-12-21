#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
int main(void){
    HANDLE h;
    char cwd[MAX_PATH]; DWORD n = GetCurrentDirectoryA(MAX_PATH, cwd);
    printf("cwdA(%lu) = %s\n", n, cwd);
    h = CreateFileA("t1.tlg", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    printf("CreateFileA(t1.tlg) = %p err=%lu\n", h, GetLastError());
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    h = CreateFileW(L"t2.tlg", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    printf("CreateFileW(t2.tlg) = %p err=%lu\n", h, GetLastError());
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    h = CreateFileW(L"D:\\t3.tlg", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    printf("CreateFileW(D:\\t3.tlg) = %p err=%lu\n", h, GetLastError());
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    return 0;
}
