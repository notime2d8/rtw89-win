/* rtw88win host tests: the WDF names driver/rtw89win.h and driver/sdio.c use (fake_wdk.c). */
#pragma once
#include "ntddk.h"
typedef struct _WDFDEVICE_FAKE *WDFDEVICE;
typedef struct _WDFWAITLOCK_FAKE *WDFWAITLOCK;
typedef struct _WDFWAITLOCK_FAKE *WDFTIMER;
typedef struct _WDFCMRESLIST_FAKE *WDFCMRESLIST;
typedef struct _WDFDEVICE_INIT_FAKE *PWDFDEVICE_INIT;
typedef struct _WDFQUEUE_FAKE *WDFQUEUE;
typedef struct _WDFREQUEST_FAKE *WDFREQUEST;
typedef void EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL (WDFQUEUE, WDFREQUEST, SIZE_T, SIZE_T, ULONG);
typedef struct { int fake; } WDF_TRIAGE_INFO;
#define WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(type, fn) type *fn (WDFDEVICE d);
PDEVICE_OBJECT WdfDeviceWdmGetPhysicalDevice (WDFDEVICE d);
PDEVICE_OBJECT WdfDeviceWdmGetAttachedDevice (WDFDEVICE d);
