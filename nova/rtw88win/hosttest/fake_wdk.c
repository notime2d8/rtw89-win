// SPDX-License-Identifier: BSD-3-Clause
/*
 * rtw88win host tests: the kernel and SD bus functions the real driver/sdio.c calls, for a native build against
 * wdk/ntddk.h, wdk/wdf.h and the WDK's own ntddsd.h/sddef.h.
 *
 * The SD bus fake behaves as sdbus does for a function driver, and checks what the driver hands it:
 *  - SdBusOpenInterface: version and size; InitializeInterface: the callback, PASSIVE delivery
 *  - SDRF_GET/SET_PROPERTY: function number, bus width, clock, host and function block length, function interrupt
 *    enable; the buffer length must match the property's type
 *  - SDRF_DEVICE_COMMAND CMD52/CMD53: the argument is decoded with the WDK's SD_RW_DIRECT_ARGUMENT /
 *    SD_RW_EXTENDED_ARGUMENT; the descriptor's direction, transfer type and response type must agree with it; a
 *    CMD53 needs a built MDL whose length is the packet's Length, and Length must equal count (byte mode, 0 = 512)
 *    or count x function block length (block mode); R5 response data and flags come back as dwcmshc reports them
 *  - the card interrupt: one callback at a time; sdbus masks it from the callback until AcknowledgeInterrupt, and a
 *    level that is still asserted is delivered again afterwards
 * Every command goes into a log (fake_cmd_log) and can be made to fail (fake_inject_*).
 */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "wdk/ntddk.h"
#include "wdk/wdf.h"
#include <ntddsd.h>
#include <sanitizer/asan_interface.h>
#include "fake_wdk.h"
#include "host.h"

struct fake_stats fk;
struct fake_cmd fake_log[FAKE_LOG_MAX];
unsigned fake_log_n;
KIRQL fake_irql;

static pthread_mutex_t fklk = PTHREAD_MUTEX_INITIALIZER;
static DEVICE_OBJECT fake_pdo, fake_fdo;
static PSDBUS_CALLBACK_ROUTINE cb;
static PVOID cb_ctx;
static int int_enabled, awaiting_ack, refs;
static USHORT fn_block = 64;            /* until the driver sets it, like a card's FBR default */
static volatile int in_flight;

/* ---- kernel ---- */
KIRQL KeGetCurrentIrql (void) { return fake_irql; }

_Static_assert(sizeof(pthread_mutex_t) <= sizeof(FAST_MUTEX), "FAST_MUTEX storage");
void ExInitializeFastMutex (PFAST_MUTEX m) { pthread_mutex_init((pthread_mutex_t *)m, NULL); }
void ExAcquireFastMutex (PFAST_MUTEX m) { pthread_mutex_lock((pthread_mutex_t *)m); }
void ExReleaseFastMutex (PFAST_MUTEX m) { pthread_mutex_unlock((pthread_mutex_t *)m); }

PVOID ExAllocatePool2 (uint64_t flags, SIZE_T n, ULONG tag)
{
	(void)tag;
	if (flags != POOL_FLAG_NON_PAGED)
		host_fail("ExAllocatePool2 without POOL_FLAG_NON_PAGED");
	__atomic_add_fetch(&fk.pool_live, 1, __ATOMIC_SEQ_CST);
	return calloc(1, n);
}

void ExFreePoolWithTag (PVOID p, ULONG tag)
{
	(void)tag;
	if (p)
		__atomic_sub_fetch(&fk.pool_live, 1, __ATOMIC_SEQ_CST);
	free(p);
}

PMDL IoAllocateMdl (PVOID va, ULONG len, BOOLEAN secondary, BOOLEAN charge, PIRP irp)
{
	PMDL m = calloc(1, sizeof(*m));

	(void)secondary; (void)charge; (void)irp;
	m->va = va;
	m->len = len;
	__atomic_add_fetch(&fk.mdl_live, 1, __ATOMIC_SEQ_CST);
	return m;
}

