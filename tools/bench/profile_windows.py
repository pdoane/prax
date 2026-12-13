"""The Windows recorder of tools/bench/profile.py: samples a harness's threads from outside the process and names
their frames from the harness's PDB.

Windows' own sampling profiler (ETW, through wpr or xperf) needs an elevated session. This one needs nothing: every
millisecond it suspends each thread of the harness that ran since the last tick, as QueryThreadCycleTime tells, reads
its registers, walks its stack with the unwind data that x64 code carries (StackWalk64), and resumes it. A thread that
waits takes no samples, as in the Time Profiler. When the recording ends, the harness is suspended whole while
dbghelp names each frame, with the functions that inlining hid inside it, and the innermost line of each sample.
"""

import collections
import ctypes
import ctypes.wintypes as wt
import os
import subprocess
import sys
import time

KERNEL32 = ctypes.WinDLL("kernel32", use_last_error=True)

# The dbghelp of the Debugging Tools for Windows, which is newer than the system's, if it is installed.
DEBUGGERS = os.path.join(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)"), "Windows Kits", "10",
                         "Debuggers", "x64", "dbghelp.dll")

PROCESS_ALL_ACCESS = 0x1F0FFF
THREAD_SUSPEND_RESUME = 0x0002
THREAD_GET_CONTEXT = 0x0008
THREAD_QUERY_INFORMATION = 0x0040
TH32CS_SNAPTHREAD = 0x4
IMAGE_FILE_MACHINE_AMD64 = 0x8664
CONTEXT_FULL = 0x10000B
SYMOPT_UNDNAME = 0x2
SYMOPT_DEFERRED_LOADS = 0x4
SYMOPT_LOAD_LINES = 0x10
SYMOPT_FAIL_CRITICAL_ERRORS = 0x200

# The offsets of the members of CONTEXT and STACKFRAME64 that the walk reads and writes. CONTEXT is 16-byte aligned.
CONTEXT_SIZE = 0x4D0
CONTEXT_FLAGS = 0x30
CONTEXT_RSP = 0x98
CONTEXT_RBP = 0xA0
CONTEXT_RIP = 0xF8
FRAME_SIZE = 0x200          # STACKFRAME64 is smaller; the rest is zero
FRAME_PC, FRAME_FRAME, FRAME_STACK = 0x00, 0x20, 0x30
ADDRESS_MODE = 0x0C         # within an ADDRESS64
ADDR_MODE_FLAT = 3

# The deepest stack that a sample keeps.
MAX_FRAMES = 64


class THREADENTRY32(ctypes.Structure):
    _fields_ = [("dwSize", wt.DWORD), ("cntUsage", wt.DWORD), ("th32ThreadID", wt.DWORD),
                ("th32OwnerProcessID", wt.DWORD), ("tpBasePri", wt.LONG), ("tpDeltaPri", wt.LONG),
                ("dwFlags", wt.DWORD)]


class SYMBOL_INFOW(ctypes.Structure):
    _fields_ = [("SizeOfStruct", wt.ULONG), ("TypeIndex", wt.ULONG), ("Reserved", ctypes.c_uint64 * 2),
                ("Index", wt.ULONG), ("Size", wt.ULONG), ("ModBase", ctypes.c_uint64), ("Flags", wt.ULONG),
                ("Value", ctypes.c_uint64), ("Address", ctypes.c_uint64), ("Register", wt.ULONG),
                ("Scope", wt.ULONG), ("Tag", wt.ULONG), ("NameLen", wt.ULONG), ("MaxNameLen", wt.ULONG),
                ("Name", ctypes.c_wchar * 1)]


class IMAGEHLP_LINEW64(ctypes.Structure):
    _fields_ = [("SizeOfStruct", wt.DWORD), ("Key", ctypes.c_void_p), ("LineNumber", wt.DWORD),
                ("FileName", ctypes.c_wchar_p), ("Address", ctypes.c_uint64)]


