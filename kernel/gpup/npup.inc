// SPDX-License-Identifier: GPL-2.0-only
/* Experimental Arrow Lake compute partition, Linux 6.12 IVPU UAPI.
 * Trusted clients only. No cross-process or shared BO support. */
#include <linux/module.h>
#include <drm/drm_drv.h>
#include <drm/drm_file.h>
#include <drm/drm_gem.h>
#include <drm/drm_gem_shmem_helper.h>
#include <drm/drm_ioctl.h>
#include <drm/drm_accel.h>
#include <uapi/drm/ivpu_accel.h>

struct npup_session {
	struct dxgdevice d;
	struct d3dkmthandle ctx;
	struct mutex lock;
	struct list_head buffers;
	u64 bytes;
	u32 id, revision;
	int failed;
};
static atomic64_t npup_id = ATOMIC64_INIT(0);
static atomic64_t npup_sessions, npup_bytes, npup_jobs, npup_errors;
static int npup_count(char *buf, const struct kernel_param *kp)
{
	return sysfs_emit(buf, "%lld\n", atomic64_read(kp->arg));
}
static const struct kernel_param_ops npup_counts = {.get = npup_count};
module_param_cb(npu_clients, &npup_counts, &npup_sessions, 0444);
module_param_cb(npu_bytes, &npup_counts, &npup_bytes, 0444);
module_param_cb(npu_inferences, &npup_counts, &npup_jobs, 0444);
module_param_cb(npu_errors, &npup_counts, &npup_errors, 0444);
static void npup_drop_buffers(struct npup_session *s);

static int npup_open(struct drm_device *drm, struct drm_file *file)
{
	struct dxgadapter *a = drm->dev_private;
	struct npup_session *s;
	struct dxgprocess *p;
	u32 ids[7] = {};
	int rc, idx;
	if (!capable(CAP_SYS_ADMIN) || !current->mm || !drm_is_accel_client(file))
		return -EACCES;
	if (!drm_dev_enter(drm, &idx))
		return -ENODEV;
	rc = dxgadapter_acquire_lock_shared(a);
	if (rc)
		goto exit;
	s = kzalloc(sizeof(*s), GFP_KERNEL);
	rc = -ENOMEM;
	if (!s)
		goto unlock;
	p = dxgprocess_create();
	if (!p) {
		kfree(s);
		goto unlock;
	}
	p->gpup_epoch = 1;
	rc = gpup_read(p, a, 31, ids, sizeof(ids));
	if (rc || ids[1] != 0x8086 || ids[2] != 0xad1d) {
		kref_put(&p->process_kref, dxgprocess_release);
		kref_put(&p->process_mem_kref, dxgprocess_mem_release);
		kfree(s);
		rc = -ENODEV;
		goto unlock;
	}
	s->d.adapter = a;
	s->d.process = p;
	s->id = ids[2];
	s->revision = ids[5];
	dev_info_once(drm->dev, "npup: Hyper-V compute adapter %04x:%04x, IVPU 37xx test ABI\n",
		      ids[1], ids[2]);
	mutex_init(&s->lock);
	INIT_LIST_HEAD(&s->buffers);
	kref_get(&a->adapter_kref);
	file->driver_priv = s;
	atomic64_inc(&npup_sessions);
unlock:
	dxgadapter_release_lock_shared(a);
exit:
	drm_dev_exit(idx);
	return rc;
}

static void npup_close(struct drm_device *drm, struct drm_file *file)
{
	struct npup_session *s = file->driver_priv;
	struct dxgprocess *p;
	struct dxgadapter *a;
	if (!s)
		return;
	p = s->d.process;
	a = s->d.adapter;
	npup_drop_buffers(s);
	if (s->ctx.v)
		dxgvmb_send_destroy_context(a, p, s->ctx);
	if (s->d.handle.v)
		dxgvmb_send_destroy_device(a, p, s->d.handle);
	kref_put(&p->process_kref, dxgprocess_release);
	kref_put(&p->process_mem_kref, dxgprocess_mem_release);
	kref_put(&a->adapter_kref, dxgadapter_release);
	atomic64_dec(&npup_sessions);
	kfree(s);
}