/* Windows reads the page table entry of every page: memory past the buffer is bug check 0x1A/0x1240 (2026-12-22) */
void MmBuildMdlForNonPagedPool (PMDL m)
{
	void *bad = __asan_region_is_poisoned(m->va, m->len);

	if (bad) {
		fprintf(stderr, "MmBuildMdlForNonPagedPool: %u bytes, buffer ends after %u\n", (unsigned)m->len,
			(unsigned)((char *)bad - (char *)m->va));
		abort();
	}
	m->built = 1;
}

void IoFreeMdl (PMDL m)
{
	__atomic_sub_fetch(&fk.mdl_live, 1, __ATOMIC_SEQ_CST);
	free(m);
}

NTSTATUS KeDelayExecutionThread (int mode, BOOLEAN alertable, LARGE_INTEGER *interval)
{
	struct timespec ts;
	int64_t ns = -interval->QuadPart * 100;

	(void)mode; (void)alertable;
	if (KeGetCurrentIrql() != PASSIVE_LEVEL)
		host_fail("KeDelayExecutionThread above PASSIVE_LEVEL");
	ts.tv_sec = ns / 1000000000;
	ts.tv_nsec = ns % 1000000000;
	nanosleep(&ts, NULL);
	return STATUS_SUCCESS;
}

NTSTATUS IoGetDeviceProperty (PDEVICE_OBJECT d, DEVICE_REGISTRY_PROPERTY p, ULONG len, PVOID buf, PULONG ret)
{
	static const wchar_t ids[] = L"SD\\VID_024C&PID_C821&FN_1\0SD\\VID_024C&PID_C821\0";

	(void)d;
	if (p != DevicePropertyHardwareID)
		return STATUS_INVALID_PARAMETER;
	*ret = sizeof(ids);
	if (len < sizeof(ids))
		return STATUS_INSUFFICIENT_RESOURCES;
	memcpy(buf, ids, sizeof(ids));
	return STATUS_SUCCESS;
}

PDEVICE_OBJECT WdfDeviceWdmGetPhysicalDevice (WDFDEVICE d) { (void)d; return &fake_pdo; }
PDEVICE_OBJECT WdfDeviceWdmGetAttachedDevice (WDFDEVICE d) { (void)d; return &fake_fdo; }

void RtwLog (PCSTR fmt, ...)
{
	char line[512];
	va_list a;

	va_start(a, fmt);
	vsnprintf(line, sizeof(line), fmt, a);
	va_end(a);
	host_log(2, line);
}

/* ---- the SD bus interface ---- */
static void if_ref (PVOID ctx) { (void)ctx; refs++; }
static void if_deref (PVOID ctx) { (void)ctx; refs--; fk.dereferences++; }

static NTSTATUS if_init (PVOID ctx, PSDBUS_INTERFACE_PARAMETERS p)
{
	(void)ctx;
	if (p->Size != sizeof(*p) || !p->CallbackRoutine || p->CallbackAtDpcLevel || !p->TargetObject) {
		fk.bad_requests++;
		return STATUS_INVALID_PARAMETER;
	}
	cb = p->CallbackRoutine;
	cb_ctx = p->CallbackRoutineContext;
	fk.initialized++;
	return STATUS_SUCCESS;
}

static NTSTATUS if_ack (PVOID ctx)
{
	(void)ctx;
	pthread_mutex_lock(&fklk);
	if (!awaiting_ack)
		fk.spurious_acks++;
	awaiting_ack = 0;
	fk.acks++;
	pthread_mutex_unlock(&fklk);
	return STATUS_SUCCESS;
}

NTSTATUS SdBusOpenInterface (PDEVICE_OBJECT Pdo, PSDBUS_INTERFACE_STANDARD I, USHORT Size, USHORT Version)
{
	if (Pdo != &fake_pdo || Size != sizeof(*I) || Version != SDBUS_INTERFACE_VERSION) {
		fk.bad_requests++;
		return STATUS_INVALID_PARAMETER;
	}
	memset(I, 0, sizeof(*I));
	I->Size = Size;
	I->Version = Version;
	I->Context = &fake_pdo;
	I->InterfaceReference = if_ref;
	I->InterfaceDereference = if_deref;
	I->InitializeInterface = if_init;
	I->AcknowledgeInterrupt = if_ack;
	refs = 1;
	fk.opened++;
	return STATUS_SUCCESS;
}

