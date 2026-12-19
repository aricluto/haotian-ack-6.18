# MHI host module for ACK 6.18

Vendored from kernel-6.18/drivers/bus/mhi (host/*.c, host/internal.h,
host/trace.h, common.h) so the upstream MHI host can be built as an
external module while CONFIG_MHI_BUS is unset in the Option A GKI config.
