KERNEL_SRC ?= /lib/modules/$(shell uname -r)/build

M ?= $(shell pwd)
NFC_ROOT ?= $(if $(filter /%,$(M)),$(M),$(KERNEL_SRC)/$(M))
KBUILD_OPTIONS += NFC_ROOT=$(NFC_ROOT)
SECUREMSM_SYMVERS := $(wildcard $(if $(O),$(O)/$(M),$(NFC_ROOT))/../../../qcom/opensource/securemsm-kernel/Module.symvers)
ifneq ($(SECUREMSM_SYMVERS),)
KBUILD_OPTIONS += KBUILD_EXTRA_SYMBOLS=$(SECUREMSM_SYMVERS)
endif

all:
	$(MAKE) -C $(KERNEL_SRC) M=$(M) modules $(KBUILD_OPTIONS)

modules_install:
	$(MAKE) INSTALL_MOD_STRIP=1 -C $(KERNEL_SRC) M=$(M) modules_install

clean:
	$(MAKE) -C $(KERNEL_SRC) M=$(M) clean
