// SPDX-License-Identifier: BSD-3-Clause
/*
 * rtw88win driver layer: the SDIO function on the Windows SD bus, in place of rtw89win's PCI BAR, INTx and DMA
 * (hw.c and the DMA/interrupt half of os.c there).
 *
 *  - RtwHwMap/RtwHwUnmap: open the SDBUS interface of the function KMDF bound (SD\VID_024C&PID_C821, enumerated by
 *    sdport over the dwmshcsdio host driver), with a card interrupt callback at PASSIVE_LEVEL; read the bus
 *    properties; set the function block length to 512 (rtw88's sdio_set_block_size).
 *  - rtwk_sdio_*: CMD52/CMD53 for compat\sdio.c (the Linux sdio_func API rtw88 uses). PASSIVE_LEVEL only, like
 *    Linux's sdio_claim_host() context. Transfers up to 512 bytes go through a non-paged bounce buffer (callers
 *    pass stack variables for 2- and 4-byte registers); block transfers use the caller's buffer (skb data and the
 *    other Linux-side buffers are non-paged pool).
 *  - The card interrupt: sdbus calls RtwSdioInterrupt at PASSIVE_LEVEL; it runs rtw88's handler through
 *    rtw_linux_sdio_irq() and then acknowledges, which re-enables the interrupt in sdport/dwmshcsdio.
 *  - DMA: rtw88's SDIO path does no DMA mapping; the rtwk_dma_* primitives give plain non-paged memory (the heap
 *    reports none, so skb data comes from rtwk_alloc) and rtwk_pci_cfg_* read nothing.
 *  - Diagnostics (IOCTL_RTW_READ32) and the chip log read WLAN MAC registers with CMD52 (rtw88's direct path:
 *    17-bit address 0x10000 | register).
 */
#include "rtw89win.h"
#include <initguid.h>

/* the SD bus interface GUID, instantiated here for sdbus.lib (ntddsd.h came in through rtw89win.h without
   initguid.h) */
DEFINE_GUID (GUID_SDBUS_INTERFACE_STANDARD, 0x6bb24d81L, 0xe924, 0x4825, 0xaf, 0x49, 0x3a, 0xcd, 0x33, 0xc1, 0xd8, 0x20);
#include "../compat/include/rtw/os.h"
#include "../compat/include/rtw/glue.h"

#define EINVAL  22
#define EIO     5
#define ENOMEM  12
#define ENODEV  19

#define SDIO_BOUNCE      512
#define SDIO_MAC_WINDOW  0x10000u       /* rtw88 WLAN_IOREG: REG_SDIO_CMD_ADDR_MAC_REG (8) << 13 */

static PRTW_DEVICE        mSdDev;
static volatile LONG      mIrqBusy;     /* callbacks running (rtwk_irq_synchronize) */
static volatile LONG      mIrqEnabled;
static volatile LONG64    mIrqCount;
static volatile LONG64    mCmdErrors;

/* ---- requests ---- */
static NTSTATUS
SdProperty (
  _In_ PRTW_DEVICE     Dev,
  _In_ BOOLEAN         Set,
  _In_ SDBUS_PROPERTY  Prop,
  _Inout_ PVOID        Buf,
  _In_ ULONG           Len
  )
{
  SDBUS_REQUEST_PACKET  P;

  RtlZeroMemory (&P, sizeof (P));
  P.RequestFunction                   = Set ? SDRF_SET_PROPERTY : SDRF_GET_PROPERTY;
  P.Parameters.GetSetProperty.Property = Prop;
  P.Parameters.GetSetProperty.Buffer   = Buf;
  P.Parameters.GetSetProperty.Length   = Len;
  return SdBusSubmitRequest (Dev->Sd.Context, &P);
}

static int
SdFail (
  _In_ NTSTATUS  Status,
  _In_ PCSTR     What,
  _In_ ULONG     Addr
  )
{
  if (InterlockedIncrement64 (&mCmdErrors) <= 16) {
    RtwLog ("sdio: %s at 0x%05x failed 0x%08x", What, Addr, Status);
  }

  return -EIO;
}

