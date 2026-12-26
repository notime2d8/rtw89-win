/*
 * rtw88win host tests: the part of the WDK kernel headers that driver/sdio.c and driver/rtw89win.h use, for a
 * native Linux build. Types keep their Windows widths where it matters to sdio.c (ULONG, USHORT, UCHAR); the SD
 * bus definitions themselves come from the real WDK headers (ntddsd.h, sddef.h, included by wdf.h's caller).
 * The functions are in fake_wdk.c.
 * SPDX-License-Identifier: BSD-3-Clause
 */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <wchar.h>

#define EXTERN_C_START
#define EXTERN_C_END
#define C_ASSERT(e)                     _Static_assert(e, #e)
#define FIELD_OFFSET(t, f)              offsetof(t, f)
#define UNREFERENCED_PARAMETER(p)       ((void)(p))
#define FALSE 0
#define TRUE 1
#define VOID void
#define NTAPI
#define DECLSPEC_SELECTANY
#define FORCEINLINE static inline

/* SAL */
#define _In_
#define _In_opt_
#define _In_z_
#define _Out_
#define _Out_opt_
#define _Inout_
#define _Inout_opt_
#define _Printf_format_string_
#define _Use_decl_annotations_
#define _Check_return_
#define _IRQL_requires_same_
#define _IRQL_requires_max_(x)
#define _Function_class_(x)
#define _Out_writes_bytes_to_(a, b)
#define _Out_writes_(a)
#define _In_reads_(a)
#define _In_reads_bytes_(a)
#define _Out_writes_bytes_(a)

typedef uint8_t UCHAR, *PUCHAR, BOOLEAN, *PBOOLEAN;
typedef int8_t CHAR, *PCHAR;
typedef uint16_t USHORT, *PUSHORT;
typedef int16_t SHORT;
typedef uint32_t ULONG, *PULONG;
typedef int32_t LONG, *PLONG, NTSTATUS;
typedef uint64_t ULONG64, ULONGLONG, ULONG_PTR, SIZE_T, *PSIZE_T;
typedef int64_t LONG64, LONGLONG;
typedef void *PVOID, *HANDLE;
typedef const char *PCSTR;
typedef wchar_t WCHAR, *PWCHAR, *PWSTR;
typedef const wchar_t *PCWSTR;
typedef UCHAR KIRQL;
typedef uint64_t KSPIN_LOCK;
typedef union { struct { ULONG LowPart; LONG HighPart; }; LONGLONG QuadPart; } LARGE_INTEGER, PHYSICAL_ADDRESS;
typedef struct { uint32_t Data1; uint16_t Data2, Data3; uint8_t Data4[8]; } GUID;
/* as in guiddef.h: a declaration, or the definition after initguid.h */
#define DEFINE_GUID(name, l, w1, w2, b1, b2, b3, b4, b5, b6, b7, b8) extern const GUID name
#define ANYSIZE_ARRAY 1

#define PASSIVE_LEVEL 0
#define APC_LEVEL 1
#define DISPATCH_LEVEL 2
#define KernelMode 0
#define NT_SUCCESS(s)                   ((NTSTATUS)(s) >= 0)
#define STATUS_SUCCESS                  ((NTSTATUS)0x00000000)
#define STATUS_UNSUCCESSFUL             ((NTSTATUS)0xC0000001)
#define STATUS_INVALID_PARAMETER        ((NTSTATUS)0xC000000D)
#define STATUS_INSUFFICIENT_RESOURCES   ((NTSTATUS)0xC000009A)
#define STATUS_DEVICE_BUSY              ((NTSTATUS)0x80000011)
#define STATUS_DEVICE_NOT_READY         ((NTSTATUS)0xC00000A3)
#define STATUS_IO_DEVICE_ERROR          ((NTSTATUS)0xC0000185)
#define STATUS_IO_TIMEOUT               ((NTSTATUS)0xC00000B5)
#define STATUS_DEVICE_PROTOCOL_ERROR    ((NTSTATUS)0xC0000186)
#define STATUS_NOT_SUPPORTED            ((NTSTATUS)0xC00000BB)
#define POOL_FLAG_NON_PAGED             0x40ull

#define RtlZeroMemory(d, n)             memset((d), 0, (n))
#define RtlCopyMemory(d, s, n)          memcpy((d), (s), (n))
#define InterlockedIncrement(p)         __atomic_add_fetch((p), 1, __ATOMIC_SEQ_CST)
#define InterlockedDecrement(p)         __atomic_sub_fetch((p), 1, __ATOMIC_SEQ_CST)
#define InterlockedIncrement64(p)       __atomic_add_fetch((p), 1, __ATOMIC_SEQ_CST)
#define InterlockedExchange(p, v)       __atomic_exchange_n((p), (v), __ATOMIC_SEQ_CST)

typedef struct _DEVICE_OBJECT { int fake; } DEVICE_OBJECT, *PDEVICE_OBJECT;
typedef struct _DRIVER_OBJECT { int fake; } DRIVER_OBJECT, *PDRIVER_OBJECT;
typedef struct _IRP { int fake; } IRP, *PIRP;
typedef NTSTATUS (*PIO_COMPLETION_ROUTINE)(PDEVICE_OBJECT, PIRP, PVOID);
typedef void (*PINTERFACE_REFERENCE)(PVOID);
typedef void (*PINTERFACE_DEREFERENCE)(PVOID);
typedef struct _INTERFACE { USHORT Size, Version; PVOID Context; PINTERFACE_REFERENCE InterfaceReference;
	PINTERFACE_DEREFERENCE InterfaceDereference; } INTERFACE, *PINTERFACE;
typedef struct _BUS_INTERFACE_STANDARD { INTERFACE i; PVOID f[4]; } BUS_INTERFACE_STANDARD;
typedef struct _CM_PARTIAL_RESOURCE_DESCRIPTOR { UCHAR Type, ShareDisposition; USHORT Flags; uint64_t u[2]; }
	CM_PARTIAL_RESOURCE_DESCRIPTOR;
typedef struct _KINTERRUPT *PKINTERRUPT;
typedef struct _KDPC { uint64_t f[8]; } KDPC;
typedef struct _DMA_ADAPTER *PDMA_ADAPTER;
typedef struct _FAST_MUTEX { uint64_t f[8]; } FAST_MUTEX, *PFAST_MUTEX;   /* a pthread mutex lives in it */
typedef struct _MDL { void *va; ULONG len; int built; } MDL, *PMDL;
typedef enum { DevicePropertyHardwareID = 1 } DEVICE_REGISTRY_PROPERTY;

KIRQL KeGetCurrentIrql (void);
void ExInitializeFastMutex (PFAST_MUTEX m);
void ExAcquireFastMutex (PFAST_MUTEX m);
void ExReleaseFastMutex (PFAST_MUTEX m);
PVOID ExAllocatePool2 (uint64_t flags, SIZE_T n, ULONG tag);
void ExFreePoolWithTag (PVOID p, ULONG tag);
PMDL IoAllocateMdl (PVOID va, ULONG len, BOOLEAN secondary, BOOLEAN charge, PIRP irp);
void MmBuildMdlForNonPagedPool (PMDL m);
void IoFreeMdl (PMDL m);
NTSTATUS KeDelayExecutionThread (int mode, BOOLEAN alertable, LARGE_INTEGER *interval);
NTSTATUS IoGetDeviceProperty (PDEVICE_OBJECT d, DEVICE_REGISTRY_PROPERTY p, ULONG len, PVOID buf, PULONG ret);
