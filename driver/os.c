// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Meari
/*
 * The Windows primitives under the Linux-side code: the rtwk_* functions of compat\include\rtw\os.h.
 * One device at a time (mDev, set by RtwOsAttach).
 *
 * Locks: rtwk_spin_lock raises to DISPATCH_LEVEL, rtwk_spin_lock_irq to the device interrupt IRQL (so it also
 * excludes our ISR); both work when the caller is already at or above that level.
 *
 * DMA: the PCIe controllers of the RK3588 are not cache coherent (ACPI _CCA 0), so all DMA memory is uncached, as
 * on Linux: common buffers with the adapter's default caching, which the HAL makes non-cached here. Observed on
 * the RK3588: that mapping takes unaligned accesses (normal non-cacheable memory, not Device memory); a
 * write-combined common buffer is refused. rtwk_dma_alloc gives one common buffer per call; the DMA heap hands out
 * small blocks (skb data) of three sizes from 1 MB common buffers. Everything is below 4 GB, because rtw89 uses
 * 32-bit DMA addresses unless the upstream bridge is an Intel or ASMedia one.
 */
#include "rtw89win.h"
#include "../compat/include/rtw/os.h"
#include "../compat/include/rtw/glue.h"

// Linux errno values (returned to the Linux side as negatives)
#define ENOENT  2
#define EIO     5
#define ENOMEM  12

C_ASSERT (sizeof (KMUTEX) <= RTWK_MUTEX_SIZE);
C_ASSERT (sizeof (KEVENT) <= RTWK_EVENT_SIZE);
C_ASSERT (sizeof (KSPIN_LOCK) == sizeof (uint64_t));

static PDRIVER_OBJECT  mDriver;
static PRTW_DEVICE     mDev;
static KIRQL           mIntIrql = DISPATCH_LEVEL;   // device IRQL while the interrupt is connected

VOID
RtwOsInit (
  _In_ PDRIVER_OBJECT  DriverObject
  )
{
  mDriver = DriverObject;
}

/* ---- memory: 64-byte aligned, with the size in front (krealloc needs it) ---- */
#define ALLOC_ALIGN  64

typedef struct {
  PVOID   Base;
  SIZE_T  Size;
} ALLOC_HDR;

void *
rtwk_alloc (
  size_t  size,
  int     zero
  )
{
  PUCHAR     Base;
  ALLOC_HDR  *Hdr;

  if (size > MAXSIZE_T - ALLOC_ALIGN - sizeof (ALLOC_HDR)) {
    return NULL;
  }

  Base = ExAllocatePool2 (
           zero ? POOL_FLAG_NON_PAGED : (POOL_FLAG_NON_PAGED | POOL_FLAG_UNINITIALIZED),
           size + ALLOC_ALIGN + sizeof (ALLOC_HDR),
           RTW_POOL_TAG
           );
  if (Base == NULL) {
    return NULL;
  }

  Hdr       = (ALLOC_HDR *)ALIGN_UP_POINTER_BY (Base + sizeof (ALLOC_HDR), ALLOC_ALIGN) - 1;
  Hdr->Base = Base;
  Hdr->Size = size;
  return Hdr + 1;
}

void
rtwk_free (
  void  *p
  )
{
  if (p != NULL) {
    ExFreePoolWithTag (((ALLOC_HDR *)p - 1)->Base, RTW_POOL_TAG);
  }
}

size_t
rtwk_alloc_size (
  void  *p
  )
{
  return (p != NULL) ? ((ALLOC_HDR *)p - 1)->Size : 0;
}

/* ---- spin locks ---- */
static uint8_t
LockAt (
  uint64_t  *lock,
  KIRQL     Level
  )
{
  KIRQL  Old;

  Old = KeGetCurrentIrql ();
  if (Old < Level) {
    KeRaiseIrql (Level, &Old);
  }

  KeAcquireSpinLockAtDpcLevel ((PKSPIN_LOCK)lock);
  return Old;
}

uint8_t
rtwk_spin_lock (
  uint64_t  *lock
  )
{
  return LockAt (lock, DISPATCH_LEVEL);
}

uint8_t
rtwk_spin_lock_irq (
  uint64_t  *lock
  )
{
  return LockAt (lock, mIntIrql);
}