int
rtwk_sdio_rw_direct (
  void      *os_func,
  uint32_t  fn,
  int       write,
  uint32_t  addr,
  uint8_t   val,
  uint8_t   *out
  )
{
  PRTW_DEVICE           Dev = os_func;
  SDBUS_REQUEST_PACKET  P;
  SD_RW_DIRECT_ARGUMENT A;
  NTSTATUS              Status;

  if ((Dev == NULL) || !Dev->SdOpen || (KeGetCurrentIrql () != PASSIVE_LEVEL)) {
    return -EIO;
  }

  RtlZeroMemory (&P, sizeof (P));
  A.u.AsULONG               = 0;
  A.u.bits.Data             = val;
  A.u.bits.Address          = addr & 0x1FFFF;
  A.u.bits.Function         = fn & 7;
  A.u.bits.WriteToDevice    = write ? 1 : 0;
  P.RequestFunction                                    = SDRF_DEVICE_COMMAND;
  P.Parameters.DeviceCommand.CmdDesc.Cmd               = SDCMD_IO_RW_DIRECT;
  P.Parameters.DeviceCommand.CmdDesc.CmdClass          = SDCC_STANDARD;
  P.Parameters.DeviceCommand.CmdDesc.TransferDirection = write ? SDTD_WRITE : SDTD_READ;
  P.Parameters.DeviceCommand.CmdDesc.TransferType      = SDTT_CMD_ONLY;
  P.Parameters.DeviceCommand.CmdDesc.ResponseType      = SDRT_5;
  P.Parameters.DeviceCommand.Argument                  = A.u.AsULONG;
  Status = SdBusSubmitRequest (Dev->Sd.Context, &P);
  if (!NT_SUCCESS (Status)) {
    return SdFail (Status, "CMD52", addr);
  }

  // R5 flags (bits 15:8): ERROR, FUNCTION_NUMBER, OUT_OF_RANGE, as Linux mmc_io_rw_direct_host
  if (P.ResponseData.AsUCHAR[1] & 0x0B) {
    return SdFail (STATUS_DEVICE_PROTOCOL_ERROR, "CMD52 (R5 flags)", addr);
  }

  if (out != NULL) {
    *out = P.ResponseData.AsUCHAR[0];
  }

  return 0;
}

int
rtwk_sdio_rw_extended (
  void      *os_func,
  uint32_t  fn,
  int       write,
  uint32_t  addr,
  int       incr,
  int       block,
  void      *buf,
  uint32_t  len
  )
{
  PRTW_DEVICE             Dev = os_func;
  SDBUS_REQUEST_PACKET    P;
  SD_RW_EXTENDED_ARGUMENT A;
  NTSTATUS                Status;
  PVOID                   Data = buf;
  BOOLEAN                 Bounced = FALSE;
  PMDL                    Mdl;
  ULONG                   Count;

  if ((Dev == NULL) || !Dev->SdOpen || (KeGetCurrentIrql () != PASSIVE_LEVEL) || (len == 0)) {
    return -EIO;
  }

  if (block) {
    if ((Dev->SdFnBlock == 0) || (len % Dev->SdFnBlock) != 0 || (len / Dev->SdFnBlock) > 511) {
      return -EINVAL;
    }

    Count = len / Dev->SdFnBlock;
  } else {
    if (len > SDIO_BOUNCE) {
      return -EINVAL;
    }

    Count = len & 0x1FF;              // 512 -> 0
  }

  if (len <= SDIO_BOUNCE) {
    ExAcquireFastMutex (&Dev->SdBounceLock);
    Data    = Dev->SdBounce;
    Bounced = TRUE;
    if (write) {
      RtlCopyMemory (Data, buf, len);
    }
  }

  Mdl = IoAllocateMdl (Data, len, FALSE, FALSE, NULL);
  if (Mdl == NULL) {
    if (Bounced) {
      ExReleaseFastMutex (&Dev->SdBounceLock);
    }

    return -ENOMEM;
  }

  MmBuildMdlForNonPagedPool (Mdl);

  RtlZeroMemory (&P, sizeof (P));
  A.u.AsULONG            = 0;
  A.u.bits.Count         = Count;
  A.u.bits.Address       = addr & 0x1FFFF;
  A.u.bits.OpCode        = incr ? 1 : 0;
  A.u.bits.BlockMode     = block ? 1 : 0;
  A.u.bits.Function      = fn & 7;
  A.u.bits.WriteToDevice = write ? 1 : 0;
  P.RequestFunction                                    = SDRF_DEVICE_COMMAND;
  P.Parameters.DeviceCommand.CmdDesc.Cmd               = SDCMD_IO_RW_EXTENDED;
  P.Parameters.DeviceCommand.CmdDesc.CmdClass          = SDCC_STANDARD;
  P.Parameters.DeviceCommand.CmdDesc.TransferDirection = write ? SDTD_WRITE : SDTD_READ;
  P.Parameters.DeviceCommand.CmdDesc.TransferType      = block ? SDTT_MULTI_BLOCK_NO_CMD12 : SDTT_SINGLE_BLOCK;
  P.Parameters.DeviceCommand.CmdDesc.ResponseType      = SDRT_5;
  P.Parameters.DeviceCommand.Argument                  = A.u.AsULONG;
  P.Parameters.DeviceCommand.Mdl                       = Mdl;
  P.Parameters.DeviceCommand.Length                    = len;
  Status = SdBusSubmitRequest (Dev->Sd.Context, &P);
  IoFreeMdl (Mdl);
  // R5 flags, as for CMD52: the chip refused or failed the transfer
  if (NT_SUCCESS (Status) && (P.ResponseData.AsUCHAR[1] & 0x0B)) {
    Status = STATUS_DEVICE_PROTOCOL_ERROR;
  }

  if (NT_SUCCESS (Status) && !write && Bounced) {
    RtlCopyMemory (buf, Data, len);
  }

  if (Bounced) {
    ExReleaseFastMutex (&Dev->SdBounceLock);
  }

  return NT_SUCCESS (Status) ? 0 : SdFail (Status, block ? "CMD53 block" : "CMD53", addr);
}

