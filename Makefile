#      This file is part of the KoraOS project.
#  Copyright (C) 2015  <Fabien Bavent>
#
#  This program is free software: you can redistribute it and/or modify
#  it under the terms of the GNU Affero General Public License as
#  published by the Free Software Foundation, either version 3 of the
#  License, or (at your option) any later version.
#
#  This program is distributed in the hope that it will be useful,
#  but WITHOUT ANY WARRANTY; without even the implied warranty of
#  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
#  GNU Affero General Public License for more details.
#
#  You should have received a copy of the GNU Affero General Public License
#  along with this program.  If not, see <http://www.gnu.org/licenses/>.
# -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-
topdir ?= $(shell readlink -f $(dir $(word 1,$(MAKEFILE_LIST))))
gendir ?= $(shell pwd)

include $(topdir)/make/global.mk
ASM_EXT := asm
srcdir = $(topdir)/src
arcdir = $(topdir)/arch/$(target_arch)
kname = kora-$(target_arch).krn

all: kernel drivers #libs bins

kernel: $(bindir)/$(kname)

initrd: $(prefix)/boot/bootrd.tar

bootstrap:$(bindir)/bootstrap

include $(topdir)/make/build.mk
include $(topdir)/make/drivers.mk

# -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-
# Setup compile flags
CFLAGS ?= -Wall -Wextra -Wno-unused-parameter -ggdb -Wno-address-of-packed-member
CFLAGS_inc  = -I$(topdir)/include
CFLAGS_inc += -I$(topdir)/arch/$(target_arch)/include
# macOS has no <threads.h>
ifneq ($(findstring darwin,$(target_os)),)
ADD_C11 ?= y
endif
ifeq ($(ADD_C11),y)
CFLAGS_inc += -I$(topdir)/tests/c11
endif

CFLAGS_def  = -D_DATE_=\"'$(DATE)'\" -D_OSNAME_=\"'$(LINUX)'\"
CFLAGS_def += -D_GITH_=\"'$(GIT)'\" -D_VTAG_=\"'$(VERSION)'\"
LFLAGS_def +=

# -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-
# Rule to build the kernel
CFLAGS_kr += $(CFLAGS)
CFLAGS_kr += -ffreestanding $(CFLAGS_inc) $(CFLAGS_def)

ifeq ($(target_os),kora)
CFLAGS_kr += -DKORA_KRN -D__NO_SYSCALL -nostdinc -Iinclude/cc
else
# CFLAGS_kr += -lpthread
ifeq ($(NOCOV),)
CFLAGS_def += --coverage -fprofile-arcs -ftest-coverage
LFLAGS_def += --coverage
endif
ifeq ($(USE_ATOMIC),y)
CFLAGS_def += -latomic
endif
endif


