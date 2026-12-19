// Entry point of the standalone converter (w3dgui.exe): one executable with the window and the whole conversion
// logic (w3dcore + the w3dconv and w3docc command-line entry points in entry.h).
//
//   w3dgui.exe                       the converter window
//   w3dgui.exe --w3d-internal-cli …  runs the w3dconv entry point (the window's worker starts itself this way)
//   w3dgui.exe --w3d-internal-occ …  runs the w3docc entry point (horizon / visibility steps)
//   w3dgui.exe <w3dconv arguments>   also accepts ordinary converter arguments when run from a command line
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <fcntl.h>
#include <io.h>
#include <cstdio>
#include <string>
#include <vector>

#include "../src/entry.h"

int runConverterGui(HINSTANCE inst, int show);   // gui/w3dgui.cpp

namespace {

std::string toUtf8(const wchar_t* w) {
    if (!w || !*w) return std::string();
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
    s.pop_back();   // the terminating NUL
    return s;
}

// A GUI-subsystem child started with redirected std handles: connect the C runtime's stdout / stderr to the handles
// the parent passed (the window captures the same pipe the old w3dconv.exe child wrote to).
void rebindStdHandles() {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (out && out != INVALID_HANDLE_VALUE) {
        const int fd = _open_osfhandle((intptr_t)out, _O_WRONLY | _O_TEXT);
        if (fd >= 0) {
            _dup2(fd, _fileno(stdout));
            if (fd != _fileno(stdout)) _close(fd);
        }
    }
    HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
    if (err && err != INVALID_HANDLE_VALUE) {
        const int fd = _open_osfhandle((intptr_t)err, _O_WRONLY | _O_TEXT);
        if (fd >= 0) {
            _dup2(fd, _fileno(stderr));
            if (fd != _fileno(stderr)) _close(fd);
        }
    }
}

int runEntry(bool occ, int argc, wchar_t** argv, int start) {
    rebindStdHandles();
    std::vector<std::string> args;
    args.reserve((size_t)std::max(0, argc - start) + 1);
    args.push_back(occ ? "w3docc" : "w3dconv");   // argv[0]
    for (int i = start; i < argc; ++i) args.push_back(toUtf8(argv[i]));
    std::vector<char*> ptrs;
    ptrs.reserve(args.size());
    for (std::string& a : args) ptrs.push_back(&a[0]);
    const int rc = occ ? w3dOccMain((int)ptrs.size(), ptrs.data()) : w3dCliMain((int)ptrs.size(), ptrs.data());
    std::fflush(stdout);
    std::fflush(stderr);
    return rc;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int rc = 0;
    if (argv && argc >= 2 && !wcscmp(argv[1], L"--w3d-internal-cli")) {
        rc = runEntry(false, argc, argv, 2);
    } else if (argv && argc >= 2 && !wcscmp(argv[1], L"--w3d-internal-occ")) {
        rc = runEntry(true, argc, argv, 2);
    } else if (argv && argc >= 2) {
        // Convenience: ordinary converter arguments (e.g. dragged from a terminal) work without the CLI .exe too.
        const bool occ = !wcscmp(argv[1], L"--pvs") || !wcscmp(argv[1], L"--hlod");
        rc = runEntry(occ, argc, argv, 1);
    } else {
        rc = runConverterGui(inst, show);
    }
    if (argv) LocalFree(argv);
    return rc;
}