int
rtwk_sdio_enable (
  void  *os_func,
  int   enable
  )
{
  // sdbus manages the function's I/O enable (SDIO_FLAG_DO_NOT_MANAGE_IO_ENABLE is not set): it is on while the
  // interface is initialized, so there is nothing to send for sdio_enable_func()
  UNREFERENCED_PARAMETER (enable);
  return (os_func != NULL) ? 0 : -ENODEV;
}

int
rtwk_sdio_set_block_size (
  void      *os_func,
  uint32_t  size
  )
{
  PRTW_DEVICE  Dev = os_func;
  USHORT       Block = (USHORT)size;
  NTSTATUS     Status;

  if ((Dev == NULL) || (size == 0) || (size > 2048)) {
    return -EINVAL;
  }

  Status = SdProperty (Dev, TRUE, SDP_FUNCTION_BLOCK_LENGTH, &Block, sizeof (Block));
  if (NT_SUCCESS (Status)) {
    (VOID)SdProperty (Dev, FALSE, SDP_FUNCTION_BLOCK_LENGTH, &Block, sizeof (Block));
    Dev->SdFnBlock = Block;
  }

  RtwLog ("sdio: function block length %u (asked %u): 0x%08x", Dev->SdFnBlock, size, Status);
  return (NT_SUCCESS (Status) && Dev->SdFnBlock == size) ? 0 : -EIO;
}

int
rtwk_sdio_irq_enable (
  void  *os_func,
  int   enable
  )
{
  PRTW_DEVICE  Dev = os_func;
  BOOLEAN      On = enable ? TRUE : FALSE;
  NTSTATUS     Status;

  if (Dev == NULL) {
    return -ENODEV;
  }

  InterlockedExchange (&mIrqEnabled, On);
  Status = SdProperty (Dev, TRUE, SDP_FUNCTION_INT_ENABLE, &On, sizeof (On));
  RtwLog ("sdio: card interrupt %s: 0x%08x", On ? "enabled" : "disabled", Status);
  return NT_SUCCESS (Status) ? 0 : -EIO;
}

/* sdbus card interrupt callback (CallbackAtDpcLevel = FALSE: PASSIVE_LEVEL) */
static SDBUS_CALLBACK_ROUTINE  RtwSdioInterrupt;