void
rtwk_spin_unlock (
  uint64_t  *lock,
  uint8_t   old_irql
  )
{
  KeReleaseSpinLockFromDpcLevel ((PKSPIN_LOCK)lock);
  if (old_irql < KeGetCurrentIrql ()) {
    KeLowerIrql (old_irql);
  }
}

/* ---- mutex ---- */
void
rtwk_mutex_init (
  void  *m
  )
{
  KeInitializeMutex ((PKMUTEX)m, 0);
}

void
rtwk_mutex_lock (
  void  *m
  )
{
  KeWaitForSingleObject (m, Executive, KernelMode, FALSE, NULL);
}

int
rtwk_mutex_trylock (
  void  *m
  )
{
  LARGE_INTEGER  Zero;

  Zero.QuadPart = 0;
  return KeWaitForSingleObject (m, Executive, KernelMode, FALSE, &Zero) == STATUS_SUCCESS;
}

void
rtwk_mutex_unlock (
  void  *m
  )
{
  KeReleaseMutex ((PKMUTEX)m, FALSE);
}

int
rtwk_mutex_is_locked (
  void  *m
  )
{
  return KeReadStateMutex ((PKMUTEX)m) != 1;
}

/* ---- events ---- */
void
rtwk_event_init (
  void  *e,
  int   notification
  )
{
  KeInitializeEvent ((PKEVENT)e, notification ? NotificationEvent : SynchronizationEvent, FALSE);
}

void
rtwk_event_set (
  void  *e
  )
{
  KeSetEvent ((PKEVENT)e, IO_NO_INCREMENT, FALSE);
}

void
rtwk_event_clear (
  void  *e
  )
{
  KeClearEvent ((PKEVENT)e);
}

int
rtwk_event_state (
  void  *e
  )
{
  return KeReadStateEvent ((PKEVENT)e) != 0;
}

int
rtwk_event_wait (
  void     *e,
  int64_t  timeout_us
  )
{
  LARGE_INTEGER  Timeout;

  if (KeGetCurrentIrql () > PASSIVE_LEVEL) {
    timeout_us = 0;               // cannot block here: just test the state
  }

  if (timeout_us < 0) {
    return KeWaitForSingleObject (e, Executive, KernelMode, FALSE, NULL) == STATUS_SUCCESS;
  }

  Timeout.QuadPart = -timeout_us * 10;
  return KeWaitForSingleObject (e, Executive, KernelMode, FALSE, &Timeout) == STATUS_SUCCESS;
}

/* ---- threads ---- */
typedef struct {
  void      (*Fn)(void *ctx);
  void      *Ctx;
  PKTHREAD  Thread;
} OS_THREAD;

static KSTART_ROUTINE  ThreadStart;

static VOID
ThreadStart (
  _In_ PVOID  Context
  )
{
  OS_THREAD  *T;

  T = Context;
  T->Fn (T->Ctx);
  PsTerminateSystemThread (STATUS_SUCCESS);
}

