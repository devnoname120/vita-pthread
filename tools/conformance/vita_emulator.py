#!/usr/bin/env python3
"""Runs a linked (not yet converted) Vita ELF in Unicorn with a small model of
the SCE kernel.  Threads are switched at random instruction counts, from a
fixed seed, so races repeat.

This is a stand-in for the console.  The program code is the real one, the
kernel is not: every thread gets its turn whatever its priority, sleeping takes
no time, and a function that is not modeled ends the run.

    vita_emulator.py PROGRAM.elf [SEED]
"""
from __future__ import annotations

import datetime
import os
from pathlib import Path
import random
import re
import struct
import sys

# macOS may refuse to load the library that pip installed; a signed copy can be
# put into this folder.
_COPY = Path(__file__).resolve().parents[2] / "build/weak-link/unicorn"
if _COPY.is_dir():
    os.environ.setdefault("LIBUNICORN_PATH", str(_COPY))

import unicorn as U
import unicorn.arm_const as A

MASK = 0xFFFFFFFF
TIMEOUT, UNKNOWN_UID, NO_THREAD = 0x80028005, 0x80028001, 0x80028021
EVF_COND, TRY_FAILED, NOT_OWNED = 0x800280E3, 0x80028145, 0x80028146
MAGIC_RETURN = 0x70000000
INSTRUCTIONS_PER_US = 100
LIMIT = int(os.environ.get("PTE_EMULATOR_LIMIT", 400_000_000))
# Threads in one process, dormant ones included.
THREAD_MAX = 128
TOO_MANY = 0x8002450D
EPOCH = datetime.datetime(1970, 1, 1)
BAD_AFFINITY = 0x80028025


class Elf:
    def __init__(self, name: Path) -> None:
        data = self.data = name.read_bytes()
        self.entry, phoff, shoff = struct.unpack_from("<III", data, 24)
        phsize, phnum, shsize, shnum, _ = struct.unpack_from("<HHHHH", data, 42)
        self.segments = []
        for index in range(phnum):
            kind, offset, vaddr, _, filesz, memsz = struct.unpack_from(
                "<IIIIII", data, phoff + index * phsize)
            if kind == 1:
                self.segments.append((vaddr, data[offset:offset + filesz],
                                      memsz))
        sections = [struct.unpack_from("<IIIIIIIIII", data,
                                       shoff + index * shsize)
                    for index in range(shnum)]
        self.symbols, self.functions = {}, []
        for section in sections:
            if section[1] != 2:
                continue
            strings = sections[section[6]][4]
            for offset in range(section[4], section[4] + section[5], 16):
                at, value, size, info, _, shndx = struct.unpack_from(
                    "<IIIBBH", data, offset)
                start = strings + at
                text = data[start:data.index(b"\0", start)].decode()
                if shndx and text and not text.startswith("$"):
                    self.symbols[text] = value
                    if info & 15 == 2:
                        self.functions.append((value & ~1, size, text))
        self.functions.sort()

    def where(self, address: int) -> str:
        best = "?"
        for start, _, name in self.functions:
            if start > address:
                break
            best = f"{name}+0x{address - start:x}"
        return best


class Thread:
    def __init__(self, uid, name, entry, stack, size, priority) -> None:
        self.uid, self.name, self.entry = uid, name, entry
        self.stack, self.size, self.priority = stack, size, priority
        self.context = None
        self.started = self.ended = False
        self.status = 0
        self.wait = None            # callable returning a result or None
        self.deadline = None
        self.on_timeout = TIMEOUT
        self.tls = 0
        self.affinity = 0


