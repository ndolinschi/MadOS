# Light build: one clang call per file, no parallel jobs needed.
CC = clang
CFLAGS = -std=c11 -Wall -Wextra -O2 -g -Icore -Ihost -Idevices
B = build

CORE = $(B)/classify.o $(B)/operands.o $(B)/translate.o $(B)/dispatch.o $(B)/mmu.o $(B)/memop.o \
       $(B)/exception.o $(B)/sysreg.o $(B)/machine.o
HOST = $(B)/jit_region.o $(B)/enter.o $(B)/disk.o $(B)/legacy_vmm.o $(B)/legacy_vmm_policy.o
DEV = $(B)/pvg_lite.o $(B)/pvg_metal.o $(B)/pvg_hash.o $(B)/platform.o $(B)/serial.o $(B)/gicv3.o $(B)/timer.o $(B)/pl011.o $(B)/pl031.o $(B)/cfg.o $(B)/bdif.o $(B)/pcie.o \
      $(B)/virtio.o $(B)/virtio_blk.o $(B)/virtio_net.o $(B)/virtio_input.o $(B)/virtio_snd.o $(B)/virtio_usb.o $(B)/virtio_balloon.o $(B)/xhci.o $(B)/vmapple.o $(B)/aes.o $(B)/pl061.o $(B)/metallib.o
ENGINE = $(CORE) $(HOST)
METAL_LIBS = -framework Foundation -framework QuartzCore -framework Metal -framework IOSurface -framework CoreGraphics -framework ImageIO -framework UniformTypeIdentifiers

TESTS = $(B)/test_classify $(B)/test_jit_region $(B)/test_operands $(B)/test_jit $(B)/test_mem \
        $(B)/test_mmu $(B)/test_exc $(B)/test_devices $(B)/test_dt_fixup $(B)/test_shutdown $(B)/test_pvg_hash \
        $(B)/test_platform $(B)/test_serial $(B)/test_legacy_vmm $(B)/test_share_focus $(B)/test_engine_bounds \
        $(B)/test_usb_bounds $(B)/test_virtio_bounds $(B)/test_metallib_bounds \
        $(B)/test_share_bounds $(B)/test_restore_bounds $(B)/test_libusb_bounds $(B)/test_dns_bounds \
        $(B)/test_net_filter $(B)/test_snapshot_integrity $(B)/test_vm_resources $(B)/test_share_windows \
        $(B)/test_virtio_io

all: $(TESTS) $(B)/hengevm $(B)/hengevm-ref $(B)/hvsparse

# Mac-only test tool: the same machine with the CPU on Hypervisor.framework, for comparing runs.
$(B)/hengevm-ref: host/hvf_ref.c host/hvf_ref.entitlements $(ENGINE) $(DEV)
	$(CC) $(CFLAGS) host/hvf_ref.c $(ENGINE) $(DEV) -framework Hypervisor $(METAL_LIBS) -o $@
	codesign -s - -f --entitlements host/hvf_ref.entitlements $@

# Mac-only graphics device (ParavirtualizedGraphics.framework, as QEMU uses it).
# Built for an older deployment target: the framework's memory callbacks are
# marked obsolete in macOS 27 without a documented replacement.
$(B)/pvg_hash.o: devices/pvg_hash.c devices/pvg_hash.h | $(B)
	$(CC) $(CFLAGS) -c $< -o $@