void *
rtwk_thread_start (
  void  (*fn)(void *ctx),
  void  *ctx
  )
{
  OBJECT_ATTRIBUTES  Oa;
  OS_THREAD          *T;
  HANDLE             Handle;
  NTSTATUS           Status;

  T = ExAllocatePool2 (POOL_FLAG_NON_PAGED, sizeof (*T), RTW_POOL_TAG);
  if (T == NULL) {
    return NULL;
  }

  T->Fn  = fn;
  T->Ctx = ctx;
  InitializeObjectAttributes (&Oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
  Status = PsCreateSystemThread (&Handle, THREAD_ALL_ACCESS, &Oa, NULL, NULL, ThreadStart, T);
  if (!NT_SUCCESS (Status)) {
    RtwLog ("PsCreateSystemThread failed 0x%08x", Status);
    ExFreePoolWithTag (T, RTW_POOL_TAG);
    return NULL;
  }

  // the thread is running and T stays valid until rtwk_thread_join, so this cannot fail for a live handle
  Status = ObReferenceObjectByHandle (Handle, SYNCHRONIZE, *PsThreadType, KernelMode, (PVOID *)&T->Thread, NULL);
  ZwClose (Handle);
  NT_ASSERT (NT_SUCCESS (Status));
  return T;
}

void
rtwk_thread_set_priority (
  void  *thread,
  int   priority
  )
{
  KeSetPriorityThread (((OS_THREAD *)thread)->Thread, (KPRIORITY)priority);
}

void
rtwk_thread_join (
  void  *thread
  )
{
  OS_THREAD  *T;

  T = thread;
  KeWaitForSingleObject (T->Thread, Executive, KernelMode, FALSE, NULL);
  ObDereferenceObject (T->Thread);
  ExFreePoolWithTag (T, RTW_POOL_TAG);
}

void *
rtwk_current_thread (
  void
  )
{
  return PsGetCurrentThread ();
}

int
rtwk_current_irql (
  void
  )
{
  return KeGetCurrentIrql ();
}

/* ---- timers ---- */
typedef struct {
  KTIMER  Timer;
  KDPC    Dpc;
  void    (*Fn)(void *ctx);
  void    *Ctx;
} OS_TIMER;

C_ASSERT (sizeof (OS_TIMER) <= RTWK_TIMER_SIZE);

static KDEFERRED_ROUTINE  TimerDpc;

static VOID
TimerDpc (
  _In_ PKDPC      Dpc,
  _In_opt_ PVOID  Context,
  _In_opt_ PVOID  Arg1,
  _In_opt_ PVOID  Arg2
  )
{
  OS_TIMER  *T;

  UNREFERENCED_PARAMETER (Dpc);
  UNREFERENCED_PARAMETER (Arg1);
  UNREFERENCED_PARAMETER (Arg2);

  T = Context;
  T->Fn (T->Ctx);
}

void
rtwk_timer_init (
  void  *t,
  void  (*fn)(void *ctx),
  void  *ctx
  )
{
  OS_TIMER  *T;

  T      = t;
  T->Fn  = fn;
  T->Ctx = ctx;
  KeInitializeTimer (&T->Timer);
  KeInitializeDpc (&T->Dpc, TimerDpc, T);
}

void
rtwk_timer_arm (
  void      *t,
  uint64_t  due_us
  )
{
  OS_TIMER       *T;
  LARGE_INTEGER  Due;

  T            = t;
  Due.QuadPart = (due_us != 0) ? -(LONGLONG)due_us * 10 : -1;
  KeSetTimer (&T->Timer, Due, &T->Dpc);
}

int
rtwk_timer_cancel (
  void  *t
  )
{
  return KeCancelTimer (&((OS_TIMER *)t)->Timer);
}

void
rtwk_timer_sync (
  void
  )
{
  if (KeGetCurrentIrql () == PASSIVE_LEVEL) {
    KeFlushQueuedDpcs ();
  }
}

/* ---- time and delays ---- */
uint64_t
rtwk_time_ns (
  void
  )
{
  ULONG64  Qpc;

  return KeQueryInterruptTimePrecise (&Qpc) * 100;
}

void
rtwk_udelay (
  uint32_t  us
  )
{
  while (us > 50) {
    KeStallExecutionProcessor (50);
    us -= 50;
  }

  KeStallExecutionProcessor (us);
}

void
rtwk_usleep (
  uint64_t  us
  )
{
  PEX_TIMER      Timer;
  LARGE_INTEGER  Due;

  // short waits, and any wait above PASSIVE_LEVEL, spin like udelay (the default timer tick is 15.6 ms)
  if ((us < 200) || (KeGetCurrentIrql () > PASSIVE_LEVEL)) {
    while (us > 0) {
      ULONG  n = (us > 50000) ? 50000 : (ULONG)us;

      rtwk_udelay (n);
      us -= n;
    }

    return;
  }

  Due.QuadPart = -(LONGLONG)us * 10;
  Timer        = ExAllocateTimer (NULL, NULL, EX_TIMER_HIGH_RESOLUTION);
  if (Timer == NULL) {
    KeDelayExecutionThread (KernelMode, FALSE, &Due);
    return;
  }

  ExSetTimer (Timer, Due.QuadPart, 0, NULL);
  KeWaitForSingleObject (Timer, Executive, KernelMode, FALSE, NULL);
  ExDeleteTimer (Timer, TRUE, FALSE, NULL);
}

uint32_t
rtwk_random (
  void
  )
{
  static volatile LONG64  State;
  ULONG64                 Old;
  ULONG64                 New;

  // xorshift64*, seeded from the performance counter
  do {
    Old = (ULONG64)State;
    New = (Old != 0) ? Old : ((ULONG64)KeQueryPerformanceCounter (NULL).QuadPart | 1);
    New ^= New >> 12;
    New ^= New << 25;
    New ^= New >> 27;
  } while ((ULONG64)InterlockedCompareExchange64 (&State, (LONG64)New, (LONG64)Old) != Old);

  return (uint32_t)((New * 0x2545F4914F6CDD1DULL) >> 32);
}

/* ---- log and BUG() ---- */
void
rtwk_log (
  int         level,
  const char  *msg
  )
{
  static const PCSTR  Prefix[] = { "error: ", "warning: ", "", "" };

  RtwLog ("%s%s", Prefix[(level >= 0 && level < 4) ? level : 3], msg);
}

void
rtwk_bugcheck (
  int  line
  )
{
  // MANUALLY_INITIATED_CRASH1; parameter 1 tags it as ours, parameter 2 is the line of the BUG() in rtw89
  KeBugCheckEx (0xDEADDEAD, 'rtw8', (ULONG_PTR)line, 0, 0);
}

/* PCI configuration space: none over SDIO (rtw88win sdio.c) */

/* ---- firmware: <driver directory>\<last path component of name> ---- */
int
rtwk_firmware_load (
  const char  *name,
  void        **data,
  size_t      *size
  )
{
  const char                 *Base;
  ANSI_STRING                Ansi;
  UNICODE_STRING             Path;
  OBJECT_ATTRIBUTES          Oa;
  IO_STATUS_BLOCK            Iosb;
  FILE_STANDARD_INFORMATION  Info;
  HANDLE                     Dir;
  HANDLE                     File;
  PVOID                      Buf;
  NTSTATUS                   Status;
  int                        Ret;

  *data = NULL;
  *size = 0;
  Base  = name;
  for (const char *p = name; *p != '\0'; p++) {
    if ((*p == '/') || (*p == '\\')) {
      Base = p + 1;
    }
  }

  Status = IoGetDriverDirectory (mDriver, DriverDirectoryImage, 0, &Dir);
  if (!NT_SUCCESS (Status)) {
    RtwLog ("firmware %s: IoGetDriverDirectory failed 0x%08x", name, Status);
    return -ENOENT;
  }

  RtlInitAnsiString (&Ansi, Base);
  Status = RtlAnsiStringToUnicodeString (&Path, &Ansi, TRUE);
  if (!NT_SUCCESS (Status)) {
    ZwClose (Dir);
    return -ENOMEM;
  }

  InitializeObjectAttributes (&Oa, &Path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, Dir, NULL);
  Status = ZwCreateFile (
             &File,
             GENERIC_READ | SYNCHRONIZE,
             &Oa,
             &Iosb,
             NULL,
             FILE_ATTRIBUTE_NORMAL,
             FILE_SHARE_READ,
             FILE_OPEN,
             FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE,
             NULL,
             0
             );
  RtlFreeUnicodeString (&Path);
  ZwClose (Dir);
  if (!NT_SUCCESS (Status)) {
    // rtw89 tries several firmware names; a missing one is not an error by itself
    RtwLog ("firmware %s: not found (0x%08x)", Base, Status);
    return -ENOENT;
  }

  Ret    = -EIO;
  Status = ZwQueryInformationFile (File, &Iosb, &Info, sizeof (Info), FileStandardInformation);
  if (NT_SUCCESS (Status) && (Info.EndOfFile.QuadPart > 0) && (Info.EndOfFile.QuadPart < 0x1000000)) {
    Buf = rtwk_alloc ((size_t)Info.EndOfFile.QuadPart, 0);
    if (Buf == NULL) {
      Ret = -ENOMEM;
    } else {
      Status = ZwReadFile (File, NULL, NULL, NULL, &Iosb, Buf, Info.EndOfFile.LowPart, NULL, NULL);
      if (NT_SUCCESS (Status) && (Iosb.Information == Info.EndOfFile.LowPart)) {
        *data = Buf;
        *size = Info.EndOfFile.LowPart;
        Ret   = 0;
      } else {
        rtwk_free (Buf);
      }
    }
  }

  ZwClose (File);
  if (Ret != 0) {
    RtwLog ("firmware %s: read failed (0x%08x, %d)", Base, Status, Ret);
  }

  return Ret;
}

/* DMA, the interrupt and attach/detach: rtw88win sdio.c */