/* the simulator's interrupt thread, for a pending card interrupt (sim_irq_deliver) */
void fake_sdbus_deliver (void)
{
	pthread_mutex_lock(&fklk);
	if (!int_enabled || !cb || awaiting_ack) {
		if (awaiting_ack)
			fk.masked_while_pending++;
		pthread_mutex_unlock(&fklk);
		return;
	}
	awaiting_ack = 1;
	fk.callbacks++;
	pthread_mutex_unlock(&fklk);
	cb(cb_ctx, SDBUS_INTTYPE_DEVICE);
	pthread_mutex_lock(&fklk);
	if (awaiting_ack)
		fk.callback_without_ack++;
	pthread_mutex_unlock(&fklk);
}

static void log_cmd (const struct fake_cmd *c)
{
	pthread_mutex_lock(&fklk);
	if (fake_log_n < FAKE_LOG_MAX)
		fake_log[fake_log_n] = *c;
	fake_log_n++;
	pthread_mutex_unlock(&fklk);
}

static int inject (int *countdown)
{
	return *countdown > 0 && --*countdown == 0;
}

static NTSTATUS property (PSDBUS_REQUEST_PACKET P, int set)
{
	PVOID b = P->Parameters.GetSetProperty.Buffer;
	ULONG l = P->Parameters.GetSetProperty.Length;

#define WANT(type) do { if (l != sizeof(type) || !b) { fk.bad_requests++; return STATUS_INVALID_PARAMETER; } } while (0)
	switch (P->Parameters.GetSetProperty.Property) {
	case SDP_FUNCTION_NUMBER:
		WANT(UCHAR);
		if (set)
			return STATUS_NOT_SUPPORTED;
		*(UCHAR *)b = 1;
		return STATUS_SUCCESS;
	case SDP_BUS_WIDTH:
		WANT(UCHAR);
		if (!set)
			*(UCHAR *)b = 4;
		return STATUS_SUCCESS;
	case SDP_BUS_CLOCK:
		WANT(ULONG);
		if (!set)
			*(ULONG *)b = 50000;
		return STATUS_SUCCESS;
	case SDP_HOST_BLOCK_LENGTH:
		WANT(USHORT);
		if (!set)
			*(USHORT *)b = 512;
		return STATUS_SUCCESS;
	case SDP_FUNCTION_BLOCK_LENGTH:
		WANT(USHORT);
		if (set) {
			if (inject(&fk.inject_property_fail))
				return STATUS_IO_DEVICE_ERROR;
			if (*(USHORT *)b == 0 || *(USHORT *)b > 512)
				return STATUS_INVALID_PARAMETER;
			fn_block = *(USHORT *)b;
		} else {
			*(USHORT *)b = fn_block;
		}
		return STATUS_SUCCESS;
	case SDP_FUNCTION_INT_ENABLE:
		WANT(BOOLEAN);
		if (set) {
			pthread_mutex_lock(&fklk);
			int_enabled = *(BOOLEAN *)b != 0;
			pthread_mutex_unlock(&fklk);
			sim_set_irq_enabled(int_enabled);
			fk.int_enable_sets++;
		} else {
			*(BOOLEAN *)b = (BOOLEAN)int_enabled;
		}
		return STATUS_SUCCESS;
	default:
		return STATUS_NOT_SUPPORTED;
	}
#undef WANT
}

