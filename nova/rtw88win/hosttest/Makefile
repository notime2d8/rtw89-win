# rtw88win host tests: make -C hosttest   (needs clang-22, OpenSSL and the WDK headers, WDKKM; ASan + UBSan)
#   test_rtw88win_direct     the Linux side on the simulated chip (rtwk_sdio_* straight into sim8821cs.c)
#   test_rtw88win_transport  the same stages through the real driver/sdio.c and a fake sdbus (fake_wdk.c),
#                            plus the transport tests (test_transport.c)
CC       = clang-22
CFLAGS   = -std=gnu11 -O1 -g -Wall -Wno-unused-parameter -fsanitize=address,undefined -fno-sanitize=alignment,function
WDKKM   ?= $(HOME)/windows/vita-toolchain/tmp/vita-rtw-wdk/c/Include/10.0.26100.0/km
WDKINC   = -I wdk -idirafter $(WDKKM) -Wno-unknown-pragmas -Wno-microsoft-anon-tag -fms-extensions
LINUXINC = -D__KERNEL__ -DCONFIG_RTW88_8821CS=1 -DCONFIG_RTW88_SDIO=1 -DRTW_RTW88=1 -I ../port/compat/include -w
B        = ../build/host
RUN      = ASAN_OPTIONS=detect_leaks=0 RTW_FW_DIR=$(CURDIR)/../../firmware timeout 600

all: run

objs:
	./hostcc.sh $(B)
	$(CC) $(CFLAGS) $(LINUXINC) -I ../third_party/rtw88 -c test_tables.c -o $(B)/x_tables.o

$(B)/test_rtw88win_direct: objs test_rtw88win.c test_wpa3.c sae_peer.c host_os.c sim8821cs.c harness_direct.c host.h
	$(CC) $(CFLAGS) -o $@ test_rtw88win.c test_wpa3.c sae_peer.c host_os.c sim8821cs.c harness_direct.c $(B)/*.o -lpthread -lcrypto

$(B)/test_rtw88win_transport: objs test_rtw88win.c test_wpa3.c sae_peer.c test_transport.c host_os.c sim8821cs.c fake_wdk.c fake_wdk.h \
		transport_glue.c ../port/driver/sdio.c host.h
	$(CC) $(CFLAGS) -DSIM_TRANSPORT -c host_os.c -o $(B)/t_host_os.oo
	$(CC) $(CFLAGS) -DSIM_TRANSPORT -c sim8821cs.c -o $(B)/t_sim.oo
	$(CC) $(CFLAGS) -DSIM_TRANSPORT -DRTW_TRANSPORT_TESTS -c test_rtw88win.c -o $(B)/t_test.oo
	$(CC) $(CFLAGS) -c test_wpa3.c -o $(B)/t_wpa3.oo
	$(CC) $(CFLAGS) -c sae_peer.c -o $(B)/t_sae_peer.oo
	$(CC) $(CFLAGS) $(LINUXINC) -c test_transport.c -o $(B)/t_transport.oo
	$(CC) $(CFLAGS) $(WDKINC) -c fake_wdk.c -o $(B)/t_fake.oo
	$(CC) $(CFLAGS) $(WDKINC) -c transport_glue.c -o $(B)/t_glue.oo
	$(CC) $(CFLAGS) $(WDKINC) -Wno-unused-function -c ../port/driver/sdio.c -o $(B)/t_sdio.oo
	$(CC) $(CFLAGS) -o $@ $(B)/t_*.oo $(B)/*.o -lpthread -lcrypto

run: $(B)/test_rtw88win_direct $(B)/test_rtw88win_transport
	$(RUN) $(B)/test_rtw88win_direct
	$(RUN) $(B)/test_rtw88win_transport

.PHONY: all objs run
