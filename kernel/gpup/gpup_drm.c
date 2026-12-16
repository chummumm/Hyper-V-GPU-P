// SPDX-License-Identifier: GPL-2.0-only
/* One GPU-P adapter per guest for this prototype. GPU state is associated
 * with a DRM file. PRIME and GEM remain managed by DRM core. */
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/compat.h>
#include <drm/drm_drv.h>
#include <drm/drm_file.h>
#include <drm/drm_gem.h>
#include <drm/drm_gem_shmem_helper.h>
#include <drm/drm_ioctl.h>
#include "dxgkrnl.h"
#include "gpup_drm.h"

static int gpup_open(struct drm_device *dev, struct drm_file *file)
{
	struct dxgprocess *p;
	int idx;

	if (!drm_is_render_client(file))
		return 0;
	if (!drm_dev_enter(dev, &idx))
		return -ENODEV;
	p = dxgglobal_get_current_process();
	drm_dev_exit(idx);
	if (!p)
		return -ENODEV;
	file->driver_priv = p;
	return 0;
}

static void gpup_close(struct drm_device *dev, struct drm_file *file)
{
	struct dxgprocess *p = file->driver_priv;

	if (p) {
		file->driver_priv = NULL;
		kref_put(&p->process_kref, dxgprocess_release);
		kref_put(&p->process_mem_kref, dxgprocess_mem_release);
	}
}

static int gpup_info_ioctl(struct drm_device *dev, void *data, struct drm_file *file)
{
	struct gpup_info *info = data;

	if (!file->driver_priv)
		return -EACCES;
	info->abi = GPUP_ABI;
	info->flags = GPUP_CAP_GEM_BIND;
#define GPUP_BIT(name, id) | BIT_ULL(id)
	info->operations = 0 GPUP_OPS(GPUP_BIT);
#undef GPUP_BIT
	return 0;
}

static int gpup_submit_ioctl(struct drm_device *dev, void *data, struct drm_file *file)
{
	const struct gpup_request *r = data;
	struct dxgprocess *p = file->driver_priv;
	unsigned int cmd;
	int idx, ret;

	if (!p || p->tgid != current->tgid)
		return -EACCES;
	if (in_compat_syscall() || r->abi != GPUP_ABI)
		return -EOPNOTSUPP;
	if (r->flags || !r->payload)
		return -EINVAL;
	switch (r->operation) {
#define GPUP_CMD(name, id) case GPUP_OP_##name: cmd = LX_DX##name; break;
	GPUP_OPS(GPUP_CMD)
#undef GPUP_CMD
	default:
		return -EOPNOTSUPP;
	}
	if (r->size != _IOC_SIZE(cmd))
		return -EINVAL;
	if (!drm_dev_enter(dev, &idx))
		return -ENODEV;
	ret = gpup_dispatch(p, cmd, u64_to_user_ptr(r->payload));
	drm_dev_exit(idx);
	return ret;
}

int gpup_pin_gem(struct dxgallocation *a, struct drm_gem_object *obj)
{
	struct drm_gem_shmem_object *shmem = to_drm_gem_shmem_obj(obj);
	int ret = drm_gem_shmem_pin(shmem);

	if (ret)
		return ret;
	drm_gem_object_get(obj);
	a->gem = obj;
	a->gem_bytes = obj->size;
	a->pages = shmem->pages;
	return 0;
}

void gpup_unpin_gem(struct dxgallocation *a)
{
	drm_gem_shmem_unpin(to_drm_gem_shmem_obj(a->gem));
	drm_gem_object_put(a->gem);
	a->gem = NULL;
	a->pages = NULL;
}

static int gpup_bind_ioctl(struct drm_device *dev, void *data, struct drm_file *file)
{
	const struct gpup_bind *r = data;
	struct dxgprocess *p = file->driver_priv;
	struct drm_gem_object *obj;
	int idx, ret;

	if (!p || p->tgid != current->tgid)
		return -EACCES;
	if (in_compat_syscall() || r->abi != GPUP_ABI)
		return -EOPNOTSUPP;
	if (r->flags || !r->payload || r->size != sizeof(struct d3dkmt_createallocation))
		return -EINVAL;
	if (!drm_dev_enter(dev, &idx))
		return -ENODEV;

	obj = drm_gem_object_lookup(file, r->handle);
	if (!obj)
		ret = -ENOENT;
	else if (obj->dev != dev || obj->import_attach)
		ret = -EXDEV;
	else
		ret = gpup_create_allocation(p, u64_to_user_ptr(r->payload), obj);
	if (obj)
		drm_gem_object_put(obj);
	drm_dev_exit(idx);
	return ret;
}

static int create_buffer(struct drm_device *dev, void *data, struct drm_file *file)
{
    struct dxgdrm_create *req = data;
    struct drm_gem_shmem_object *obj;
    int ret;

    if (req->flags || !req->size || req->size > DXGDRM_MAX_SIZE)
        return -EINVAL;
    obj = drm_gem_shmem_create(dev, PAGE_ALIGN(req->size));
    if (IS_ERR(obj))
        return PTR_ERR(obj);
    ret = drm_gem_handle_create(file, &obj->base, &req->handle);
    drm_gem_object_put(&obj->base);
    return ret;
}

static const struct drm_ioctl_desc gpup_ioctls[] = {
	DRM_IOCTL_DEF_DRV(DXGDRM_CREATE, create_buffer, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(GPUP_BIND, gpup_bind_ioctl, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(GPUP_INFO, gpup_info_ioctl, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(GPUP_SUBMIT, gpup_submit_ioctl, DRM_RENDER_ALLOW),
};
DEFINE_DRM_GEM_FOPS(gpup_fops);
static const struct drm_driver gpup_driver = {
	.driver_features = DRIVER_GEM | DRIVER_RENDER | DRIVER_SYNCOBJ | DRIVER_SYNCOBJ_TIMELINE,
	.fops = &gpup_fops,
	.open = gpup_open,
	.postclose = gpup_close,
	.ioctls = gpup_ioctls,
	.num_ioctls = ARRAY_SIZE(gpup_ioctls),
	DRM_GEM_SHMEM_DRIVER_OPS,
	.name = "gpup",
	.desc = "Hyper-V GPU-P render driver",
	.major = 0,
	.minor = 1,
};

int gpup_register(struct pci_dev *pci)
{
	struct drm_device *dev = drm_dev_alloc(&gpup_driver, &pci->dev);
	int ret;

	if (IS_ERR(dev))
		return PTR_ERR(dev);
	ret = drm_dev_register(dev, 0);
	if (ret)
		drm_dev_put(dev);
	else
		pci_set_drvdata(pci, dev);
	return ret;
}

void gpup_unregister(struct pci_dev *pci)
{
	struct drm_device *dev = pci_get_drvdata(pci);

	if (dev) {
		pci_set_drvdata(pci, NULL);
		drm_dev_unplug(dev);
		drm_dev_put(dev);
	}
}