NTSTATUS SdBusSubmitRequest (PVOID ctx, PSDBUS_REQUEST_PACKET P)
{
	const SDCMD_DESCRIPTOR *d = &P->Parameters.DeviceCommand.CmdDesc;
	struct fake_cmd c = { 0 };
	NTSTATUS st = STATUS_SUCCESS;

	if (ctx != &fake_pdo || refs <= 0) {
		fk.bad_requests++;
		return STATUS_INVALID_PARAMETER;
	}
	if (KeGetCurrentIrql() > APC_LEVEL)
		host_fail("SdBusSubmitRequest above APC_LEVEL");
	if (__atomic_add_fetch(&in_flight, 1, __ATOMIC_SEQ_CST) > 1)
		fk.concurrent++;               /* sdbus queues them; counted to see how often rtw88 overlaps */
	fk.requests++;
	switch (P->RequestFunction) {
	case SDRF_GET_PROPERTY:
	case SDRF_SET_PROPERTY:
		st = property(P, P->RequestFunction == SDRF_SET_PROPERTY);
		break;
	case SDRF_DEVICE_COMMAND:
		c.cmd = d->Cmd;
		if (d->Cmd == SDCMD_IO_RW_DIRECT) {
			SD_RW_DIRECT_ARGUMENT a;
			uint8_t v;

			a.u.AsULONG = P->Parameters.DeviceCommand.Argument;
			c.write = a.u.bits.WriteToDevice;
			c.fn = a.u.bits.Function;
			c.addr = a.u.bits.Address;
			c.len = 1;
			fk.cmd52++;
			if (d->TransferType != SDTT_CMD_ONLY || d->ResponseType != SDRT_5 || d->CmdClass != SDCC_STANDARD ||
			    d->TransferDirection != (c.write ? SDTD_WRITE : SDTD_READ) || P->Parameters.DeviceCommand.Mdl) {
				fk.bad_requests++;
				st = STATUS_INVALID_PARAMETER;
				break;
			}
			if (inject(&fk.inject_cmd_fail)) {
				fk.injected++;
				st = STATUS_IO_TIMEOUT;
				break;
			}
			v = (uint8_t)a.u.bits.Data;
			if (c.fn != 1 || chip_cmd52(c.write, c.addr, &v)) {
				P->ResponseData.AsUCHAR[1] = 0x01;      /* OUT_OF_RANGE */
			} else {
				P->ResponseData.AsUCHAR[0] = v;
				P->ResponseData.AsUCHAR[1] = 0x20;      /* IO_CURRENT_STATE: CMD */
			}
			if (inject(&fk.inject_r5_error)) {
				fk.injected++;
				P->ResponseData.AsUCHAR[1] |= 0x08;     /* ERROR */
			}
		} else if (d->Cmd == SDCMD_IO_RW_EXTENDED) {
			SD_RW_EXTENDED_ARGUMENT a;
			PMDL m = P->Parameters.DeviceCommand.Mdl;
			ULONG len = P->Parameters.DeviceCommand.Length, want;

			a.u.AsULONG = P->Parameters.DeviceCommand.Argument;
			c.write = a.u.bits.WriteToDevice;
			c.fn = a.u.bits.Function;
			c.addr = a.u.bits.Address;
			c.block = a.u.bits.BlockMode;
			c.count = a.u.bits.Count;
			c.incr = a.u.bits.OpCode;
			c.len = len;
			fk.cmd53++;
			want = c.block ? c.count * fn_block : (c.count ? c.count : 512);
			if (!m || !m->built || m->len != len || len != want || (c.block && c.count == 0) ||
			    d->TransferType != (c.block ? SDTT_MULTI_BLOCK_NO_CMD12 : SDTT_SINGLE_BLOCK) ||
			    d->ResponseType != SDRT_5 || d->TransferDirection != (c.write ? SDTD_WRITE : SDTD_READ)) {
				fk.bad_requests++;
				st = STATUS_INVALID_PARAMETER;
				break;
			}
			if (len % 4)
				fk.cmd53_tail++;        /* a byte-mode length dwmshcsdio finishes with its PIO tail */
			if (inject(&fk.inject_cmd_fail)) {
				fk.injected++;
				st = STATUS_IO_TIMEOUT;
				break;
			}
			if (c.fn != 1 || chip_cmd53(c.write, c.addr, c.incr, c.block, m->va, len))
				st = STATUS_IO_DEVICE_ERROR;
			else
				P->ResponseData.AsUCHAR[1] = 0x20;
		} else {
			fk.bad_requests++;
			st = STATUS_NOT_SUPPORTED;
		}
		c.status = st;
		log_cmd(&c);
		break;
	default:
		fk.bad_requests++;
		st = STATUS_NOT_SUPPORTED;
	}
	__atomic_sub_fetch(&in_flight, 1, __ATOMIC_SEQ_CST);
	return st;
}