static VOID
RtwSdioInterrupt (
  _In_ PVOID  Context,
  _In_ ULONG  InterruptType
  )
{
  PRTW_DEVICE  Dev = Context;

  UNREFERENCED_PARAMETER (InterruptType);
  InterlockedIncrement (&mIrqBusy);
  InterlockedIncrement64 (&mIrqCount);
  if (mIrqEnabled && Dev->Probed) {
    rtw_linux_sdio_irq ();
  }

  // before the count: rtwk_irq_synchronize() callers give the interface back next
  (VOID)Dev->Sd.AcknowledgeInterrupt (Dev->Sd.Context);
  InterlockedDecrement (&mIrqBusy);
}

void
rtwk_irq_synchronize (
  void
  )
{
  LARGE_INTEGER  Wait;

  Wait.QuadPart = -10 * 1000;     // 1 ms
  while (mIrqBusy != 0) {
    if (KeGetCurrentIrql () != PASSIVE_LEVEL) {
      return;
    }

    KeDelayExecutionThread (KernelMode, FALSE, &Wait);
  }
}

/* ---- memory the Linux side calls DMA memory: plain non-paged pool (no device DMA over SDIO) ---- */
void *
rtwk_dma_alloc (
  size_t    size,
  uint64_t  *dma
  )
{
  void  *Va = rtwk_alloc (size, 1);

  *dma = 0;
  return Va;
}

void
rtwk_dma_free (
  void  *va
  )
{
  rtwk_free (va);
}

void *
rtwk_dma_heap_alloc (
  size_t  size
  )
{
  UNREFERENCED_PARAMETER (size);
  return NULL;                    // skb data then comes from rtwk_alloc
}

void
rtwk_dma_heap_free (
  void  *va
  )
{
  UNREFERENCED_PARAMETER (va);
}

int
rtwk_dma_lookup (
  const void  *va,
  uint64_t    *dma
  )
{
  UNREFERENCED_PARAMETER (va);
  *dma = 0;
  return -1;
}

void
rtwk_dma_sync (
  const void  *va,
  size_t      size,
  int         to_device
  )
{
  UNREFERENCED_PARAMETER (va);
  UNREFERENCED_PARAMETER (size);
  UNREFERENCED_PARAMETER (to_device);
}

uint32_t
rtwk_pci_cfg_read (
  void      *os_dev,
  uint32_t  offset,
  void      *buf,
  uint32_t  len
  )
{
  UNREFERENCED_PARAMETER (os_dev);
  UNREFERENCED_PARAMETER (offset);
  RtlZeroMemory (buf, len);
  return 0;
}

uint32_t
rtwk_pci_cfg_write (
  void        *os_dev,
  uint32_t    offset,
  const void  *buf,
  uint32_t    len
  )
{
  UNREFERENCED_PARAMETER (os_dev);
  UNREFERENCED_PARAMETER (offset);
  UNREFERENCED_PARAMETER (buf);
  UNREFERENCED_PARAMETER (len);
  return 0;
}

/* ---- attach: nothing to connect beyond the interface opened in RtwHwMap ---- */
NTSTATUS
RtwOsAttach (
  _In_ PRTW_DEVICE  Dev
  )
{
  if ((mSdDev != NULL) && (mSdDev != Dev)) {
    return STATUS_DEVICE_BUSY;
  }

  if (!Dev->SdOpen) {
    return STATUS_DEVICE_NOT_READY;
  }

  mSdDev = Dev;
  return STATUS_SUCCESS;
}

VOID
RtwOsDetach (
  _In_ PRTW_DEVICE  Dev
  )
{
  if (Dev->SdOpen) {
    (VOID)rtwk_sdio_irq_enable (Dev, 0);
  }

  rtwk_irq_synchronize ();
  if (mSdDev == Dev) {
    mSdDev = NULL;
  }
}

/* ---- the function's identity: VID/PID from its hardware ID (SD\VID_024C&PID_C821...) ---- */
static ULONG
HexAfter (
  _In_ PCWSTR  Ids,
  _In_ PCWSTR  Key
  )
{
  PCWSTR  P;
  ULONG   V = 0;
  ULONG   I;

  for (P = Ids; *P != 0; P += wcslen (P) + 1) {
    PCWSTR  Hit = wcsstr (P, Key);

    if (Hit == NULL) {
      continue;
    }

    Hit += wcslen (Key);
    for (I = 0; I < 4; I++) {
      WCHAR  C = Hit[I];

      V <<= 4;
      if (C >= L'0' && C <= L'9') {
        V |= C - L'0';
      } else if (C >= L'A' && C <= L'F') {
        V |= C - L'A' + 10;
      } else if (C >= L'a' && C <= L'f') {
        V |= C - L'a' + 10;
      } else {
        return 0;
      }
    }

    return V;
  }

  return 0;
}

