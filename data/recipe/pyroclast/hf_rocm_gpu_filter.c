// Compatibility shim for ROCm on a multi-GPU host when holdfast exposes only selected render nodes.
// libhsakmt's SVM setup iterates every KFD process aperture returned by the kernel (including GPUs whose
// /dev/dri/renderD* is not in the sandbox) and fails on the first one it cannot bind. Preload a tiny ioctl
// shim that drops unexposed GPUs from the kernel aperture list, preserving the single-GPU sandbox boundary.
#define _GNU_SOURCE
#include <dirent.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

struct kfd_process_device_apertures {
    uint64_t lds_base, lds_limit, scratch_base, scratch_limit, gpuvm_base, gpuvm_limit;
    uint32_t gpu_id, pad;
};
struct kfd_ioctl_get_process_apertures_new_args {
    uint64_t kfd_process_device_apertures_ptr;
    uint32_t num_of_nodes, pad;
};
struct kfd_ioctl_get_process_apertures_args {
    struct kfd_process_device_apertures process_apertures[7];
    uint32_t num_of_nodes, pad;
};
#define HF_IOC(dir, type, nr, size) \
    ((unsigned)(((unsigned)(dir) << 30) | ((unsigned)(size) << 16) | ((unsigned)(type) << 8) | (unsigned)(nr)))
#define AMDKFD_IOC_GET_PROCESS_APERTURES \
    HF_IOC(2, 0x4b, 0x06, sizeof(struct kfd_ioctl_get_process_apertures_args))
#define AMDKFD_IOC_GET_PROCESS_APERTURES_NEW \
    HF_IOC(3, 0x4b, 0x14, sizeof(struct kfd_ioctl_get_process_apertures_new_args))

static int exposed(uint32_t gpu_id) {
    DIR *d = opendir("/sys/devices/virtual/kfd/kfd/topology/nodes");
    if (!d) return 1;
    int found = 0, ok = 1;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        char path[512];
        snprintf(path, sizeof path, "/sys/devices/virtual/kfd/kfd/topology/nodes/%s/gpu_id", e->d_name);
        FILE *f = fopen(path, "r");
        unsigned gid = 0;
        if (!f) continue;
        int got = fscanf(f, "%u", &gid) == 1;
        fclose(f);
        if (!got || gid != gpu_id) continue;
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
            }
        }
        break;
    }
    closedir(d);
    return found ? ok : 1;
}

static void filter_apertures(struct kfd_process_device_apertures *arr, uint32_t *num) {
    uint32_t n = *num, out = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (exposed(arr[i].gpu_id)) {
            if (out != i) arr[out] = arr[i];
            out++;
        }
    }
    *num = out;
}

int ioctl(int fd, unsigned long req, ...) {
    va_list ap;
    va_start(ap, req);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    long r = syscall(SYS_ioctl, fd, req, (unsigned long)arg);
    if (r == 0 && arg && req == AMDKFD_IOC_GET_PROCESS_APERTURES_NEW) {
        struct kfd_ioctl_get_process_apertures_new_args *a = arg;
        if (a->kfd_process_device_apertures_ptr && a->num_of_nodes > 0) {
            struct kfd_process_device_apertures *arr =
                (struct kfd_process_device_apertures *)(uintptr_t)a->kfd_process_device_apertures_ptr;
            filter_apertures(arr, &a->num_of_nodes);
        }
    } else if (r == 0 && arg && req == AMDKFD_IOC_GET_PROCESS_APERTURES) {
        struct kfd_ioctl_get_process_apertures_args *a = arg;
        if (a->num_of_nodes > 7) a->num_of_nodes = 7;
        filter_apertures(a->process_apertures, &a->num_of_nodes);
    }
    return (int)r;
}
