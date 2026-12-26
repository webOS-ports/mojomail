// @@@LICENSE
//
//      Copyright (c) 2024 Herman van Hazendonk <github.com@herrie.org>
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
// http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
//
// LICENSE@@@

// The process entry point, kept out of the mojomail-eas-core object library so
// the unit tests (which provide their own gtest main) can link every other
// service object without clashing with this main(). Mirrors imap/src/ImapMain.cpp.

#include "EasServiceApp.h"

#include <curl/curl.h>
#include <execinfo.h>
#include <signal.h>
#include <fcntl.h>
#include <unistd.h>
#include <ucontext.h>
#include <cstdio>
#include <cstring>

// TEMP crash diagnostics: on a fatal signal, log the faulting PC + fault address
// (backtrace() can't unwind past ARM's signal trampoline, so the PC from the
// ucontext is what pinpoints the crash → addr2line). No gdb on-device.
static void EasCrashHandler(int sig, siginfo_t* info, void* ucv)
{
    int fd = open("/tmp/eas-crash.txt", O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (fd >= 0) {
        unsigned long pc = 0;
        unsigned long fault = (unsigned long)(info ? info->si_addr : 0);
#if defined(__arm__)
        if (ucv) pc = ((ucontext_t*)ucv)->uc_mcontext.arm_pc;
#else
        (void)ucv;  // only the ARM signal frame carries the faulting PC here
#endif
        char buf[192];
        int len = snprintf(buf, sizeof(buf),
                           "*** mojomail-eas signal %d  PC=0x%lx  fault=0x%lx ***\n",
                           sig, pc, fault);
        (void)!write(fd, buf, len);
        void* frames[48];
        int n = backtrace(frames, 48);
        backtrace_symbols_fd(frames, n, fd);
        close(fd);
    }
    // TEMP: dump which shared libs (esp. libssl/libcrypto/libcurl) this actual
    // crashing process resolved, to rule out a conflicting/second SSL library
    // being loaded that curl didn't expect.
    int mapsOut = open("/tmp/eas-crash-maps.txt", O_CREAT | O_WRONLY | O_TRUNC, 0644);
    int mapsIn = open("/proc/self/maps", O_RDONLY);
    if (mapsOut >= 0 && mapsIn >= 0) {
        char buf[4096];
        ssize_t r;
        while ((r = read(mapsIn, buf, sizeof(buf))) > 0) {
            (void)!write(mapsOut, buf, r);
        }
    }
    if (mapsIn >= 0) close(mapsIn);
    if (mapsOut >= 0) close(mapsOut);
    signal(sig, SIG_DFL);
    raise(sig);
}

int main(int argc, char** argv)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = EasCrashHandler;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);

    // MUST happen once, before any curl_easy_* use, and before other threads start.
    // Without it the SSL backend's internal init can be left incomplete, causing a
    // NULL deref deep in the OpenSSL handshake on the first HTTPS connect (curl
    // auto-inits on curl_easy_init() otherwise, but not reliably enough for this
    // build/version combination).
    curl_global_init(CURL_GLOBAL_ALL);

    EasServiceApp app;
    return app.main(argc, argv);
}