static VOID
ReadIds (
  _In_ PRTW_DEVICE  Dev
  )
{
  WCHAR     Buf[512];
  ULONG     Len = 0;
  NTSTATUS  Status;

  RtlZeroMemory (Buf, sizeof (Buf));
  Status = IoGetDeviceProperty (WdfDeviceWdmGetPhysicalDevice (Dev->Device), DevicePropertyHardwareID,
                                sizeof (Buf) - 2 * sizeof (WCHAR), Buf, &Len);
  if (NT_SUCCESS (Status)) {
    Dev->SdVendor = (USHORT)HexAfter (Buf, L"VID_");
    Dev->SdDeviceId = (USHORT)HexAfter (Buf, L"PID_");
    RtwLog ("sdio: hardware ID %ws", Buf);
  }

  if (Dev->SdVendor == 0) {
    Dev->SdVendor   = 0x024C;     // the INF only binds the RTL8821CS
    Dev->SdDeviceId = 0xC821;
  }
}

/* ---- map / unmap (PrepareHardware / ReleaseHardware) ---- */
NTSTATUS
RtwHwMap (
  _In_ PRTW_DEVICE   Dev,
  _In_ WDFCMRESLIST  Raw,
  _In_ WDFCMRESLIST  Translated
  )
{
  SDBUS_INTERFACE_PARAMETERS  Params;
  USHORT                      Block = 512;
  NTSTATUS                    Status;

  UNREFERENCED_PARAMETER (Raw);
  UNREFERENCED_PARAMETER (Translated);

  if (Dev->SdOpen) {
    return STATUS_SUCCESS;
  }

  if (Dev->SdBounce == NULL) {
    Dev->SdBounce = ExAllocatePool2 (POOL_FLAG_NON_PAGED, SDIO_BOUNCE, RTW_POOL_TAG);
    if (Dev->SdBounce == NULL) {
      return STATUS_INSUFFICIENT_RESOURCES;
    }

    ExInitializeFastMutex (&Dev->SdBounceLock);
  }

  Status = SdBusOpenInterface (WdfDeviceWdmGetPhysicalDevice (Dev->Device), &Dev->Sd, sizeof (Dev->Sd),
                               SDBUS_INTERFACE_VERSION);
  if (!NT_SUCCESS (Status)) {
    RtwLog ("sdio: SdBusOpenInterface failed 0x%08x", Status);
    return Status;
  }

  RtlZeroMemory (&Params, sizeof (Params));
  Params.Size                      = sizeof (Params);
  Params.TargetObject              = WdfDeviceWdmGetAttachedDevice (Dev->Device);
  Params.DeviceGeneratesInterrupts = TRUE;
  Params.CallbackAtDpcLevel        = FALSE;
  Params.CallbackRoutine           = RtwSdioInterrupt;
  Params.CallbackRoutineContext    = Dev;
  Status = Dev->Sd.InitializeInterface (Dev->Sd.Context, &Params);
  if (!NT_SUCCESS (Status)) {
    RtwLog ("sdio: InitializeInterface failed 0x%08x", Status);
    Dev->Sd.InterfaceDereference (Dev->Sd.Context);
    return Status;
  }

  Dev->SdOpen = TRUE;
  (VOID)SdProperty (Dev, FALSE, SDP_FUNCTION_NUMBER, &Dev->SdFunction, sizeof (Dev->SdFunction));
  (VOID)SdProperty (Dev, FALSE, SDP_BUS_WIDTH, &Dev->SdBusWidth, sizeof (Dev->SdBusWidth));
  (VOID)SdProperty (Dev, FALSE, SDP_BUS_CLOCK, &Dev->SdClock, sizeof (Dev->SdClock));
  (VOID)SdProperty (Dev, FALSE, SDP_HOST_BLOCK_LENGTH, &Dev->SdHostBlock, sizeof (Dev->SdHostBlock));
  Status = SdProperty (Dev, TRUE, SDP_FUNCTION_BLOCK_LENGTH, &Block, sizeof (Block));
  (VOID)SdProperty (Dev, FALSE, SDP_FUNCTION_BLOCK_LENGTH, &Dev->SdFnBlock, sizeof (Dev->SdFnBlock));
  if (Dev->SdFunction == 0) {
    Dev->SdFunction = 1;
  }

  ReadIds (Dev);
  RtwLog ("sdio: %04x:%04x function %u, %u-bit, clock %u, host block %u, function block %u (set 0x%08x)",
          Dev->SdVendor, Dev->SdDeviceId, Dev->SdFunction, Dev->SdBusWidth, Dev->SdClock, Dev->SdHostBlock,
          Dev->SdFnBlock, Status);
  return STATUS_SUCCESS;
}

