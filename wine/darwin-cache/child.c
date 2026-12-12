// SPDX-License-Identifier: MIT
// Start a child with the parent's environment and wait for its result.
#include <windows.h>
#include <stdio.h>

int wmain(int argc, WCHAR** argv)
{
    STARTUPINFOW start = {.cb = sizeof(start)};
    PROCESS_INFORMATION process;
    DWORD result = 1;
    if (argc != 2 || !CreateProcessW(argv[1], NULL, NULL, NULL, TRUE, 0, NULL, NULL, &start, &process))
        return 2;
    CloseHandle(process.hThread);
    if (WaitForSingleObject(process.hProcess, 20000) == WAIT_OBJECT_0)
        GetExitCodeProcess(process.hProcess, &result);
    CloseHandle(process.hProcess);
    printf("CHILD_DONE result=%lu\n", result);
    return result;
}