class IMAGEHLP_MODULEW64(ctypes.Structure):
    _fields_ = [("SizeOfStruct", wt.DWORD), ("BaseOfImage", ctypes.c_uint64), ("ImageSize", wt.DWORD),
                ("TimeDateStamp", wt.DWORD), ("CheckSum", wt.DWORD), ("NumSyms", wt.DWORD), ("SymType", wt.DWORD),
                ("ModuleName", ctypes.c_wchar * 32), ("ImageName", ctypes.c_wchar * 256),
                ("LoadedImageName", ctypes.c_wchar * 256), ("LoadedPdbName", ctypes.c_wchar * 256),
                ("CVSig", wt.DWORD), ("CVData", ctypes.c_wchar * 780), ("PdbSig", wt.DWORD),
                ("PdbSig70", ctypes.c_byte * 16), ("PdbAge", wt.DWORD), ("PdbUnmatched", wt.BOOL),
                ("DbgUnmatched", wt.BOOL), ("LineNumbers", wt.BOOL), ("GlobalSymbols", wt.BOOL),
                ("TypeInfo", wt.BOOL), ("SourceIndexed", wt.BOOL), ("Publics", wt.BOOL),
                ("MachineType", wt.DWORD), ("Reserved", wt.DWORD)]


def dbghelp():
    lib = ctypes.WinDLL(DEBUGGERS if os.path.exists(DEBUGGERS) else "dbghelp", use_last_error=True)
    lib.SymInitializeW.argtypes = [wt.HANDLE, ctypes.c_wchar_p, wt.BOOL]
    lib.SymRefreshModuleList.argtypes = [wt.HANDLE]
    lib.SymCleanup.argtypes = [wt.HANDLE]
    lib.SymFunctionTableAccess64.restype = ctypes.c_void_p
    lib.SymFunctionTableAccess64.argtypes = [wt.HANDLE, ctypes.c_uint64]
    lib.SymGetModuleBase64.restype = ctypes.c_uint64
    lib.SymGetModuleBase64.argtypes = [wt.HANDLE, ctypes.c_uint64]
    lib.StackWalk64.argtypes = [wt.DWORD, wt.HANDLE, wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p,
                                ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p]
    lib.SymFromAddrW.argtypes = [wt.HANDLE, ctypes.c_uint64, ctypes.POINTER(ctypes.c_uint64), ctypes.c_void_p]
    lib.SymFromInlineContextW.argtypes = [wt.HANDLE, ctypes.c_uint64, wt.ULONG, ctypes.POINTER(ctypes.c_uint64),
                                          ctypes.c_void_p]
    lib.SymGetLineFromAddrW64.argtypes = [wt.HANDLE, ctypes.c_uint64, ctypes.POINTER(wt.DWORD),
                                          ctypes.POINTER(IMAGEHLP_LINEW64)]
    lib.SymGetLineFromInlineContextW.argtypes = [wt.HANDLE, ctypes.c_uint64, wt.ULONG, ctypes.c_uint64,
                                                 ctypes.POINTER(wt.DWORD), ctypes.POINTER(IMAGEHLP_LINEW64)]
    lib.SymAddrIncludeInlineTrace.restype = wt.DWORD
    lib.SymAddrIncludeInlineTrace.argtypes = [wt.HANDLE, ctypes.c_uint64]
    lib.SymQueryInlineTrace.argtypes = [wt.HANDLE, ctypes.c_uint64, wt.DWORD, ctypes.c_uint64, ctypes.c_uint64,
                                        ctypes.POINTER(wt.DWORD), ctypes.POINTER(wt.DWORD)]
    lib.SymGetModuleInfoW64.argtypes = [wt.HANDLE, ctypes.c_uint64, ctypes.POINTER(IMAGEHLP_MODULEW64)]
    lib.SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES | SYMOPT_FAIL_CRITICAL_ERRORS)
    return lib


KERNEL32.OpenProcess.restype = wt.HANDLE
KERNEL32.OpenThread.restype = wt.HANDLE
KERNEL32.CreateToolhelp32Snapshot.restype = wt.HANDLE
KERNEL32.GetThreadContext.argtypes = [wt.HANDLE, ctypes.c_void_p]
KERNEL32.SuspendThread.argtypes = [wt.HANDLE]
KERNEL32.ResumeThread.argtypes = [wt.HANDLE]
KERNEL32.CloseHandle.argtypes = [wt.HANDLE]
KERNEL32.QueryThreadCycleTime.argtypes = [wt.HANDLE, ctypes.POINTER(ctypes.c_uint64)]
KERNEL32.Thread32First.argtypes = [wt.HANDLE, ctypes.POINTER(THREADENTRY32)]
KERNEL32.Thread32Next.argtypes = [wt.HANDLE, ctypes.POINTER(THREADENTRY32)]