SRCS_kr += $(wildcard $(srcdir)/stdc/*.c)
SRCS_kr += $(wildcard $(srcdir)/vfs/*.c)
SRCS_kr += $(wildcard $(srcdir)/mem/*.c)
SRCS_kr += $(wildcard $(srcdir)/tasks/*.c)
SRCS_kr += $(wildcard $(srcdir)/core/*.c)
SRCS_kr += $(wildcard $(srcdir)/net/*.c)
# SRCS_kr += $(wildcard $(srcdir)/snd/*.c)
# SRCS_kr += $(wildcard $(srcdir)/net/ip4/*.c)
SRCS_kr += $(wildcard $(arcdir)/boot/*.$(ASM_EXT))
SRCS_kr += $(wildcard $(arcdir)/boot/*.c)
SRCS_kr += $(wildcard $(arcdir)/*.$(ASM_EXT))
SRCS_kr += $(wildcard $(arcdir)/*.c)

SRCS_bs += $(srcdir)/stdc/string.c
# SRCS_bs += $(srcdir)/stdc/string.c
# SRCS_bs += $(srcdir)/core/common.c
SRCS_bs += $(srcdir)/core/irq.c
# SRCS_bs += $(srcdir)/mem/pages.c -- Not page-fault!?
SRCS_bs += $(wildcard $(arcdir)/boot/*.$(ASM_EXT))
SRCS_bs += $(wildcard $(arcdir)/boot/*.c)
SRCS_bs += $(topdir)/tests/bootstrap.c

include $(topdir)/arch/$(target_arch)/make.mk

$(eval $(call comp_source,kr,CFLAGS_kr))
$(bindir)/$(kname): $(call fn_objs,SRCS_kr,kr)
	$(S) mkdir -p $(dir $@)
	$(Q) echo "    LD  "$@
	$(V) $(CC) -T $(arcdir)/kernel.ld -o $@ $^ -nostdlib -lgcc

$(bindir)/bootstrap: $(call fn_objs,SRCS_bs,kr)
	$(S) mkdir -p $(dir $@)
	$(Q) echo "    LD  "$@
	$(V) $(CC) -T $(arcdir)/kernel.ld -o $@ $^ -nostdlib -lgcc

# -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-
# Build drivers

CFLAGS_dr += $(CFLAGS) -DKORA_KMOD -nostdinc -Iinclude/cc
CFLAGS_dr += -ffreestanding -fPIC $(CFLAGS_inc) $(CFLAGS_def)

LFLAGS_dr += -nostdlib $(LFLAGS_def)

DRV  = fs/vfat fs/isofs fs/ext2
DRV += pc/ata pc/e1000 pc/ps2 pc/vga
DRV += misc/vbox net/ip4
# DRV += pc/ac97 pc/sb16

include $(foreach dir,$(DRV),$(topdir)/drivers/$(dir)/Makefile)

# -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-
# Build tests
include $(topdir)/make/check.mk

# Run the scenarios tests/*.sh with the cli-* programs, under valgrind when it's
# available. Use `make check TESTS="fs_ext2 net_ip0"` to run only some of those.
CLIS = cli-mem cli-net cli-tsk cli-vfs

check: check-cli

check-cli: $(patsubst %,$(bindir)/%,$(CLIS))
	$(V) $(topdir)/scripts/check.sh -b $(bindir) -o $(gendir)/build/check \
		-m $(CHECK_MODE) $(TESTS)

.PHONY: check-cli


# -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-
# Build cli-*

CFLAGS_cli += $(CFLAGS) -fPIC $(CFLAGS_inc) $(CFLAGS_def)
LFLAGS_cli += -lpthread $(LFLAGS_def)

SRC_kcore += $(topdir)/src/stdc/bbtree.c
SRC_kcore += $(topdir)/src/stdc/debug.c
SRC_kcore += $(topdir)/src/stdc/hmap.c
SRC_kcore += $(topdir)/src/stdc/sem.c
SRC_kcore += $(topdir)/src/stdc/bits.c
SRC_kcore += $(topdir)/tests/cli.c
# ifneq ($(ADD_C11),y)
# SRC_kcore += $(topdir)/tests/threads.c
# endif
SRC_kcore += $(topdir)/tests/stub/stub_common.c
SRC_kcore += $(topdir)/tests/stub/stub_irq.c

CFLAGS_cli += -D_EMBEDED_FS
# Each object comes with the list of its headers, to be rebuilt when they change
CFLAGS_cli += -MMD -MP -MF $$(@:.o=.dep)

SRC_climem += $(wildcard $(topdir)/src/mem/*.c)
SRC_climem += $(wildcard $(topdir)/tests/mem/*.c)
SRC_climem += $(topdir)/tests/stub/stub_kmap.c
SRC_climem += $(topdir)/tests/stub/stub_localfiles.c
SRC_climem += $(SRC_kcore)

SRC_clinet += $(wildcard $(topdir)/drivers/net/ip4/*.c)
SRC_clinet += $(wildcard $(topdir)/src/net/*.c)
SRC_clinet += $(wildcard $(topdir)/tests/net/*.c)
SRC_clinet += $(topdir)/tests/stub/stub_task.c
SRC_clinet += $(SRC_kcore)

SRC_clisnd += $(wildcard $(topdir)/src/snd/*.c)
SRC_clisnd += $(wildcard $(topdir)/tests/snd/*.c)
SRC_clisnd += $(topdir)/tests/stub/stub_kmap.c
SRC_clisnd += $(SRC_kcore)

SRC_clitsk += $(wildcard $(topdir)/src/tasks/*.c)
SRC_clitsk += $(wildcard $(topdir)/tests/tasks/*.c)
SRC_clitsk += $(SRC_kcore)

SRC_clivfs += $(wildcard $(topdir)/drivers/fs/ext2/*.c)
SRC_clivfs += $(wildcard $(topdir)/drivers/fs/vfat/*.c)
SRC_clivfs += $(wildcard $(topdir)/drivers/fs/isofs/*.c)
SRC_clivfs += $(wildcard $(topdir)/src/vfs/*.c)
SRC_clivfs += $(wildcard $(topdir)/tests/vfs/*.c)
SRC_clivfs += $(topdir)/tests/stub/stub_kmap.c
SRC_clivfs += $(SRC_kcore)


$(eval $(call comp_source,cli,CFLAGS_cli))
$(eval $(call link_bin,cli-mem,SRC_climem,LFLAGS_cli,cli))
$(eval $(call link_bin,cli-net,SRC_clinet,LFLAGS_cli,cli))
$(eval $(call link_bin,cli-snd,SRC_clisnd,LFLAGS_cli,cli))
$(eval $(call link_bin,cli-tsk,SRC_clitsk,LFLAGS_cli,cli))
$(eval $(call link_bin,cli-vfs,SRC_clivfs,LFLAGS_cli,cli))

SRC_cliall = $(SRC_climem) $(SRC_clinet) $(SRC_clisnd) $(SRC_clitsk) $(SRC_clivfs)
-include $(wildcard $(patsubst $(topdir)/%.c,$(outdir)/cli/%.dep,$(sort $(SRC_cliall))))


# -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-
# -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-

$(prefix)/boot/$(kname): $(bindir)/$(kname)
	$(S) mkdir -p $(dir $@)
	$(Q) echo "    INSTALL "$@
	$(V) $(INSTALL) $< $@

install: $(prefix)/boot/$(kname) initrd $(INSTALL_BINS)

drivers: $(DRVS)

libs: $(LIBS)

bins: $(BINS)

$(prefix)/boot/bootrd.tar: $(INSTALL_DRVS)
	$(Q) echo "    TAR "$@
	$(V) cd $(prefix)/boot/mods && tar cf $@ $(patsubst $(prefix)/boot/mods/%,%,$^)

# -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-

ifeq ($(NODEPS),)
-include $(call fn_deps,SRCS_kr,kr)
-include $(call fn_deps,SRCS_dr,dr)
endif