$(B)/pvg_metal.o: devices/pvg_metal.m devices/*.h core/*.h host/*.h | $(B)
	$(CC) $(CFLAGS) -fobjc-arc -Wno-unused-parameter -Wno-deprecated-declarations -c $< -o $@
$(B)/pvg_mac.o: devices/pvg_mac.m devices/*.h core/*.h host/*.h | $(B)
	$(CC) -fobjc-arc -O2 -g -Wall -mmacosx-version-min=15.2 -Icore -Ihost -Idevices -c $< -o $@

# User-mode NAT for the NIC: Homebrew's libslirp (brew install libslirp).
SLIRP_CFLAGS = $(shell pkg-config --cflags slirp)
SLIRP_LIBS = $(shell pkg-config --libs slirp)
$(B)/net_filter.o: host/net_filter.c host/net_filter.h | $(B)
	$(CC) $(CFLAGS) -c host/net_filter.c -o $@
$(B)/net_slirp.o: host/net_slirp.c host/net_filter.h host/*.h devices/*.h core/*.h | $(B)
	$(CC) $(CFLAGS) $(SLIRP_CFLAGS) -c $< -o $@
$(B)/dns_proxy.o: host/dns_proxy.c host/dns_proxy.h core/machine.h | $(B)
	$(CC) $(CFLAGS) -c $< -o $@

RB = $(B)/restore
RESTORE_PKGS = libplist-2.0 libusbmuxd-2.0 libimobiledevice-1.0 libimobiledevice-glue-1.0 libtatsu-1.0 libzip libcurl
RESTORE_CFLAGS = -O2 -w -DHAVE_CONFIG_H -Ithird_party/restore_config -Ithird_party -Ithird_party/libusb-1.0 \
                 -Ithird_party/libirecovery/include $(shell pkg-config --cflags $(RESTORE_PKGS) 2>/dev/null)
RESTORE_LIBS = $(shell pkg-config --libs $(RESTORE_PKGS) 2>/dev/null) -lz
IRECV_SRC = third_party/libirecovery/src/libirecovery.c
MUXD_SRC = $(wildcard third_party/usbmuxd/src/*.c)
IDR_SRC = $(wildcard third_party/idevicerestore/src/*.c)
RESTORE_OBJ = $(patsubst third_party/%.c,$(RB)/%.o,$(IRECV_SRC) $(MUXD_SRC) $(IDR_SRC))

# The helper that runs inside macOS on a virtual Mac (share.c serves it to the guest).
$(B)/henge-agent: tools/henge-agent.m
	@mkdir -p $(B)
	env -u SDKROOT -u IPHONEOS_DEPLOYMENT_TARGET xcrun --sdk macosx clang -arch arm64 -mmacosx-version-min=12.0 -fobjc-arc -Wall -Wextra -O2 -framework AppKit -framework ApplicationServices -framework CoreGraphics -framework ImageIO -weak_framework ScreenCaptureKit $< -o $@
	codesign -f -s - $@

# Compressed in the app: tools that sign an IPA would try to sign a bare Mach-O too.
$(B)/henge-agent.gz: $(B)/henge-agent
	gzip -9 -n -c $< > $@

$(B)/share_focus.o: host/share_focus.c host/share_focus.h | $(B)
	$(CC) $(CFLAGS) -c $< -o $@

$(B)/share_windows.o: host/share_windows.c host/share_windows.h | $(B)
	$(CC) $(CFLAGS) -c $< -o $@

$(B)/vm_resources.o: host/vm_resources.c host/vm_resources.h | $(B)
	$(CC) $(CFLAGS) -c $< -o $@

$(B)/share_apps.o: host/share_apps.c host/share_apps.h host/share_windows.h | $(B)
	$(CC) $(CFLAGS) -c $< -o $@

$(B)/share.o: host/share.c host/share.h host/share_apps.h host/share_focus.h host/share_windows.h
	$(CC) $(CFLAGS) -c $< -o $@

$(B)/test_vm_resources: tests/test_vm_resources.c $(B)/vm_resources.o | $(B)
	$(CC) $(CFLAGS) tests/test_vm_resources.c $(B)/vm_resources.o -o $@

test-vm-resources-asan: tests/test_vm_resources.c host/vm_resources.c host/vm_resources.h | $(B)
	gcc -std=c11 -Wall -Wextra -g -fsanitize=address,undefined -Ihost tests/test_vm_resources.c host/vm_resources.c -o $(B)/test_vm_resources_asan
	$(B)/test_vm_resources_asan
.PHONY: test-vm-resources-asan

$(B)/test_net_filter: tests/test_net_filter.c $(B)/net_filter.o
	$(CC) $(CFLAGS) tests/test_net_filter.c $(B)/net_filter.o -o $@

test-net-filter-asan: tests/test_net_filter.c host/net_filter.c | $(B)
	gcc -std=c11 -Wall -Wextra -g -fsanitize=address,undefined -Ihost tests/test_net_filter.c host/net_filter.c -o $(B)/test_net_filter_asan
	$(B)/test_net_filter_asan

$(B)/test_snapshot_integrity: tests/test_snapshot_integrity.c host/snapshot.c host/snapshot.h | $(B)
	$(CC) $(CFLAGS) -pthread tests/test_snapshot_integrity.c -o $@

test-snapshot-integrity-asan: tests/test_snapshot_integrity.c host/snapshot.c host/snapshot.h | $(B)
	gcc -std=c11 -Wall -Wextra -g -pthread -fsanitize=address,undefined -Ihost tests/test_snapshot_integrity.c -o $(B)/test_snapshot_integrity_asan
	$(B)/test_snapshot_integrity_asan
.PHONY: test-snapshot-integrity-asan
.PHONY: test-net-filter-asan
$(B)/test_install_teardown: tests/test_install_teardown.c host/libusb_shim.c host/usb_host.h | $(B)
	$(CC) $(CFLAGS) -D_GNU_SOURCE -pthread -Ithird_party tests/test_install_teardown.c host/libusb_shim.c -o $@

test-install-teardown-asan: tests/test_install_teardown.c host/libusb_shim.c host/usb_host.h | $(B)
	gcc -std=c11 -Wall -Wextra -g -D_GNU_SOURCE -pthread -fsanitize=address,undefined -Icore -Ihost -Idevices -Ithird_party tests/test_install_teardown.c host/libusb_shim.c -o $(B)/test_install_teardown_asan
	$(B)/test_install_teardown_asan
.PHONY: test-install-teardown-asan

$(B)/test_install_transition: ios/Henge/InstallTransitionPolicy.swift tests/test_install_transition.swift | $(B)
	xcrun --sdk macosx swiftc $^ -o $@

$(B)/test_apps_mode_policy: ios/Henge/MacAppCatalogPolicy.swift tests/test_apps_mode_policy.swift | $(B)
	xcrun --sdk macosx swiftc $^ -o $@

$(B)/test_hybrid_launch_policy: ios/Henge/MacAppCatalogPolicy.swift ios/Henge/HybridLaunchPolicy.swift tests/test_hybrid_launch_policy.swift | $(B)
	xcrun --sdk macosx swiftc $^ -o $@

$(B)/test_web_ui_auth: tests/test_web_ui_auth.c host/web_ui_auth.c host/web_ui_auth.h | $(B)
	$(CC) $(CFLAGS) tests/test_web_ui_auth.c host/web_ui_auth.c -o $@

test-web-ui-auth-asan: tests/test_web_ui_auth.c host/web_ui_auth.c host/web_ui_auth.h | $(B)
	gcc -std=c11 -Wall -Wextra -g -fsanitize=address,undefined -Ihost tests/test_web_ui_auth.c host/web_ui_auth.c -o $(B)/test_web_ui_auth_asan
	$(B)/test_web_ui_auth_asan
.PHONY: test-web-ui-auth-asan

$(B)/test_worker_ipc: tests/test_worker_ipc.c host/worker_ipc.c host/worker_ipc.h | $(B)
	$(CC) $(CFLAGS) tests/test_worker_ipc.c host/worker_ipc.c -lm -o $@

test-worker-ipc-asan: tests/test_worker_ipc.c host/worker_ipc.c host/worker_ipc.h | $(B)
	gcc -std=c11 -Wall -Wextra -g -fsanitize=address,undefined -Ihost tests/test_worker_ipc.c host/worker_ipc.c -lm -o $(B)/test_worker_ipc_asan
	$(B)/test_worker_ipc_asan
.PHONY: test-worker-ipc-asan
$(B)/hengevm: host/main.c $(ENGINE) $(DEV) $(B)/pvg_mac.o $(B)/net_slirp.o $(B)/net_filter.o $(B)/dns_proxy.o $(B)/share.o $(B)/share_apps.o $(B)/share_focus.o $(B)/share_windows.o $(B)/vm_resources.o $(B)/audio_mac.o $(B)/vm.o $(B)/snapshot.o $(B)/dt_fixup.o $(B)/usb_host.o $(B)/mac-restore/libhengerestore.a
	$(CC) $(CFLAGS) host/main.c $(ENGINE) $(DEV) $(B)/pvg_mac.o $(B)/net_slirp.o $(B)/net_filter.o $(B)/dns_proxy.o $(B)/share.o $(B)/share_apps.o $(B)/share_focus.o $(B)/share_windows.o $(B)/vm_resources.o $(B)/audio_mac.o $(B)/vm.o $(B)/snapshot.o $(B)/dt_fixup.o $(B)/usb_host.o $(B)/mac-restore/libhengerestore.a -lz -lcompression -framework Foundation -framework CFNetwork -framework Security -framework SystemConfiguration -framework IOKit $(SLIRP_LIBS) -framework AudioToolbox -framework ParavirtualizedGraphics -framework Metal -framework IOSurface \
	    -framework Foundation -framework CoreGraphics -framework ImageIO -framework UniformTypeIdentifiers -framework CoreFoundation \
	    -framework AppKit -framework QuartzCore -o $@

# mmu.c: no SIMD (hv_tlb_refill runs with the guest's SIMD registers live).
$(B)/mmu.o: core/mmu.c core/*.h host/*.h | $(B)
	$(CC) $(CFLAGS) -mgeneral-regs-only -c $< -o $@
$(B)/%.o: core/%.c core/*.h host/*.h | $(B)
	$(CC) $(CFLAGS) -c $< -o $@
$(B)/%.o: host/%.c host/*.h core/*.h devices/*.h | $(B)
	$(CC) $(CFLAGS) -c $< -o $@
$(B)/%.o: host/%.S | $(B)
	$(CC) -c $< -o $@
$(B)/%.o: devices/%.c devices/*.h core/*.h host/*.h | $(B)
	$(CC) $(CFLAGS) -c $< -o $@

$(B)/test_classify: tests/test_classify.c tests/classify_cases.s $(B)/classify.o
	$(CC) $(CFLAGS) $^ -o $@
$(B)/test_jit_region: tests/test_jit_region.c $(B)/jit_region.o
	$(CC) $(CFLAGS) $^ -o $@
$(B)/test_operands: tests/test_operands.c tests/operand_cases.s $(B)/operands.o
	$(CC) $(CFLAGS) $^ -o $@
$(B)/test_mmu: tests/test_mmu.c $(ENGINE)
	$(CC) $(CFLAGS) tests/test_mmu.c $(ENGINE) -o $@

$(B)/test_shutdown: tests/test_shutdown.c $(ENGINE)
	$(CC) $(CFLAGS) $^ -o $@

# Native app lifecycle with real devices and networking; no restore assets.
$(B)/test_dns_lifecycle: tests/test_dns_lifecycle.c $(B)/dns_proxy.o
	$(CC) $(CFLAGS) $^ -o $@

$(B)/test_vm_lifecycle: tests/test_vm_lifecycle.c ios/Henge/Native/henge-vm.c $(ENGINE) $(DEV) $(B)/vm.o $(B)/snapshot.o $(B)/audio_mac.o $(B)/net_slirp.o $(B)/net_filter.o $(B)/dns_proxy.o $(B)/share.o $(B)/share_apps.o $(B)/share_focus.o $(B)/share_windows.o $(B)/vm_resources.o $(B)/usb_host.o $(B)/dt_fixup.o
	$(CC) $(CFLAGS) -Iios/Henge/Native $^ $(SLIRP_LIBS) $(METAL_LIBS) -framework AudioToolbox -lcompression -o $@

test-vm-lifecycle: $(B)/test_vm_lifecycle
	$(B)/test_vm_lifecycle
.PHONY: test-vm-lifecycle

$(B)/test_pvg_lifecycle: tests/test_pvg_lifecycle.m $(ENGINE) $(DEV)
	$(CC) $(CFLAGS) -fobjc-arc $^ $(METAL_LIBS) -o $@

$(B)/hvsparse: tools/hvsparse_main.c host/hvsparse.c host/hvsparse.h | $(B)
	$(CC) $(CFLAGS) tools/hvsparse_main.c host/hvsparse.c -o $@

# Block-level tests: test_X.c plus X_programs.S, run natively and through the JIT.
$(B)/test_devices: tests/test_devices.c tests/devices_programs.S tests/harness.S tests/harness.h $(ENGINE) $(DEV)
	$(CC) $(CFLAGS) -Itests tests/test_devices.c tests/devices_programs.S tests/harness.S $(ENGINE) $(DEV) $(METAL_LIBS) -o $@
# The device-tree identity rewrite, on crafted blobs (no machine needed).
$(B)/test_pvg_hash: tests/test_pvg_hash.c $(B)/pvg_hash.o | $(B)
	$(CC) $(CFLAGS) tests/test_pvg_hash.c $(B)/pvg_hash.o -o $@
$(B)/test_dt_fixup: tests/test_dt_fixup.c host/dt_fixup.c host/dt_fixup.h devices/platform.c devices/platform.h devices/serial.c devices/serial.h | $(B)
	$(CC) $(CFLAGS) tests/test_dt_fixup.c host/dt_fixup.c devices/platform.c devices/serial.c -o $@

$(B)/test_platform: tests/test_platform.c devices/platform.c devices/platform.h devices/serial.c devices/serial.h | $(B)
	$(CC) $(CFLAGS) tests/test_platform.c devices/platform.c devices/serial.c -o $@

$(B)/test_serial: tests/test_serial.c devices/serial.c devices/serial.h | $(B)
	$(CC) $(CFLAGS) tests/test_serial.c devices/serial.c -o $@

$(B)/test_share_focus: tests/test_share_focus.c $(B)/share_focus.o | $(B)
	$(CC) $(CFLAGS) tests/test_share_focus.c $(B)/share_focus.o -o $@

$(B)/test_legacy_vmm: tests/test_legacy_vmm.c host/legacy_vmm.h $(ENGINE) | $(B)
	$(CC) $(CFLAGS) tests/test_legacy_vmm.c $(ENGINE) -o $@
# The USB controller and the USB device port, on requests that do not fit.
$(B)/test_usb_bounds: tests/test_usb_bounds.c $(ENGINE) $(DEV)
	$(CC) $(CFLAGS) $^ $(METAL_LIBS) -o $@
# The virtio devices, the guest's network and the interrupt controller, on rings, lengths and offsets that do not fit.
$(B)/test_virtio_bounds: tests/test_virtio_bounds.c $(ENGINE) $(DEV) $(B)/net_slirp.o $(B)/net_filter.o $(B)/dns_proxy.o
	$(CC) $(CFLAGS) $^ $(SLIRP_LIBS) $(METAL_LIBS) -o $@
$(B)/test_virtio_io: tests/test_virtio_io.c $(ENGINE) $(DEV)
	$(CC) $(CFLAGS) $^ $(METAL_LIBS) -pthread -o $@
test-virtio-io-asan: tests/test_virtio_io.c $(ENGINE) $(DEV) | $(B)
	gcc -std=c11 -Wall -Wextra -g -pthread -fsanitize=address,undefined -Icore -Ihost -Idevices \
		tests/test_virtio_io.c $(ENGINE) $(DEV) -o $(B)/test_virtio_io_asan $(METAL_LIBS)
	$(B)/test_virtio_io_asan
test-virtio-bounds-asan: tests/test_virtio_bounds.c $(ENGINE) $(DEV) $(B)/net_slirp.o $(B)/net_filter.o $(B)/dns_proxy.o | $(B)
	gcc -std=c11 -Wall -Wextra -g -pthread -fsanitize=address,undefined -Icore -Ihost -Idevices \
		tests/test_virtio_bounds.c $(ENGINE) $(DEV) $(B)/net_slirp.o $(B)/net_filter.o $(B)/dns_proxy.o \
		-o $(B)/test_virtio_bounds_asan $(SLIRP_LIBS) $(METAL_LIBS)
	$(B)/test_virtio_bounds_asan
test-disk-iov-asan: tests/test_disk_iov.c host/disk.c | $(B)
	gcc -std=c11 -Wall -Wextra -g -D_GNU_SOURCE -fsanitize=address,undefined -Ihost -Icore tests/test_disk_iov.c host/disk.c -o $(B)/test_disk_iov_asan
	$(B)/test_disk_iov_asan
.PHONY: test-virtio-io-asan test-virtio-bounds-asan test-disk-iov-asan
$(B)/test_%: tests/test_%.c tests/%_programs.S tests/harness.S tests/harness.h $(ENGINE)
	$(CC) $(CFLAGS) -Itests tests/test_$*.c tests/$*_programs.S tests/harness.S $(ENGINE) -o $@

test: all
	@ulimit -s 65520; for t in $(TESTS); do echo "== $$t"; $$t || exit 1; done # a test keeps a whole HvCpu (2 MB of TLB and more) on its stack

$(B):
	mkdir -p $(B)

clean:
	rm -rf $(B)

.PHONY: all test clean

# ---- iOS: the engine as a static library for the Henge app (ios/) ----
# make ios-lib -> build/ios/libhengevm.a. Networking links the arm64 iOS builds
# of libslirp and glib from Husk's sysroot (scripts there make them); see ios/README.md.
IOS_SDK = $(shell xcrun --sdk iphoneos --show-sdk-path)
IOS_CC = xcrun --sdk iphoneos clang -arch arm64 -miphoneos-version-min=17.0 -isysroot $(IOS_SDK)
# ios/deps/include/slirp first when it holds libslirp's headers (they are all the engine takes from there).
IOS_DEPS ?= $(if $(wildcard ios/deps/include/slirp/libslirp.h),$(CURDIR)/ios/deps,$(HOME)/Documents/Coding/Husk/build/ios-arm64/sysroot)
IOS_CFLAGS = -std=c11 -Wall -Wextra -O2 -g -Icore -Ihost -Idevices -I$(IOS_DEPS)/include/slirp
IB = build/ios
IOS_SRC = $(wildcard core/*.c) host/prof_ios.c host/jit_region.c host/disk.c host/vm.c host/snapshot.c host/dt_fixup.c host/legacy_vmm.c host/legacy_vmm_policy.c host/net_slirp.c host/net_filter.c host/dns_proxy.c host/share.c host/share_apps.c host/share_focus.c host/share_windows.c host/vm_resources.c host/audio_mac.c host/hvsparse.c host/usb_host.c host/web_ui_auth.c host/worker_ipc.c \
          $(filter-out devices/pvg_mac.m,$(wildcard devices/*.c))
IOS_OBJ = $(patsubst %.c,$(IB)/%.o,$(IOS_SRC)) $(IB)/host/enter.o $(IB)/devices/pvg_metal.o

$(IB)/core/mmu.o: core/mmu.c core/*.h host/*.h devices/*.h
	@mkdir -p $(dir $@)
	$(IOS_CC) $(IOS_CFLAGS) -mgeneral-regs-only -c $< -o $@
$(IB)/%.o: %.c core/*.h host/*.h devices/*.h
	@mkdir -p $(dir $@)
	$(IOS_CC) $(IOS_CFLAGS) -c $< -o $@
$(IB)/devices/pvg_metal.o: devices/pvg_metal.m devices/*.h core/*.h host/*.h
	@mkdir -p $(dir $@)
	$(IOS_CC) $(IOS_CFLAGS) -fobjc-arc -Wno-unused-parameter -Wno-deprecated-declarations -c $< -o $@
$(IB)/host/enter.o: host/enter.S
	@mkdir -p $(dir $@)
	$(IOS_CC) -c $< -o $@
$(IB)/libhengevm.a: $(IOS_OBJ)
	rm -f $@
	xcrun --sdk iphoneos libtool -static -o $@ $(IOS_OBJ)
# The translation layer (tl/) for the app's experimental Mac apps: its loader and disk-image reader, not the toy AppKit.
TL_SRC = tl/loader/tl_loader.c tl/loader/tl_bundle.m tl/loader/tl_stubs.m tl/loader/tl_tlv.S tl/dmg/udif.c tl/dmg/volume.c tl/dmg/hfsplus.c tl/dmg/apfs.c tl/dmg/appinfo.c tl/dmg/tl_policy.c tl/dmg/zip_import.c
TL_IOS_OBJ = $(patsubst %,$(IB)/%.o,$(TL_SRC))
# Henge's AppKit, for Mac apps with windows, and the table of its C symbols (made from these objects).
TL_SHIM = $(wildcard tl/shim/appkit/*.m)
TL_SHIM_IOS_OBJ = $(patsubst %,$(IB)/%.o,$(TL_SHIM))
$(IB)/tl/%.o: tl/% tl/loader/*.h tl/dmg/*.h tl/shim/appkit/*.h
	@mkdir -p $(dir $@)
	$(IOS_CC) -O2 -g -Wall -Wno-unused-parameter -fblocks $(if $(filter %.m,$<),-fobjc-arc) -c $< -o $@
$(IB)/tl/shim/hk_symbols.c: $(TL_SHIM_IOS_OBJ) tl/shim/tools/hk_symbols.sh
	@mkdir -p $(dir $@)
	tl/shim/tools/hk_symbols.sh $@ $(TL_SHIM_IOS_OBJ)
$(IB)/tl/shim/hk_symbols.o: $(IB)/tl/shim/hk_symbols.c
	$(IOS_CC) -c $< -o $@
$(IB)/libhengetl.a: $(TL_IOS_OBJ) $(TL_SHIM_IOS_OBJ) $(IB)/tl/shim/hk_symbols.o
	rm -f $@
	xcrun --sdk iphoneos libtool -static -o $@ $(TL_IOS_OBJ) $(TL_SHIM_IOS_OBJ) $(IB)/tl/shim/hk_symbols.o
ios-lib: $(IB)/libhengevm.a $(IB)/libhengetl.a
.PHONY: ios-lib

# The app's glue to it (ios/Henge/Native/henge-tl.c) on the Mac: import a disk image, describe what it holds, run a program.
$(B)/test_tl_glue: tests/test_tl_glue.c ios/Henge/Native/henge-tl.c $(TL_SRC) host/jit_region.c | $(B)
	$(CC) $(CFLAGS) -fblocks -Iios/Henge/Native tests/test_tl_glue.c ios/Henge/Native/henge-tl.c $(filter-out %.m,$(TL_SRC)) host/jit_region.c \
	  -x objective-c -fobjc-arc tl/loader/tl_bundle.m tl/loader/tl_stubs.m -framework Foundation -lz -lbz2 -lcompression -o $@
# The glue for Mac apps with windows (ios/Henge/Native/henge-tl-app.m) on the Mac, against Henge's AppKit as tl/
# builds it: test_tl_app APP SNAPDIR [SECONDS] runs the app and draws its windows to PNG files.
$(B)/test_tl_app: tests/test_tl_app.m ios/Henge/Native/henge-tl-app.m ios/Henge/Native/henge-tl.c $(TL_SRC) host/jit_region.c tl/shim/appkit/*.m tl/shim/appkit/*.h | $(B)
	$(MAKE) -C tl build/tlios
	$(CC) $(CFLAGS) -fblocks -Iios/Henge/Native tests/test_tl_app.m -x objective-c -fobjc-arc ios/Henge/Native/henge-tl-app.m -x none \
	  ios/Henge/Native/henge-tl.c $(filter-out %.m,$(TL_SRC)) host/jit_region.c -x objective-c -fobjc-arc tl/loader/tl_bundle.m tl/loader/tl_stubs.m -x none \
	  tl/build/shim/*.o tl/build/shim/hk_symbols.c -framework Foundation -framework QuartzCore -framework Metal -framework CoreGraphics \
	  -framework CoreText -framework ImageIO -framework IOSurface -framework CoreVideo -framework UniformTypeIdentifiers \
	  -lz -lbz2 -lcompression -o $@
# Sample Mac programs for the app's Mac apps screen, as a disk image (read by the same import path as anyone's).
$(B)/tl-samples.dmg: tests/tl/exit3.c tl/tests/hello.c tl/tests/fnd.m tl/tests/swifty.swift tl/tests/cxx.cpp tl/tests/fw.m tl/tests/fwapp.m | $(B)
	make -C tl build/hello build/fnd build/swifty build/cxx build/FW.app/Contents/MacOS/fwapp
	rm -rf $(B)/tl-samples $@ && mkdir -p $(B)/tl-samples
	cp tl/build/hello "$(B)/tl-samples/Hello (C)"
	cp tl/build/fnd "$(B)/tl-samples/Foundation sample"
	cp tl/build/swifty "$(B)/tl-samples/Swift sample"
	cp tl/build/cxx "$(B)/tl-samples/C++ sample"
	ditto tl/build/FW.app "$(B)/tl-samples/Framework sample.app"
	hdiutil create -quiet -srcfolder $(B)/tl-samples -volname "Henge Samples" -fs HFS+ -format UDZO $@
	xattr -c $@ # codesign refuses an app holding a file with Finder information

$(B)/tl-exit3: tests/tl/exit3.c | $(B)
	$(CC) -target arm64-apple-macos13 -O1 $< -o $@
test-tl-glue: $(B)/test_tl_glue $(B)/tl-exit3
	make -C tl all test-dmg >/dev/null
	$(B)/test_tl_glue
	$(B)/test_tl_glue exit3
.PHONY: test-tl-glue

# The restore stack, built from the same sources and with the same stand-ins as iOS.
$(B)/mac-restore/libhengerestore.a: tools/build_ios_restore.sh host/libusb_shim.c host/install.c host/curl_shim.m $(wildcard third_party/*/src/*.c) $(wildcard third_party/libirecovery/src/*.c)
	nice -n 10 tools/build_ios_restore.sh mac

# The installer: libirecovery, usbmuxd and idevicerestore (third_party, vendored
# sources) linked against host/libusb_shim.c, so they restore the virtual Mac
# through its USB port the way Virtualization.framework's installer does.
# Mac build: the libraries they need come from Homebrew (libimobiledevice,
# libtatsu, libplist, libzip).
$(RB)/libirecovery/%.o: third_party/libirecovery/%.c
	@mkdir -p $(dir $@)
	$(CC) $(RESTORE_CFLAGS) -DPACKAGE_VERSION='"1.3.1-henge"' -c $< -o $@
$(RB)/usbmuxd/%.o: third_party/usbmuxd/%.c
	@mkdir -p $(dir $@)
	$(CC) $(RESTORE_CFLAGS) -DPACKAGE_NAME='"usbmuxd"' -DPACKAGE_VERSION='"1.1.1-henge"' -Dmain=usbmuxd_main -Dlog_level=usbmuxd_log_level -c $< -o $@
$(RB)/idevicerestore/%.o: third_party/idevicerestore/%.c
	@mkdir -p $(dir $@)
	$(CC) $(RESTORE_CFLAGS) -Ithird_party/idevicerestore/src -DIDEVICERESTORE_NOMAIN -DPACKAGE_NAME='"idevicerestore"' -DPACKAGE_VERSION='"1.0.0-henge"' -c $< -o $@
$(B)/libusb_shim.o: host/libusb_shim.c host/*.h devices/*.h | $(B)
	$(CC) $(CFLAGS) -Ithird_party -c $< -o $@
$(B)/install.o: host/install.c host/*.h devices/*.h | $(B)
	$(CC) $(CFLAGS) $(RESTORE_CFLAGS) -c $< -o $@
restore-objs: $(RESTORE_OBJ)
.PHONY: restore-objs

# Session-owned display routing, independent of JIT, Metal and a connected monitor.
$(B)/test_display_targets: ios/Henge/DisplayTargetSelection.swift tests/test_display_targets.swift | $(B)
	xcrun --sdk macosx swiftc $^ -o $@

# The router's hand-off to the engine, with the engine call recorded instead of made.
$(B)/test_display_router: ios/Henge/DisplayRouter.swift ios/Henge/DisplayTargetSelection.swift tests/test_display_router.swift tests/display_engine_stub.h | $(B)
	xcrun --sdk macosx swiftc -import-objc-header tests/display_engine_stub.h $(filter %.swift,$^) -o $@

# Which external screen shows the Mac before iOS 27, for any order of session and plug events.
$(B)/test_external_screen_plan: ios/Henge/ExternalScreenPlan.swift tests/test_external_screen_plan.swift | $(B)
	xcrun --sdk macosx swiftc $^ -o $@

# The glue: fake screens and a real router, to check what each screen is told and what the engine draws.
$(B)/test_legacy_external_display: ios/Henge/LegacyExternalDisplay.swift ios/Henge/ExternalScreenPlan.swift ios/Henge/MacPresentation.swift ios/Henge/DisplayRouter.swift ios/Henge/DisplayTargetSelection.swift tests/test_legacy_external_display.swift tests/display_engine_stub.h | $(B)
	xcrun --sdk macosx swiftc -import-objc-header tests/display_engine_stub.h $(filter %.swift,$^) -o $@

# Info.plist must declare the external display scene role with ExternalDisplaySceneDelegate, or iOS 17-26 never offer the display.
$(B)/test_scene_manifest: tests/test_scene_manifest.swift | $(B)
	xcrun --sdk macosx swiftc -parse-as-library $^ -o $@

test-display-routing: $(B)/test_display_targets $(B)/test_display_router $(B)/test_external_screen_plan $(B)/test_legacy_external_display $(B)/test_scene_manifest
	$(B)/test_display_targets
	$(B)/test_display_router
	$(B)/test_external_screen_plan
	$(B)/test_legacy_external_display
	$(B)/test_scene_manifest ios/Henge/Info.plist ios/Henge/ExternalDisplaySceneDelegate.swift
.PHONY: test-display-routing

# What the JIT setup tells the user and when it retries by itself, for each kind of network path and helper error.
$(B)/test_jit_advice: ios/Henge/JIT/JITNetworkAdvice.swift tests/test_jit_advice.swift | $(B)
	xcrun --sdk macosx swiftc $^ -o $@

test-jit-advice: $(B)/test_jit_advice
	$(B)/test_jit_advice
.PHONY: test-jit-advice

# henge-jit.js (StikDebug / built-in helper) against a scripted debugserver (JavaScriptCore).
JSC = /System/Library/Frameworks/JavaScriptCore.framework/Versions/Current/Helpers/jsc

test-jit-script:
	$(JSC) tests/test_jit_script.js
.PHONY: test-jit-script

# The host identity table and the icon-snapping for the guest's About This Mac.
$(B)/test_device_identity: ios/Henge/DeviceIdentity.swift tests/test_device_identity.swift | $(B)
	xcrun --sdk macosx swiftc $^ -o $@

test-identity: $(B)/test_device_identity
	$(B)/test_device_identity
.PHONY: test-identity

# Pure logic tests for iPad windowing, focus shortcuts, auto keyboard policy, and share focus parsing.
$(B)/test_session_layout: ios/Henge/SessionLayout.swift tests/test_session_layout.swift | $(B)
	xcrun --sdk macosx swiftc $^ -o $@

$(B)/test_auto_keyboard_policy: ios/Henge/AutoKeyboardPolicy.swift tests/test_auto_keyboard_policy.swift | $(B)
	xcrun --sdk macosx swiftc $^ -o $@

$(B)/test_focus_shortcut: ios/Henge/FocusShortcut.swift tests/test_focus_shortcut.swift | $(B)
	xcrun --sdk macosx swiftc $^ -o $@

$(B)/test_windowed_pointer: ios/Henge/WindowedPointer.swift tests/test_windowed_pointer.swift | $(B)
	xcrun --sdk macosx swiftc $^ -o $@

test-usability: $(B)/test_share_focus $(B)/test_session_layout $(B)/test_auto_keyboard_policy $(B)/test_focus_shortcut $(B)/test_windowed_pointer
	$(B)/test_share_focus
	$(B)/test_session_layout
	$(B)/test_auto_keyboard_policy
	$(B)/test_focus_shortcut
	$(B)/test_windowed_pointer
.PHONY: test-usability

# What one replay submit costs, with no guest: hand-built execs, timed. Needs a
# GPU, so not in `make test` (as test_pvg_lifecycle is not).
$(B)/test_pvg_replay_cost: tests/test_pvg_replay_cost.m $(ENGINE) $(DEV)
	$(CC) $(CFLAGS) -fobjc-arc $^ $(METAL_LIBS) -o $@

# The Metal library reader, on crafted libraries.
$(B)/test_metallib_bounds: tests/test_metallib_bounds.c devices/metallib.c devices/metallib.h | $(B)
	$(CC) $(CFLAGS) tests/test_metallib_bounds.c devices/metallib.c -o $@

# The graphics device's checks on what the guest sends. These need a GPU or a Mac's screen,
# or belong with those that do, so not in `make test`.
# pvg_metal.m is part of this test, over a stand-in for the device below it.
$(B)/test_graphics_bounds: tests/test_graphics_bounds.m tests/fuzz_pipelines.m tests/fuzz_pipelines.h devices/pvg_metal.m $(B)/metallib.o $(B)/pvg_hash.o devices/*.h core/*.h host/*.h | $(B)
	$(CC) $(CFLAGS) -fobjc-arc -Wno-unused-parameter -Wno-deprecated-declarations tests/test_graphics_bounds.m tests/fuzz_pipelines.m $(B)/metallib.o $(B)/pvg_hash.o $(METAL_LIBS) -o $@
# pvg_lite.c is part of this test, over a stand-in for its Metal side.
$(B)/test_graphics_rings: tests/test_graphics_rings.c devices/pvg_lite.c $(ENGINE) $(B)/gicv3.o devices/*.h core/*.h host/*.h | $(B)
	$(CC) $(CFLAGS) tests/test_graphics_rings.c $(ENGINE) $(B)/gicv3.o -framework CoreFoundation -o $@
# pvg_mac.m is part of this test, built as pvg_mac.o is.
$(B)/test_mac_screenshot: tests/test_mac_screenshot.m devices/pvg_mac.m $(ENGINE) $(DEV) devices/*.h core/*.h host/*.h | $(B)
	$(CC) -fobjc-arc -O2 -g -Wall -Wno-nullability-completeness -mmacosx-version-min=15.2 -Icore -Ihost -Idevices -c tests/test_mac_screenshot.m -o $@.o
	$(CC) $@.o $(ENGINE) $(DEV) $(METAL_LIBS) \
	  -framework AppKit -framework ParavirtualizedGraphics -o $@

# The shared folder's server over its Unix socket. A quiet connection is dropped sooner here than in the app.
SHARE_TEST_FLAGS = -std=gnu11 -D_GNU_SOURCE -DHV_SHARE_QUIET_SECONDS=5 -DHV_SHARE_DRIP_SECONDS=3 -DHV_SHARE_DRIP_BYTES=32
ifneq ($(shell uname -s),Darwin)
SHARE_TEST_EXTRA = host/share_linux_stubs.c
endif

$(B)/test_share_bounds: tests/test_share_bounds.c host/share.c host/share.h host/share_focus.c host/share_focus.h host/share_windows.c host/share_windows.h $(SHARE_TEST_EXTRA) $(wildcard devices/*.h core/*.h) | $(B)
	$(CC) $(CFLAGS) $(SHARE_TEST_FLAGS) tests/test_share_bounds.c host/share.c host/share_focus.c host/share_windows.c $(SHARE_TEST_EXTRA) -lpthread -o $@

test-share-bounds-asan: tests/test_share_bounds.c host/share.c host/share_focus.c host/share_focus.h host/share_windows.c host/share_windows.h $(SHARE_TEST_EXTRA) | $(B)
	gcc -std=c11 -Wall -Wextra -g -fsanitize=address,undefined -pthread -Ihost -Icore -Idevices $(SHARE_TEST_FLAGS) \
		tests/test_share_bounds.c host/share.c host/share_focus.c host/share_windows.c $(SHARE_TEST_EXTRA) -o $(B)/test_share_bounds_asan
	$(B)/test_share_bounds_asan
.PHONY: test-share-bounds-asan

$(B)/test_share_windows: tests/test_share_windows.c host/share.c host/share.h host/share_focus.c host/share_focus.h host/share_windows.c host/share_windows.h $(SHARE_TEST_EXTRA) $(wildcard devices/*.h core/*.h) | $(B)
	$(CC) $(CFLAGS) $(SHARE_TEST_FLAGS) tests/test_share_windows.c host/share.c host/share_focus.c host/share_windows.c $(SHARE_TEST_EXTRA) -lpthread -o $@

test-share-windows-asan: tests/test_share_windows.c host/share.c host/share_focus.c host/share_focus.h host/share_windows.c host/share_windows.h $(SHARE_TEST_EXTRA) | $(B)
	gcc -std=c11 -Wall -Wextra -g -fsanitize=address,undefined -pthread -Ihost -Icore -Idevices $(SHARE_TEST_FLAGS) \
		tests/test_share_windows.c host/share.c host/share_focus.c host/share_windows.c $(SHARE_TEST_EXTRA) -o $(B)/test_share_windows_asan
	$(B)/test_share_windows_asan
.PHONY: test-share-windows-asan
# The restore libraries, on replies a guest might give.
$(B)/test_restore_bounds: tests/test_restore_bounds.c $(B)/mac-restore/libhengerestore.a host/usb_host.h devices/virtio_usb.h | $(B)
	$(CC) $(CFLAGS) -DHAVE_MBEDTLS $(addprefix -isystem third_party/,. mbedtls/include restore_config curl_include libplist/include libimobiledevice-glue/include libusbmuxd/include libimobiledevice/include libimobiledevice libirecovery/include libtatsu/include) \
	  tests/test_restore_bounds.c $(B)/mac-restore/libhengerestore.a -lz -framework Foundation -framework CFNetwork -framework Security -framework SystemConfiguration -o $@
# The libusb stand-in, over a USB port whose guest the test plays.
$(B)/test_libusb_bounds: tests/test_libusb_bounds.c $(ENGINE) $(DEV) $(B)/libusb_shim.o $(B)/usb_host.o
	$(CC) $(CFLAGS) -Ithird_party $^ $(METAL_LIBS) -o $@
# The DNS proxy, on packets whose lengths do not agree.
$(B)/test_dns_bounds: tests/test_dns_bounds.c $(ENGINE) $(DEV) $(B)/dns_proxy.o
	$(CC) $(CFLAGS) $^ $(METAL_LIBS) -o $@