def thread_ids(pid):
    """The ids of the threads of process `pid`."""
    snapshot = KERNEL32.CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0)
    entry = THREADENTRY32(dwSize=ctypes.sizeof(THREADENTRY32))
    ids = []
    more = KERNEL32.Thread32First(snapshot, ctypes.byref(entry))
    while more:
        if entry.th32OwnerProcessID == pid:
            ids.append(entry.th32ThreadID)
        more = KERNEL32.Thread32Next(snapshot, ctypes.byref(entry))
    KERNEL32.CloseHandle(snapshot)
    return ids


class Sampler:
    """Samples the threads of a running process."""

    def __init__(self, process):
        self.help = dbghelp()
        self.process = process
        self.threads = {}       # id: [handle, cycles]
        context = ctypes.create_string_buffer(CONTEXT_SIZE + 16)
        self.context = ctypes.addressof(context) + (-ctypes.addressof(context) % 16)
        self.context_buffer = context
        self.frame = ctypes.create_string_buffer(FRAME_SIZE)
        self.table_access = ctypes.cast(self.help.SymFunctionTableAccess64, ctypes.c_void_p)
        self.module_base = ctypes.cast(self.help.SymGetModuleBase64, ctypes.c_void_p)
        if not self.help.SymInitializeW(process, None, True):
            sys.exit("profile: dbghelp could not attach to the harness")

    def refresh(self, pid):
        """Opens the threads that started since the last refresh, and learns of the modules that loaded."""
        for tid in thread_ids(pid):
            if tid not in self.threads:
                handle = KERNEL32.OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION,
                                             False, tid)
                if handle:
                    self.threads[tid] = [handle, 0]
        self.help.SymRefreshModuleList(self.process)

    def running(self):
        """The handles of the threads that ran since the last call."""
        out = []
        cycles = ctypes.c_uint64()
        for state in self.threads.values():
            if KERNEL32.QueryThreadCycleTime(state[0], ctypes.byref(cycles)) and cycles.value != state[1]:
                state[1] = cycles.value
                out.append(state[0])
        return out

    def stack(self, thread):
        """The return addresses of a thread's stack, innermost first, starting with its instruction pointer."""
        if KERNEL32.SuspendThread(thread) == 0xFFFFFFFF:
            return []
        try:
            ctypes.memset(self.context, 0, CONTEXT_SIZE)
            ctypes.c_uint32.from_address(self.context + CONTEXT_FLAGS).value = CONTEXT_FULL
            if not KERNEL32.GetThreadContext(thread, self.context):
                return []
            ctypes.memset(self.frame, 0, FRAME_SIZE)
            base = ctypes.addressof(self.frame)
            for offset, register in ((FRAME_PC, CONTEXT_RIP), (FRAME_FRAME, CONTEXT_RBP), (FRAME_STACK, CONTEXT_RSP)):
                ctypes.c_uint64.from_address(base + offset).value = \
                    ctypes.c_uint64.from_address(self.context + register).value
                ctypes.c_int32.from_address(base + offset + ADDRESS_MODE).value = ADDR_MODE_FLAT
            addresses = []
            while len(addresses) < MAX_FRAMES:
                if not self.help.StackWalk64(IMAGE_FILE_MACHINE_AMD64, self.process, thread, base, self.context,
                                             None, self.table_access, self.module_base, None):
                    break
                pc = ctypes.c_uint64.from_address(base + FRAME_PC).value
                if pc == 0:
                    break
                addresses.append(pc)
            return addresses
        finally:
            KERNEL32.ResumeThread(thread)

    def suspend_all(self):
        for state in self.threads.values():
            KERNEL32.SuspendThread(state[0])

    def close(self):
        for state in self.threads.values():
            KERNEL32.CloseHandle(state[0])