class Machine:
    def __init__(self, elf: Elf, seed: int) -> None:
        self.elf, self.random = elf, random.Random(seed)
        uc = self.uc = U.Uc(U.UC_ARCH_ARM, U.UC_MODE_ARM)
        uc.ctl_set_cpu_model(A.UC_CPU_ARM_CORTEX_A9)
        for vaddr, content, memsz in elf.segments:
            low = vaddr & ~0xFFF
            high = (vaddr + memsz + 0xFFF) & ~0xFFF
            uc.mem_map(low, high - low)
            uc.mem_write(vaddr, content)
        uc.mem_map(MAGIC_RETURN, 0x1000)
        self.heap = 0x90000000
        uc.reg_write(A.UC_ARM_REG_C1_C0_2,
                     uc.reg_read(A.UC_ARM_REG_C1_C0_2) | (0xF << 20))
        uc.reg_write(A.UC_ARM_REG_FPEXC, 0x40000000)
        self.fresh = uc.context_save()
        self.stubs = {}
        for name, address in elf.symbols.items():
            if re.match(r"sce[A-Z]", name):
                self.stubs.setdefault(address & ~1, name)
        low, high = min(self.stubs), max(self.stubs)
        uc.hook_add(U.UC_HOOK_CODE, self.stub, begin=low, end=high + 15)
        uc.hook_add(U.UC_HOOK_CODE, self.returned, begin=MAGIC_RETURN,
                    end=MAGIC_RETURN + 4)
        self.objects, self.next_uid = {}, 0x40010001
        self.threads, self.current = [], None
        self.now = 1_000_000        # nanoseconds
        self.executed = 0
        self.output, self.finished, self.reschedule = [], None, False
        main = self.create_thread("main", elf.entry, 0x40000, 160)
        self.start_thread(main, 0, 0)

    # Memory helpers
    def allocate(self, size: int) -> int:
        size = (size + 0xFFF) & ~0xFFF
        base = self.heap
        self.uc.mem_map(base, size)
        self.heap += size + 0x1000
        return base

    def word(self, address: int) -> int:
        return struct.unpack("<I", self.uc.mem_read(address, 4))[0]

    def store(self, address: int, *values: int) -> None:
        if address:
            self.uc.mem_write(address, struct.pack(
                f"<{len(values)}I", *(value & MASK for value in values)))

    def text(self, address: int) -> str:
        raw = b""
        while address and b"\0" not in raw and len(raw) < 4096:
            raw += bytes(self.uc.mem_read(address + len(raw), 1))
        return raw.split(b"\0")[0].decode(errors="replace")

    def release(self, base: int, size: int) -> None:
        self.uc.mem_unmap(base, (size + 0xFFF) & ~0xFFF)

    def forget_thread(self, uid: int) -> None:
        thread = self.objects.pop(uid, None)
        if isinstance(thread, Thread) and thread in self.threads:
            self.threads.remove(thread)
            if thread is not self.current:
                self.release(thread.stack, thread.size)
                self.release(thread.tls, 0x1000)

    def new(self, value) -> int:
        uid = self.next_uid
        self.next_uid += 2
        self.objects[uid] = value
        return uid

    # Threads
    def create_thread(self, name, entry, size, priority) -> Thread:
        size = max((size + 0xFFF) & ~0xFFF, 0x1000)
        stack = self.allocate(size)
        thread = Thread(0, name, entry, stack, size, priority)
        thread.uid = self.new(thread)
        thread.tls = self.allocate(0x1000)
        # The stack's limits, which SceFiber and this library's stack switch
        # update.
        self.store(thread.tls + 8, stack + size, stack)
        self.threads.append(thread)
        return thread

    def start_thread(self, thread, size, argument) -> None:
        saved = self.uc.context_save()
        top = thread.stack + thread.size - 0x100
        if size:
            top = (top - size) & ~7
            self.uc.mem_write(top, bytes(self.uc.mem_read(argument, size)))
        self.uc.context_restore(self.fresh)
        write = self.uc.reg_write
        write(A.UC_ARM_REG_SP, top)
        write(A.UC_ARM_REG_R0, size)
        write(A.UC_ARM_REG_R1, top if size else 0)
        write(A.UC_ARM_REG_LR, MAGIC_RETURN)
        write(A.UC_ARM_REG_C13_C0_3, thread.tls + 0x800)
        thread.context = self.uc.context_save()
        thread.resume = thread.entry
        thread.started = True
        self.uc.context_restore(saved)

    def returned(self, uc, address, size, _):
        self.end_thread(self.current, uc.reg_read(A.UC_ARM_REG_R0))

    def end_thread(self, thread, result) -> None:
        thread.ended, thread.status = True, result
        self.reschedule = True
        self.uc.emu_stop()

    def block(self, check, timeout_pointer=0, microseconds=None,
              failure=TIMEOUT) -> int | None:
        """Waits until check() gives a result."""
        result = check()
        if result is not None:
            return result
        thread = self.current
        thread.wait, thread.on_timeout = check, failure
        if timeout_pointer:
            microseconds = self.word(timeout_pointer)
        thread.deadline = (None if microseconds is None
                           else self.now + microseconds * 1000)
        self.reschedule = True
        self.uc.emu_stop()
        return None

    # Entry of an imported function
    def stub(self, uc, address, size, _):
        name = self.stubs.get(address)
        if name is None:
            return
        registers = [uc.reg_read(register) for register in (
            A.UC_ARM_REG_R0, A.UC_ARM_REG_R1, A.UC_ARM_REG_R2,
            A.UC_ARM_REG_R3)]
        stack = uc.reg_read(A.UC_ARM_REG_SP)
        high, low = self.word(self.current.tls + 8), \
            self.word(self.current.tls + 12)
        if not low <= stack <= high:
            # For some calls the kernel ends the process, with stop reason
            # 0x10006.  Which ones is not known, so none is allowed here.
            self.finished = (f"CRASH {name} called off the stack: "
                             f"{stack:08x} is not in {low:08x}..{high:08x}")
            uc.emu_stop()
            return
        handler = getattr(self, "do_" + name, None)
        if handler is None:
            self.finished = f"UNIMPLEMENTED {name}"
            uc.emu_stop()
            return
        result = handler(*registers, stack)
        lr = uc.reg_read(A.UC_ARM_REG_LR)
        if result is not None:
            uc.reg_write(A.UC_ARM_REG_R0, result & MASK)
            if result > MASK:
                uc.reg_write(A.UC_ARM_REG_R1, result >> 32)
        self.jump = lr
        uc.reg_write(A.UC_ARM_REG_PC, lr)
        self.left_stub = True
        uc.emu_stop()

    def do_sceClibPrintf(self, form, value, *_):
        self.output.append(self.text(value if self.text(form) == "%s"
                                     else form))
        return 0

    def do_sceClibVsnprintf(self, out, size, form, arguments, *_):
        pattern, result, index = self.text(form), "", 0
        while index < len(pattern):
            if pattern[index] != "%":
                result += pattern[index]
                index += 1
                continue
            index += 1
            while pattern[index] == "l":
                index += 1
            kind = pattern[index]
            index += 1
            if kind == "%":
                result += "%"
                continue
            value = self.word(arguments)
            arguments += 4
            if kind == "s":
                result += self.text(value)
            elif kind == "x":
                result += f"{value:x}"
            else:
                result += str(value - (1 << 32) if value >> 31 else value)
        raw = result.encode()[:size - 1] + b"\0"
        self.uc.mem_write(out, raw)
        return len(raw) - 1

    def do_sceClibMemset(self, target, value, size, *_):
        self.uc.mem_write(target, bytes([value & 255]) * size)
        return target

    def do_sceClibMemcpy(self, target, source, size, *_):
        self.uc.mem_write(target, bytes(self.uc.mem_read(source, size)))
        return target

    do_sceClibMemmove = do_sceClibMemcpy

    def do_sceIoWrite(self, _, source, size, *__):
        self.output.append(bytes(self.uc.mem_read(source, size))
                           .decode(errors="replace"))
        return size

    def do_sceIoOpen(self, *_):
        return self.new("file")

    def do_sceIoClose(self, *_):
        return 0

    do_sceIoSyncByFd = do_sceIoGetstatByFd = do_sceIoClose
    do_sceIoLseek32 = do_sceIoClose

    def do_sceIoRead(self, *_):
        return 0

    def do_sceKernelExitProcess(self, code, *_):
        self.finished = f"exit {code}"
        return 0

    def do_sceKernelGetProcessId(self, *_):
        return 0x10005

    def do_sceKernelGetProcessTimeWide(self, *_):
        value = self.now // 1000
        self.uc.reg_write(A.UC_ARM_REG_R1, value >> 32)
        return value & MASK

    def do_sceKernelGetProcessTimeLow(self, *_):
        return self.now // 1000 & MASK

    def do_sceKernelLibcGettimeofday(self, out, *_):
        value = self.now // 1000 + 1_790_000_000_000_000
        self.store(out, value // 1_000_000, value % 1_000_000)
        return 0

    # SceDateTime: six half-words and the microseconds
    def store_date(self, out: int, microseconds: int) -> None:
        moment = EPOCH + datetime.timedelta(microseconds=microseconds)
        self.uc.mem_write(out, struct.pack(
            "<6HI", moment.year, moment.month, moment.day, moment.hour,
            moment.minute, moment.second, moment.microsecond))

    def do_sceRtcGetCurrentClock(self, out, *_):
        self.store_date(out, self.now // 1000 + 1_790_000_000_000_000)
        return 0

    do_sceRtcGetCurrentClockLocalTime = do_sceRtcGetCurrentClock

    def do_sceRtcGetTime_t(self, date, out, *__):
        moment = self.load_date(date)
        if moment is None:
            return 0x80251080           # invalid year; what fstat gives
        self.store(out, int((moment - EPOCH).total_seconds()))
        return 0

    def load_date(self, date: int):
        fields = struct.unpack("<6HI", self.uc.mem_read(date, 16))
        try:
            return datetime.datetime(*fields)
        except ValueError:
            return None

    def store_tick(self, out: int, moment: datetime.datetime) -> None:
        value = (moment - datetime.datetime(1, 1, 1)
                 ) // datetime.timedelta(microseconds=1)
        self.store(out, value, value >> 32)

    def do_sceRtcGetTick(self, date, out, *_):
        moment = self.load_date(date)
        if moment is None:
            return 0x80251080
        self.store_tick(out, moment)
        return 0

    def do_sceRtcGetCurrentTick(self, out, *_):
        self.store_tick(out, EPOCH + datetime.timedelta(
            microseconds=self.now // 1000 + 1_790_000_000_000_000))
        return 0

    def do_sceRtcSetTime_t(self, date, seconds, *_):
        self.store_date(date, seconds * 1_000_000)
        return 0

    def do_sceRtcConvertUtcToLocalTime(self, utc, local, *_):
        self.uc.mem_write(local, bytes(self.uc.mem_read(utc, 8)))
        return 0

    def do_sceRtcSetTick(self, date, tick, *_):
        value = self.word(tick) | self.word(tick + 4) << 32
        beginning = datetime.datetime(1, 1, 1)
        self.store_date(date, (beginning - EPOCH + datetime.timedelta(
            microseconds=value)) // datetime.timedelta(microseconds=1))
        return 0

    def do_sceKernelGetSystemSwVersion(self, out, *_):
        self.uc.mem_write(out + 4, b"3.650.011".ljust(28, b"\0"))
        self.store(out + 32, 0x03650011)
        return 0

    def do_sceNetCtlInetGetInfo(self, *_):
        return 0x80412102

    def do_sceNetInit(self, *_):
        return 0x80410101

    def do_sceSysmoduleIsLoaded(self, *_):
        return 0

    def do_sceIoGetstat(self, *_):
        return 0x80010002           # no such file

    do_sceIoRemove = do_sceIoMkdir = do_sceIoGetstat

    def do_sceKernelGetRandomNumber(self, out, size, *_):
        self.uc.mem_write(out, self.random.randbytes(size))
        return 0

    def do_sceKernelAllocMemBlock(self, _, __, size, *___):
        return self.new(self.allocate(size))

    def do_sceKernelGetMemBlockBase(self, uid, out, *_):
        self.store(out, self.objects[uid])
        return 0

    def do_sceKernelFreeMemBlock(self, *_):
        return 0

    def do_sceKernelGetTLSAddr(self, index, *_):
        return self.current.tls + index * 4

    def do_sceKernelGetThreadTLSAddr(self, uid, index, *_):
        thread = self.objects.get(uid) if uid else self.current
        return thread.tls + index * 4 if thread else 0

    def do_sceKernelGetThreadId(self, *_):
        return self.current.uid

    def do_sceKernelGetThreadCurrentPriority(self, *_):
        return self.current.priority

    def find_thread(self, uid):
        thread = self.objects.get(uid) if uid else self.current
        return thread if isinstance(thread, Thread) else None

    def do_sceKernelChangeThreadPriority(self, uid, priority, *_):
        thread = self.find_thread(uid)
        if thread is None:
            return NO_THREAD
        if not 64 <= priority <= 191:
            return 0x80028023
        previous, thread.priority = thread.priority, priority
        return previous

    def do_sceKernelChangeThreadCpuAffinityMask(self, uid, mask, *_):
        thread = self.find_thread(uid)
        if thread is None:
            return NO_THREAD
        if mask & ~0x70000:
            return BAD_AFFINITY
        previous, thread.affinity = thread.affinity, mask
        return previous or 0x70000

    def do_sceKernelGetThreadCpuAffinityMask(self, uid, *_):
        thread = self.find_thread(uid)
        return NO_THREAD if thread is None else thread.affinity or 0x70000

    def do_sceKernelGetThreadExitStatus(self, uid, out, *_):
        thread = self.find_thread(uid)
        if thread is None:
            return NO_THREAD
        if not thread.ended:
            return 0x80028029
        self.store(out, thread.status)
        return 0

    def do_sceKernelGetThreadInfo(self, uid, out, *_):
        thread = self.objects.get(uid) if uid else self.current
        if not isinstance(thread, Thread):
            return NO_THREAD
        self.store(out + 4, 0x10005)
        self.store(out + 40, 0,
                   16 if thread.ended or not thread.started
                   else 8 if thread.wait else 1, thread.entry,
                   thread.stack, thread.size, thread.priority,
                   thread.priority, thread.affinity or 0x70000,
                   thread.affinity or 0x70000, 0, 0, 0)
        return 0

    def do_sceKernelCreateThread(self, name, entry, priority, size, stack):
        affinity = self.word(stack + 4)
        if affinity & ~0x70000:
            return BAD_AFFINITY
        if len(self.threads) >= THREAD_MAX:
            return TOO_MANY
        # 0x10000100 and its neighbors are relative to the default.
        if priority & 0x10000000:
            priority = 160 + ((priority & 0xFFF) - 0x100)
        thread = self.create_thread(self.text(name), entry, size, priority)
        thread.affinity = affinity
        return thread.uid

    def do_sceKernelStartThread(self, uid, size, argument, *_):
        if self.find_thread(uid) is None:
            return NO_THREAD
        self.start_thread(self.objects[uid], size, argument)
        return 0

    def do_sceKernelExitThread(self, code, *_):
        self.end_thread(self.current, code)
        return 0

    def do_sceKernelExitDeleteThread(self, code, *_):
        self.end_thread(self.current, code)
        self.forget_thread(self.current.uid)
        return 0

    def do_sceKernelDeleteThread(self, uid, *_):
        thread = self.find_thread(uid)
        if thread is None:
            return NO_THREAD
        if thread.started and not thread.ended:
            return 0x80028028
        self.forget_thread(uid)
        return 0

    def do_sceKernelWaitThreadEnd(self, uid, out, timeout, *_):
        thread = self.objects.get(uid)
        if not isinstance(thread, Thread):
            return NO_THREAD

        def check():
            if thread.ended:
                self.store(out, thread.status)
                return 0
            return None
        return self.block(check, timeout)

    do_sceKernelWaitThreadEndCB = do_sceKernelWaitThreadEnd

    def do_sceKernelDelayThread(self, microseconds, *_):
        return self.block(lambda: None, microseconds=microseconds, failure=0)

    # Mutexes: [owner, count, recursive]
    def lock(self, mutex, count, timeout):
        owner = self.current

        def check():
            if mutex[1] == 0:
                mutex[0], mutex[1] = owner, count
                return 0
            if mutex[0] is owner and mutex[2]:
                mutex[1] += count
                return 0
            return None
        if mutex[0] is owner and mutex[1] and not mutex[2]:
            return 0x80028142
        return self.block(check, timeout)

    def unlock(self, mutex, count):
        if mutex[1] == 0 or mutex[0] is not self.current:
            return NOT_OWNED
        mutex[1] -= count
        return 0

    def do_sceKernelCreateMutex(self, _, attr, count, *__):
        return self.new([self.current, count, bool(attr & 2)])

    def do_sceKernelLockMutex(self, uid, count, timeout, *_):
        mutex = self.objects.get(uid)
        return (self.lock(mutex, count, timeout) if isinstance(mutex, list)
                else UNKNOWN_UID)

    def do_sceKernelUnlockMutex(self, uid, count, *_):
        mutex = self.objects.get(uid)
        return (self.unlock(mutex, count) if isinstance(mutex, list)
                else UNKNOWN_UID)

    def do_sceKernelTryLockMutex(self, uid, count, *_):
        mutex = self.objects.get(uid)
        if not isinstance(mutex, list):
            return UNKNOWN_UID
        if mutex[1] and not (mutex[0] is self.current and mutex[2]):
            return TRY_FAILED
        return self.lock(mutex, count, 0)

    def do_sceKernelTryLockLwMutex(self, work, count, *_):
        mutex = self.objects["lw", work]
        if mutex[1] and not (mutex[0] is self.current and mutex[2]):
            return TRY_FAILED
        return self.lock(mutex, count, 0)

    def do_sceKernelDeleteMutex(self, uid, *_):
        self.objects.pop(uid, None)
        return 0

    def do_sceKernelCreateLwMutex(self, work, _, attr, count, *__):
        self.objects["lw", work] = [self.current, count, bool(attr & 2)]
        return 0

    def do_sceKernelLockLwMutex(self, work, count, timeout, *_):
        return self.lock(self.objects["lw", work], count, timeout)

    def do_sceKernelUnlockLwMutex(self, work, count, *_):
        return self.unlock(self.objects["lw", work], count)

    def do_sceKernelDeleteLwMutex(self, work, *_):
        self.objects.pop(("lw", work), None)
        return 0

    # Semaphores and event flags: {"value": n}
    def do_sceKernelCreateSema(self, _, __, value, ___, ____):
        return self.new({"value": value})

    def do_sceKernelSignalSema(self, uid, count, *_):
        self.objects[uid]["value"] += count
        return 0

    def do_sceKernelWaitSema(self, uid, count, timeout, *_):
        semaphore = self.objects.get(uid)
        if not isinstance(semaphore, dict):
            return UNKNOWN_UID

        def check():
            if semaphore["value"] >= count:
                semaphore["value"] -= count
                return 0
            return None
        return self.block(check, timeout)

    def do_sceKernelPollSema(self, uid, count, *_):
        semaphore = self.objects.get(uid)
        if not isinstance(semaphore, dict):
            return UNKNOWN_UID
        if semaphore["value"] < count:
            return 0x80028101
        semaphore["value"] -= count
        return 0

    def do_sceKernelDeleteSema(self, uid, *_):
        self.objects.pop(uid, None)
        return 0

    do_sceKernelDeleteEventFlag = do_sceKernelDeleteSema

    def do_sceKernelCreateEventFlag(self, _, __, value, *___):
        return self.new({"value": value})

    def do_sceKernelSetEventFlag(self, uid, bits, *_):
        self.objects[uid]["value"] |= bits
        return 0

    def do_sceKernelClearEventFlag(self, uid, bits, *_):
        self.objects[uid]["value"] &= bits
        return 0

    def event_check(self, uid, bits, mode, out):
        event = self.objects[uid]

        def check():
            value = event["value"]
            if (value & bits) == bits or (mode & 1 and value & bits):
                self.store(out, value)
                if mode & 2:
                    event["value"] = 0
                if mode & 4:
                    event["value"] &= ~bits
                return 0
            return None
        return check

    def do_sceKernelPollEventFlag(self, uid, bits, mode, out, _):
        result = self.event_check(uid, bits, mode, out)()
        return EVF_COND if result is None else result

    def do_sceKernelWaitEventFlag(self, uid, bits, mode, out, stack):
        return self.block(self.event_check(uid, bits, mode, out),
                          self.word(stack))

    # Scheduler
    def runnable(self, thread) -> bool:
        if not thread.started or thread.ended:
            return False
        if thread.wait is None:
            return True
        before, self.current = self.current, thread
        result = thread.wait()
        self.current = before
        if result is None:
            if thread.deadline is None or self.now < thread.deadline:
                return False
            result = thread.on_timeout
        thread.wait = thread.deadline = None
        thread.result = result
        return True

    def run(self) -> str:
        uc, thread = self.uc, None
        while self.finished is None:
            order = self.threads[:]
            self.random.shuffle(order)
            thread = next((one for one in order if self.runnable(one)), None)
            if thread is None:
                deadlines = [one.deadline for one in self.threads
                             if one.wait and one.deadline is not None]
                if not deadlines:
                    return "HANG: every thread waits forever at " + "; ".join(
                        one.name + " " + self.elf.where(one.resume & ~1)
                        for one in self.threads
                        if one.started and not one.ended)
                self.now = max(self.now, min(deadlines))
                continue
            self.current = thread
            uc.context_restore(thread.context)
            if getattr(thread, "result", None) is not None:
                uc.reg_write(A.UC_ARM_REG_R0, thread.result & MASK)
                thread.result = None
            quantum = self.random.randrange(200, 6000)
            self.reschedule = False
            start = thread.resume
            while (quantum > 0 and not self.reschedule
                   and self.finished is None):
                self.left_stub = False
                try:
                    uc.emu_start(start, MAGIC_RETURN + 0x800, count=quantum)
                except U.UcError as error:
                    pc = uc.reg_read(A.UC_ARM_REG_PC)
                    lr = uc.reg_read(A.UC_ARM_REG_LR)
                    if (error.errno == U.UC_ERR_INSN_INVALID and
                            bytes(uc.mem_read(pc - 2, 2)) == b"\x10\xbf"):
                        # Unicorn stops at YIELD: a good moment to switch.
                        self.spend(500)
                        start = pc | 1
                        break
                    if self.elf.where(pc).startswith("_kill_r"):
                        return f"abort() in {thread.name}: {self.callers()}"
                    return (f"CRASH: {error} at 0x{pc:08x} "
                            f"{self.elf.where(pc)} from "
                            f"{self.elf.where(lr & ~1)} in {thread.name}")
                if self.left_stub:
                    # Time moves on, but keep the slice: count is unknown.
                    start = self.jump
                    quantum -= 200
                    self.spend(200)
                else:
                    self.spend(quantum)
                    quantum = 0
                    cpsr = uc.reg_read(A.UC_ARM_REG_CPSR)
                    start = uc.reg_read(A.UC_ARM_REG_PC) & ~1
                    start |= cpsr >> 5 & 1
            if self.executed > LIMIT:
                return ("STILL RUNNING at " + "; ".join(
                    one.name + " " + self.elf.where(one.resume & ~1)
                    for one in self.threads if one.started and not one.ended))
            thread.resume = start
            if not thread.ended:
                thread.context = uc.context_save()
        return self.finished

    def callers(self) -> str:
        """Return addresses found on the stack, nearest first."""
        sp, names = self.uc.reg_read(A.UC_ARM_REG_SP), []
        for address in range(sp, sp + 0x400, 4):
            try:
                value = self.word(address)
            except U.UcError:
                break
            if not value & 1 or not 0x81000000 < value < 0x81200000:
                continue
            before = struct.unpack("<H", self.uc.mem_read(value - 5, 2))[0]
            name = self.elf.where(value & ~1).split("+")[0]
            if before & 0xF800 == 0xF000 and name not in names[-1:]:
                names.append(name)
        return " < ".join(names[:9])

    def spend(self, instructions: int) -> None:
        self.executed += instructions
        self.now += instructions * 1000 // INSTRUCTIONS_PER_US


def run(program: Path, seed: int = 1) -> tuple[str, str]:
    """How the program ended, and what it wrote."""
    machine = Machine(Elf(program), seed)
    try:
        end = machine.run()
    except Exception as error:              # a gap in this kernel model
        end = f"MODEL ERROR {error!r}"
    return end, "".join(machine.output)


if __name__ == "__main__":
    sys.setrecursionlimit(10000)
    ending, written = run(Path(sys.argv[1]),
                          int(sys.argv[2]) if len(sys.argv) > 2 else 1)
    sys.stdout.write(written)
    print(f"\n== {ending}")