static int npup_param(struct drm_device *dev, void *arg, struct drm_file *file)
{
	struct npup_session *s = file->driver_priv;
	struct drm_ivpu_param *q = arg;
	switch (q->param) {
	case DRM_IVPU_PARAM_DEVICE_ID:
		q->value = s->id;
		break;
	case DRM_IVPU_PARAM_DEVICE_REVISION:
		q->value = s->revision;
		break;
	case DRM_IVPU_PARAM_PLATFORM_TYPE:
		q->value = DRM_IVPU_PLATFORM_TYPE_SILICON;
		break;
	case DRM_IVPU_PARAM_NUM_CONTEXTS:
		q->value = 1;
		break;
	case DRM_IVPU_PARAM_CONTEXT_ID:
		q->value = s->d.process->host_handle.v;
		break;
	case DRM_IVPU_PARAM_UNIQUE_INFERENCE_ID:
		q->value = atomic64_inc_return(&npup_id);
		break;
	case DRM_IVPU_PARAM_TILE_CONFIG:
	case DRM_IVPU_PARAM_CORE_CLOCK_RATE:
	case DRM_IVPU_PARAM_CAPABILITIES:
		q->value = 0;
		break;
	case DRM_IVPU_PARAM_FW_API_VERSION:
		/* 37xx userspace compatibility profile. These are interface versions,
		 * not a query of the Windows firmware build. */
		switch (q->index) {
		case 3:
			q->value = (4 << 16) | 17;
			break;
		case 4:
			q->value = (3 << 16) | 43;
			break;
		case 7:
			q->value = (7 << 16);
			break;
		default:
			return -EINVAL;
		}
		break;
	default:
		return -EINVAL;
	}
	return 0;
}

/* Only trusted native clients can use this test ABI. Keep transport
 * teardown out of requests and never accept a different process's fd. */
static long npup_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	struct drm_file *file = filp->private_data;
	struct npup_session *s = file->driver_priv;
	struct drm_device *dev = file->minor->dev;
	long rc;
	int idx;

	if (!s || !capable(CAP_SYS_ADMIN) || s->d.process->tgid != current->tgid)
		return -EACCES;
	if (!drm_dev_enter(dev, &idx))
		return -ENODEV;
	rc = dxgadapter_acquire_lock_shared(s->d.adapter);
	if (!rc) {
		rc = drm_ioctl(filp, cmd, arg);
		dxgadapter_release_lock_shared(s->d.adapter);
	}
	drm_dev_exit(idx);
	return rc;
}

#include "npup_bo.inc"
static const struct drm_ioctl_desc npup_ioctls[] = {
    DRM_IOCTL_DEF_DRV(IVPU_GET_PARAM, npup_param, DRM_RENDER_ALLOW), NPUP_IOCTLS};
static const struct file_operations npup_fops = {
    .owner = THIS_MODULE,
    .open = accel_open,
    .release = drm_release,
    .unlocked_ioctl = npup_ioctl,
    .poll = drm_poll,
    .read = drm_read,
    .llseek = noop_llseek,
    .mmap = drm_gem_mmap,
    .fop_flags = FOP_UNSIGNED_OFFSET,
};
static const struct drm_driver npup_drv = {
    .driver_features = DRIVER_GEM | DRIVER_COMPUTE_ACCEL,
    .open = npup_open,
    .postclose = npup_close,
    .ioctls = npup_ioctls,
    .num_ioctls = ARRAY_SIZE(npup_ioctls),
    .fops = &npup_fops,
    .name = "intel_vpu",
    .desc = "Hyper-V Accel-P NPU transport",
    .major = 1,
};
int npup_register(struct pci_dev *dev, struct dxgadapter *a)
{
	struct drm_device *drm;
	int rc;
	if (!a || !a->compute_only)
		return -ENODEV;
	drm = drm_dev_alloc(&npup_drv, &dev->dev);
	if (IS_ERR(drm))
		return PTR_ERR(drm);
	drm->dev_private = a;
	rc = drm_dev_register(drm, 0);
	if (rc)
		drm_dev_put(drm);
	else
		pci_set_drvdata(dev, drm);
	return rc;
}
void npup_unregister(struct pci_dev *dev)
{
	struct drm_device *drm = pci_get_drvdata(dev);
	if (drm) {
		pci_set_drvdata(dev, NULL);
		drm_dev_unplug(drm);
		drm_dev_put(drm);
	}
}