class Names:
    """Names addresses of the process: each frame's function, with the functions inlined into it, and lines."""

    def __init__(self, sampler):
        self.help = sampler.help
        self.process = sampler.process
        self.symbol = ctypes.create_string_buffer(ctypes.sizeof(SYMBOL_INFOW) + 2048)
        self.info = ctypes.cast(self.symbol, ctypes.POINTER(SYMBOL_INFOW)).contents
        self.cache = {}

    def _name(self, address, context=None):
        self.info.SizeOfStruct = ctypes.sizeof(SYMBOL_INFOW)
        self.info.MaxNameLen = 1000
        displacement = ctypes.c_uint64()
        if context is None:
            ok = self.help.SymFromAddrW(self.process, address, ctypes.byref(displacement), self.symbol)
        else:
            ok = self.help.SymFromInlineContextW(self.process, address, context, ctypes.byref(displacement),
                                                 self.symbol)
        if not ok:
            return None
        return ctypes.wstring_at(ctypes.addressof(self.symbol) + SYMBOL_INFOW.Name.offset, self.info.NameLen)

    def _line(self, address, context=None):
        line = IMAGEHLP_LINEW64(SizeOfStruct=ctypes.sizeof(IMAGEHLP_LINEW64))
        displacement = wt.DWORD()
        if context is None:
            ok = self.help.SymGetLineFromAddrW64(self.process, address, ctypes.byref(displacement), ctypes.byref(line))
        else:
            ok = self.help.SymGetLineFromInlineContextW(self.process, address, context, 0, ctypes.byref(displacement),
                                                        ctypes.byref(line))
        if not ok or not line.FileName:
            return None
        return "%s:%d" % (os.path.basename(line.FileName), line.LineNumber)

    def _module(self, address):
        module = IMAGEHLP_MODULEW64(SizeOfStruct=ctypes.sizeof(IMAGEHLP_MODULEW64))
        if self.help.SymGetModuleInfoW64(self.process, address, ctypes.byref(module)):
            return module.ModuleName
        return "?"

    def frames(self, address):
        """The functions of the code at `address`, innermost first: those inlined there, then the one it is in, each
        with its line and whether it was inlined."""
        if address in self.cache:
            return self.cache[address]
        out = []
        count = self.help.SymAddrIncludeInlineTrace(self.process, address)
        context, index = wt.DWORD(), wt.DWORD()
        if count and self.help.SymQueryInlineTrace(self.process, address, 0, address, address, ctypes.byref(context),
                                                   ctypes.byref(index)):
            for i in range(count):
                name = self._name(address, context.value + i)
                if name:
                    out.append((name, self._line(address, context.value + i), True))
        name = self._name(address)
        out.append((name or self._module(address), self._line(address) if name else None, False))
        self.cache[address] = out
        return out


def record(binary, args, seconds, cwd):
    """Runs the harness for `seconds` and returns its samples: each the stack of one thread at one tick, innermost
    first, as (function, line, inlined) frames, the inlined functions included."""
    process = subprocess.Popen([os.path.abspath(binary)] + args, cwd=cwd, stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL)
    handle = KERNEL32.OpenProcess(PROCESS_ALL_ACCESS, False, process.pid)
    if not handle:
        process.kill()
        sys.exit("profile: could not open the harness's process")
    # The harness's main module loads before it runs, which dbghelp attaches after.
    time.sleep(0.05)
    sampler = Sampler(handle)
    raw = []
    try:
        sampler.refresh(process.pid)
        sampler.running()
        start = time.perf_counter()
        refreshed = start
        while process.poll() is None:
            now = time.perf_counter()
            if now - start >= seconds:
                break
            if now - refreshed >= 0.25:
                sampler.refresh(process.pid)
                refreshed = now
            for thread in sampler.running():
                stack = sampler.stack(thread)
                if stack:
                    raw.append(tuple(stack))
            time.sleep(0.001)
        if process.poll() is not None:
            sys.exit("profile: the harness exited after %.1f s" % (time.perf_counter() - start))
        # The process holds still while its frames are named, so that its modules stay where they were.
        sampler.suspend_all()
        names = Names(sampler)
        stacks = []
        for stack in raw:
            frames = []
            for depth, address in enumerate(stack):
                # A return address names the instruction after the call, which may begin the next line.
                frames.extend(names.frames(address if depth == 0 else address - 1))
            stacks.append(frames)
        return stacks
    finally:
        process.kill()
        process.wait()
        sampler.help.SymCleanup(handle)
        sampler.close()
        KERNEL32.CloseHandle(handle)


def tally(stacks, short, under):
    """Returns the samples' count, and the shares that each function took on its own and including what it calls, and
    that each innermost line took, as profile.tally does."""
    if under:
        stacks = [s for s in stacks if any(under in name for name, _, _ in s)]
    total = max(1, len(stacks))
    own, inclusive, by_line = collections.Counter(), collections.Counter(), collections.Counter()
    for stack in stacks:
        # A function on its own is the one that the code was compiled into, as in the Time Profiler's stacks, and the
        # line is the innermost, of the functions inlined into it.
        own[short(next(name for name, _, inlined in stack if not inlined))] += 1
        for name in set(short(n) for n, _, _ in stack):
            inclusive[name] += 1
        name, line, _ = stack[0]
        by_line["%s %s" % (line or "?", short(name))] += 1
    share = lambda counter: {k: 100.0 * v / total for k, v in counter.items()}
    return len(stacks), share(own), share(inclusive), share(by_line)
