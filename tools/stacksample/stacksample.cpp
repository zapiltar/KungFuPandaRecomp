// stacksample: samples the host call stacks of every thread of a running process with
// dbghelp (PDB symbols) and prints, per thread, the most frequent stacks. Read only: each
// thread is suspended only for the moment its context is read.
//   stacksample.exe <pid> [samples=20] [interval_ms=100] [depth=24]
// Build: tools\vsenv.bat call tools\stacksample\build.bat
#include <windows.h>
#include <dbghelp.h>
#include <tlhelp32.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

static std::string Sym(HANDLE proc, DWORD64 a) {
  alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 512];
  auto* si = reinterpret_cast<SYMBOL_INFO*>(buf);
  si->SizeOfStruct = sizeof(SYMBOL_INFO);
  si->MaxNameLen = 511;
  DWORD64 disp = 0;
  char out[700];
  IMAGEHLP_MODULE64 mi{};
  mi.SizeOfStruct = sizeof(mi);
  const char* mod = SymGetModuleInfo64(proc, a, &mi) ? mi.ModuleName : "?";
  if (SymFromAddr(proc, a, &disp, si))
    std::snprintf(out, sizeof(out), "%s!%s+0x%llx", mod, si->Name, (unsigned long long)disp);
  else
    std::snprintf(out, sizeof(out), "%s!0x%llx", mod, (unsigned long long)a);
  return out;
}

int main(int argc, char** argv) {
  if (argc < 2) { std::fprintf(stderr, "usage: stacksample <pid> [samples] [interval_ms] [depth]\n"); return 1; }
  DWORD pid = std::strtoul(argv[1], nullptr, 0);
  int samples = argc > 2 ? std::atoi(argv[2]) : 20;
  int interval = argc > 3 ? std::atoi(argv[3]) : 100;
  int depth = argc > 4 ? std::atoi(argv[4]) : 24;
  HANDLE proc = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
  if (!proc) { std::fprintf(stderr, "OpenProcess failed %lu\n", GetLastError()); return 1; }
  SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
  if (!SymInitialize(proc, nullptr, TRUE)) { std::fprintf(stderr, "SymInitialize failed\n"); return 1; }

  // tid -> (stack -> count)
  std::map<DWORD, std::map<std::vector<DWORD64>, int>> hits;
  std::map<DWORD, std::wstring> names;
  for (int s = 0; s < samples; ++s) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 te{sizeof(te)};
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
      if (te.th32OwnerProcessID != pid) continue;
      HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION,
                             FALSE, te.th32ThreadID);
      if (!th) continue;
      if (!names.count(te.th32ThreadID)) {
        PWSTR d = nullptr;
        if (SUCCEEDED(GetThreadDescription(th, &d)) && d) { names[te.th32ThreadID] = d; LocalFree(d); }
      }
      if (SuspendThread(th) != (DWORD)-1) {
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_FULL;
        std::vector<DWORD64> st;
        if (GetThreadContext(th, &ctx)) {
          STACKFRAME64 f{};
          f.AddrPC.Offset = ctx.Rip; f.AddrPC.Mode = AddrModeFlat;
          f.AddrFrame.Offset = ctx.Rbp; f.AddrFrame.Mode = AddrModeFlat;
          f.AddrStack.Offset = ctx.Rsp; f.AddrStack.Mode = AddrModeFlat;
          for (int i = 0; i < depth; ++i) {
            if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, proc, th, &f, &ctx, nullptr,
                             SymFunctionTableAccess64, SymGetModuleBase64, nullptr) || !f.AddrPC.Offset)
              break;
            st.push_back(f.AddrPC.Offset);
          }
        }
        ResumeThread(th);
        if (!st.empty()) hits[te.th32ThreadID][st]++;
      }
      CloseHandle(th);
    }
    CloseHandle(snap);
    Sleep(interval);
  }
  for (auto& [tid, m] : hits) {
    std::vector<std::pair<int, const std::vector<DWORD64>*>> v;
    for (auto& [st, n] : m) v.push_back({n, &st});
    std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.first > b.first; });
    std::printf("=== thread %lu '%ls' (%zu distinct stacks)\n", tid,
                names.count(tid) ? names[tid].c_str() : L"", v.size());
    for (size_t i = 0; i < v.size() && i < 2; ++i) {
      std::printf("  [%d/%d]\n", v[i].first, samples);
      for (DWORD64 a : *v[i].second) std::printf("    %s\n", Sym(proc, a).c_str());
    }
  }
  SymCleanup(proc);
  return 0;
}
