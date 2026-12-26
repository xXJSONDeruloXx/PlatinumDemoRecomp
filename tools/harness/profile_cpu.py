"""Sample what the running game's threads do, and report where the time goes.

    python profile_cpu.py [--seconds 10] [--top 25] [--map ../../build/PlatinumDemoRecomp.map]

Looks at every thread of the game some hundred times per second. Threads that wait are told from
those that work by the processor time that Windows counts for them. The addresses are sorted into the
game's own code, the modules of the runtime, and the system. With the map that the build leaves behind, the
functions of the runtime get their names.
"""
import argparse
import bisect
import ctypes as c
import ctypes.wintypes as w
import subprocess
import time
from collections import Counter, defaultdict

k = c.WinDLL("kernel32", use_last_error=True)
psapi = c.WinDLL("psapi", use_last_error=True)
for name in ("OpenProcess", "OpenThread", "CreateToolhelp32Snapshot"):
    getattr(k, name).restype = w.HANDLE


class ThreadEntry(c.Structure):
    _fields_ = [("size", w.DWORD), ("usage", w.DWORD), ("tid", w.DWORD), ("pid", w.DWORD),
                ("base", w.LONG), ("delta", w.LONG), ("flags", w.DWORD)]


class Context(c.Structure):
    _align_ = 16
    _fields_ = [("home", c.c_ulonglong * 6), ("flags", w.DWORD), ("mxcsr", w.DWORD), ("segments", w.WORD * 6),
                ("eflags", w.DWORD), ("debug", c.c_ulonglong * 6), ("registers", c.c_ulonglong * 16),
                ("rip", c.c_ulonglong), ("rest", c.c_byte * 1100)]


class ModuleInfo(c.Structure):
    _fields_ = [("base", c.c_void_p), ("size", w.DWORD), ("entry", c.c_void_p)]


def process_id():
    listing = subprocess.run(["tasklist", "/fi", "imagename eq PlatinumDemoRecomp.exe", "/fo", "csv", "/nh"],
                             capture_output=True, text=True).stdout
    return int(listing.split('","')[1])


def threads(pid):
    snapshot = k.CreateToolhelp32Snapshot(4, 0)
    entry = ThreadEntry(size=c.sizeof(ThreadEntry))
    more = k.Thread32First(w.HANDLE(snapshot), c.byref(entry))
    while more:
        if entry.pid == pid:
            yield entry.tid
        more = k.Thread32Next(w.HANDLE(snapshot), c.byref(entry))
    k.CloseHandle(w.HANDLE(snapshot))