VOID
RtwHwUnmap (
  _In_ PRTW_DEVICE  Dev
  )
{
  if (Dev->SdOpen) {
    InterlockedExchange (&mIrqEnabled, 0);
    rtwk_irq_synchronize ();
    Dev->SdOpen = FALSE;
    Dev->Sd.InterfaceDereference (Dev->Sd.Context);
    RtwLog ("sdio: interface closed (%lld card interrupts, %lld command errors)", mIrqCount, mCmdErrors);
  }

  if (Dev->SdBounce != NULL) {
    ExFreePoolWithTag (Dev->SdBounce, RTW_POOL_TAG);
    Dev->SdBounce = NULL;
  }
}

/* WLAN MAC register through four CMD52 (rtw88's direct path before power-on). PASSIVE_LEVEL. */
NTSTATUS
RtwHwRead32Checked (
  _In_ PRTW_DEVICE  Dev,
  _In_ ULONG        Offset,
  _Out_ ULONG       *Value
  )
{
  UCHAR  B[4];
  ULONG  I;

  *Value = 0xFFFFFFFF;
  if (!Dev->SdOpen || (Offset > 0xFFFC) || (Offset & 3) || (KeGetCurrentIrql () != PASSIVE_LEVEL)) {
    return STATUS_INVALID_PARAMETER;
  }

  for (I = 0; I < 4; I++) {
    if (rtwk_sdio_rw_direct (Dev, Dev->SdFunction, 0, SDIO_MAC_WINDOW | (Offset + I), 0, &B[I]) != 0) {
      return STATUS_IO_DEVICE_ERROR;
    }
  }

  *Value = B[0] | ((ULONG)B[1] << 8) | ((ULONG)B[2] << 16) | ((ULONG)B[3] << 24);
  return STATUS_SUCCESS;
}

ULONG
RtwRead32 (
  _In_ PRTW_DEVICE  Dev,
  _In_ ULONG        Offset
  )
{
  ULONG  V;

  (VOID)RtwHwRead32Checked (Dev, Offset, &V);
  return V;
}

/* REG_SYS_CFG1 (0xF0): chip version, cut, MP/test chip, RF paths (rtw88 rtw_chip_parameter_setup) */
VOID
RtwHwLogChipInfo (
  _In_ PRTW_DEVICE  Dev
  )
{
  ULONG  V;

  if (NT_SUCCESS (RtwHwRead32Checked (Dev, 0xF0, &V))) {
    RtwLog ("chip: SYS_CFG1 0x%08x (cut %u, %s chip, %uT%uR)", V, (V >> 12) & 0xF, (V & (1u << 23)) ? "test" : "MP",
            (V & (1u << 27)) ? 2 : 1, (V & (1u << 27)) ? 2 : 1);
  } else {
    RtwLog ("chip: SYS_CFG1 not readable over SDIO");
  }
}

/* for probe.c */
VOID
RtwSdioFillInfo (
  _In_ PRTW_DEVICE              Dev,
  _Out_ struct rtw_sdio_info    *Info
  )
{
  RtlZeroMemory (Info, sizeof (*Info));
  Info->os_func       = Dev;
  Info->vendor        = Dev->SdVendor;
  Info->device        = Dev->SdDeviceId;
  Info->function      = Dev->SdFunction;
  Info->bus_width     = Dev->SdBusWidth;
  Info->uhs           = 0;          // dwmshcsdio: high speed only (Sdio.asl, max-frequency 50 MHz)
  Info->clock_khz     = Dev->SdClock;
  Info->max_blk_size  = 512;
  Info->max_blk_count = 511;
}
