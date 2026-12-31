#!/bin/sh
# Troubleshooting utility for the ROCm multi-GPU KFD aperture filter, run without rebuilding the artifact.
#
# Everything except the `holdfast run` invocation and `base64` runs INSIDE the profile sandbox in /tmp:
# it compiles a debug copy of libhf_rocm_gpu_filter.so, preloads it in place of the artifact shim, prints
# the KFD topology / render-node / aperture filtering decisions, and runs the HSA/HIP smoke test.
# It does not write to the host filesystem or touch the artifact/cache. Exit 0 means hsa_init, hipInit
# and hipGetDeviceCount succeeded with at least one GPU.
#
# Usage: scripts/rocm-gpu-filter-check.sh [PROFILE]
set -eu
profile=${1:-pyroclast-mistral5}

payload=$(cat <<'PAYLOAD' | base64 | tr -d '\n'
cat > /tmp/hf_gpu_filter_dbg.c <<'EOF'
#define _GNU_SOURCE
#include <dirent.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>
struct ap {
    uint64_t lds_base, lds_limit, scratch_base, scratch_limit, gpuvm_base, gpuvm_limit;
    uint32_t gpu_id, pad;
};
struct newargs {
    uint64_t ptr;
    uint32_t n, pad;
};
struct oldargs {
    struct ap a[7];
    uint32_t n, pad;
};
#define IOC(dir, type, nr, size) \
    ((unsigned)(((unsigned)(dir) << 30) | ((unsigned)(size) << 16) | ((unsigned)(type) << 8) | (unsigned)(nr)))
#define GET_OLD IOC(2, 0x4b, 0x06, sizeof(struct oldargs))
#define GET_NEW IOC(3, 0x4b, 0x14, sizeof(struct newargs))
static int exposed(uint32_t gpu_id) {
    DIR *d = opendir("/sys/devices/virtual/kfd/kfd/topology/nodes");
    if (!d) { fprintf(stderr, "[hf-dbg] opendir failed\n"); return 1; }
    int found = 0, ok = 1;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] < 0x30 || e->d_name[0] > 0x39) continue;
        char path[512];
        snprintf(path, sizeof path, "/sys/devices/virtual/kfd/kfd/topology/nodes/%s/gpu_id", e->d_name);
        FILE *f = fopen(path, "r");
        unsigned gid = 0;
        if (!f) continue;
        int got = fscanf(f, "%u", &gid) == 1;
        fclose(f);
        if (!got) { fprintf(stderr, "[hf-dbg] node %s gpu_id unreadable\n", e->d_name); continue; }
        fprintf(stderr, "[hf-dbg] node %s gpu_id=0x%x\n", e->d_name, gid);
        if (gid != gpu_id) continue;
        found = 1;
        ok = 0;
        snprintf(path, sizeof path, "/sys/devices/virtual/kfd/kfd/topology/nodes/%s/properties", e->d_name);
        f = fopen(path, "r");
        if (f) {
            char line[256];
            unsigned minor = 0;
            while (fgets(line, sizeof line, f))
                if (sscanf(line, "drm_render_minor %u", &minor) == 1) break;
            fclose(f);
            if (minor) {
                char dev[64];
                snprintf(dev, sizeof dev, "/dev/dri/renderD%u", minor);
                ok = access(dev, R_OK | W_OK) == 0;
                fprintf(stderr, "[hf-dbg] node %s minor=%u %s %s\n", e->d_name, minor, dev, ok ? "present" : "absent");
            } else fprintf(stderr, "[hf-dbg] node %s no minor\n", e->d_name);
        }
        break;
    }
    closedir(d);
    if (!found) fprintf(stderr, "[hf-dbg] gpu 0x%x not in topology, keeping\n", gpu_id);
    fprintf(stderr, "[hf-dbg] gpu 0x%x exposed=%d\n", gpu_id, found ? ok : 1);
    return found ? ok : 1;
}
static void filt(struct ap *a, uint32_t *n) {
    uint32_t out = 0;
    for (uint32_t i = 0; i < *n; i++)
        if (exposed(a[i].gpu_id)) { if (out != i) a[out] = a[i]; out++; }
    fprintf(stderr, "[hf-dbg] filtered %u -> %u\n", *n, out);
    *n = out;
}
int ioctl(int fd, unsigned long req, ...) {
    va_list ap;
    va_start(ap, req);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    long r = syscall(SYS_ioctl, fd, req, (unsigned long)arg);
    if (req == GET_NEW || req == GET_OLD)
        fprintf(stderr, "[hf-dbg] ioctl req=0x%lx r=%ld arg=%p\n", req, r, arg);
    if (r == 0 && arg && req == GET_NEW) {
        struct newargs *a = arg;
        fprintf(stderr, "[hf-dbg] NEW ptr=0x%llx n=%u\n", (unsigned long long)a->ptr, a->n);
        if (a->ptr && a->n > 0) filt((struct ap *)(uintptr_t)a->ptr, &a->n);
    } else if (r == 0 && arg && req == GET_OLD) {
        struct oldargs *a = arg;
        fprintf(stderr, "[hf-dbg] OLD n=%u\n", a->n);
        if (a->n > 7) a->n = 7;
        filt(a->a, &a->n);
    }
    return (int)r;
}
EOF
gcc -shared -fPIC -O2 -Wall -Wextra -Werror -o /tmp/hf_gpu_filter_dbg.so /tmp/hf_gpu_filter_dbg.c || exit 1
LD_PRELOAD=/tmp/hf_gpu_filter_dbg.so python3 - <<'PY'
import ctypes
hsa = ctypes.CDLL("/artifacts/pyroclast/rocm/lib/libhsa-runtime64.so.1")
hsa_rc = hsa.hsa_init()
print("hsa_init =", hsa_rc, flush=True)
hip = ctypes.CDLL("/artifacts/pyroclast/rocm/lib/libamdhip64.so.7")
n = ctypes.c_int(-1)
hip_rc = hip.hipInit(0)
print("hipInit =", hip_rc, flush=True)
count_rc = hip.hipGetDeviceCount(ctypes.byref(n))
print("hipGetDeviceCount =", count_rc, "count =", n.value, flush=True)
raise SystemExit(0 if hsa_rc == 0 and hip_rc == 0 and count_rc == 0 and n.value >= 1 else 1)
PY
PAYLOAD
)

exec holdfast run "$profile" -- sh -c "echo '$payload' | base64 -d | sh"