def modules(process):
    handles = (w.HMODULE * 1024)()
    needed = w.DWORD()
    psapi.EnumProcessModulesEx(process, handles, c.sizeof(handles), c.byref(needed), 3)
    result = []
    for handle in handles[:needed.value // c.sizeof(w.HMODULE)]:
        name = c.create_unicode_buffer(260)
        psapi.GetModuleBaseNameW(process, w.HMODULE(handle), name, 260)
        info = ModuleInfo()
        psapi.GetModuleInformation(process, w.HMODULE(handle), c.byref(info), c.sizeof(info))
        result.append((info.base, info.base + info.size, name.value))
    return result


def thread_times(thread):
    """The time spent in the kernel, and outside of it."""
    times = [w.FILETIME() for _ in range(4)]
    k.GetThreadTimes(thread, *map(c.byref, times))
    return [(t.dwHighDateTime << 32 | t.dwLowDateTime) / 1e7 for t in times[2:]]


def busy_time(thread):
    return sum(thread_times(thread))


def exports(name):
    """The functions of a library of Windows, by their offset."""
    k.GetModuleHandleW.restype = c.c_void_p
    base = k.GetModuleHandleW(name)
    if not base:
        return []

    def word(offset):
        return c.c_uint32.from_address(base + offset).value

    directory = word(word(0x3C) + 0x88)
    count, functions, names, ordinals = (word(directory + i) for i in (24, 28, 32, 36))
    result = []
    for i in range(count):
        ordinal = c.c_uint16.from_address(base + ordinals + 2 * i).value
        result.append((word(functions + 4 * ordinal), c.string_at(base + word(names + 4 * i)).decode()))
    return sorted(result)


def thread_name(thread):
    text = c.c_wchar_p()
    if k.GetThreadDescription(thread, c.byref(text)) < 0:
        return ""
    return text.value or ""


def functions(path):
    """The functions that a map of the linker lists, by their offset."""
    result = []
    base = 0
    for line in open(path, encoding="utf-8", errors="replace"):
        fields = line.split()
        if line.startswith(" Preferred load address"):
            base = int(fields[-1], 16)
        elif len(fields) >= 4 and fields[0].startswith("0001:") and len(fields[2]) == 16:
            result.append((int(fields[2], 16) - base, fields[1]))
    return sorted(result)


def readable(name):
    """The scope and the name out of a decorated one."""
    if not name.startswith("?"):
        return name
    parts = name.lstrip("?").split("@@")[0].split("@")
    return "::".join(reversed(parts[:4]))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--seconds", type=float, default=10)
    parser.add_argument("--top", type=int, default=25)
    parser.add_argument("--block", type=lambda v: int(v, 0), default=0x40, help="size of a spot in the game's code")
    parser.add_argument("--map")
    parser.add_argument("--callers", action="store_true", help="say what the libraries work for (with --map)")
    parser.add_argument("--thread",help="only the threads whose name has this in it")
    args = parser.parse_args()

    pid = process_id()
    process = w.HANDLE(k.OpenProcess(0x0410, False, pid))
    loaded = modules(process)
    handles = {tid: w.HANDLE(k.OpenThread(0x004A, False, tid)) for tid in threads(pid)}
    before = {tid: busy_time(handle) for tid, handle in handles.items()}
    before_split = {tid: thread_times(handle) for tid, handle in handles.items()}
    context = Context()
    context.flags = 0x100001  # Only the instruction and the stack pointer.
    program = next((low, high) for low, high, name in loaded if name == "PlatinumDemoRecomp.exe")
    listed = functions(args.map) if args.map else []
    starts = [at for at, _ in listed]
    code_end = program[0] + starts[-1] if starts else program[1]
    stack, got = (c.c_ulonglong * 256)(), c.c_size_t()
    k.ReadProcessMemory.argtypes = [w.HANDLE, c.c_void_p, c.c_void_p, c.c_size_t, c.c_void_p]
    spots, places, exact = (defaultdict(Counter) for _ in range(3))
    start, rounds = time.perf_counter(), 0
    last = dict(before)
    while time.perf_counter() - start < args.seconds:
        rounds += 1
        if rounds % 50 == 1:  # Look only at threads that work.
            now = {tid: busy_time(handle) for tid, handle in handles.items()}
            active = [tid for tid in handles if rounds == 1 or now[tid] > last[tid]]
            last = now
        for tid in active:
            if k.SuspendThread(handles[tid]) == 0xFFFFFFFF:
                continue
            good = k.GetThreadContext(handles[tid], c.byref(context))
            rip, caller = context.rip, None
            if good and args.callers and not program[0] <= rip < code_end:
                # The nearest thing on the stack that points into the code of the runtime. It can be left over
                # from an earlier call, which is rare enough.
                k.ReadProcessMemory(process, context.registers[4], stack, c.sizeof(stack), c.byref(got))
                caller = next((v for v in stack[:got.value // 8] if program[0] <= v < code_end), None)
            k.ResumeThread(handles[tid])
            if good:
                place = next((name for low, high, name in loaded if low <= rip < high), None)
                if place is None:
                    place = "game" if rip < 0x1000000000 else "made at run time"
                places[tid][place] += 1
                spots[tid][place, rip // args.block * args.block] += 1
                exact[tid][place, rip, caller] += 1
        time.sleep(0.002)
    elapsed = time.perf_counter() - start
    split = {tid: [(b - a) / elapsed for a, b in zip(before_split[tid], thread_times(handle))]
             for tid, handle in handles.items()}
    share = {tid: (busy_time(handle) - before[tid]) / elapsed for tid, handle in handles.items()}
    print(f"{rounds / elapsed:.0f} looks per second, {sum(share.values()):.1f} processors busy")
    total = Counter()
    for tid in sorted(share, key=share.get, reverse=True)[:14]:
        seen = sum(places[tid].values()) or 1
        print(f"{split[tid][1]:6.0%} and {split[tid][0]:4.0%} in the kernel  {thread_name(handles[tid]):28} " +
              ", ".join(f"{name} {count / seen:.0%}" for name, count in places[tid].most_common(4)))
    if args.thread:
        share = {tid: value for tid, value in share.items() if args.thread in thread_name(handles[tid])}
    if args.map:
        def function(address):
            return readable(listed[bisect.bisect_right(starts, address - program[0]) - 1][1])

        named = Counter()
        for tid in share:
            seen = sum(exact[tid].values()) or 1
            for (place, rip, caller), count in exact[tid].items():
                if place == "PlatinumDemoRecomp.exe":
                    place = function(rip)
                elif caller:
                    place += " for " + function(caller)
                named[place] += share[tid] * count / seen
        print("functions, in processors:")
        for name, amount in named.most_common(args.top):
            print(f"{amount:7.3f}  {name}")
        return
    for tid in share:
        seen = sum(spots[tid].values()) or 1
        for spot, count in spots[tid].items():
            total[spot] += share[tid] * count / seen
    known = {name: exports(name) for name in ("ntdll.dll", "win32u.dll")}
    print("spots, in processors:")
    for (place, address), amount in total.most_common(args.top):
        base = next((low for low, high, name in loaded if name == place), 0)
        offset = address - base
        inside = [name for at, name in known.get(place, []) if offset - 0x10 <= at < offset + args.block]
        print(f"{amount:7.3f}  {place} {offset:#x} {' '.join(inside[:4])}")


if __name__ == "__main__":
    main()
