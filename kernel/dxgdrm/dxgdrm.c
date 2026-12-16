// SPDX-License-Identifier: GPL-2.0
/*
 * DRM buffer provider for the Microsoft GPU-P PCI function bound to dxgkrnl.
 * Does not map BARs, touch the device's private data, or submit GPU work.
 * Command submission remains on /dev/dxg. No display/modeset capability.
 */
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/device/bus.h>
#include <linux/mutex.h>
#include <drm/drm_drv.h>
#include <drm/drm_gem.h>
#include <drm/drm_gem_shmem_helper.h>
#include <drm/drm_ioctl.h>
#include "dxgdrm.h"

static struct pci_dev *adapter;
static struct drm_device *render;
static DEFINE_MUTEX(state_lock);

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

static const struct drm_ioctl_desc dxgdrm_ioctls[] = {
    DRM_IOCTL_DEF_DRV(DXGDRM_CREATE, create_buffer, DRM_RENDER_ALLOW),
};
DEFINE_DRM_GEM_FOPS(dxgdrm_fops);
static const struct drm_driver dxgdrm_driver = {
    .driver_features = DRIVER_GEM | DRIVER_RENDER,
    .fops = &dxgdrm_fops,
    .ioctls = dxgdrm_ioctls,
    .num_ioctls = ARRAY_SIZE(dxgdrm_ioctls),
    DRM_GEM_SHMEM_DRIVER_OPS,
    .name = "dxgdrm",
    .desc = "GPU-P DRM buffer provider",
    .major = 1,
    .minor = 0,
};

static void unpublish(void)
{
    struct drm_device *d;

    mutex_lock(&state_lock);
    d = render;
    render = NULL;
    mutex_unlock(&state_lock);
    if (d) {
        drm_dev_unplug(d);
        drm_dev_put(d);
    }
}

static int adapter_notify(struct notifier_block *block, unsigned long event, void *data)
{
    if (data == &adapter->dev &&
        (event == BUS_NOTIFY_UNBIND_DRIVER || event == BUS_NOTIFY_DEL_DEVICE))
        unpublish();
    return NOTIFY_DONE;
}

static struct notifier_block listener = { .notifier_call = adapter_notify };

static int __init dxgdrm_init(void)
{
    struct pci_dev *other;
    struct drm_device *drm;
    int ret;

    adapter = pci_get_device(PCI_VENDOR_ID_MICROSOFT, 0x008e, NULL);
    if (!adapter)
        return -ENODEV;
    other = pci_get_device(PCI_VENDOR_ID_MICROSOFT, 0x008e, pci_dev_get(adapter));
    if (other) {
        pci_dev_put(other);
        ret = -ENOTUNIQ;
        goto put_adapter;
    }

    ret = bus_register_notifier(&pci_bus_type, &listener);
    if (ret)
        goto put_adapter;
    device_lock(&adapter->dev);
    if (!device_is_registered(&adapter->dev) || !adapter->dev.driver ||
        strcmp(adapter->dev.driver->name, "dxgkrnl") ||
        adapter->class != (PCI_CLASS_DISPLAY_3D << 8)) {
        ret = -ENODEV;
        goto unlock;
    }
    /* No devres on the peer PCI driver. Undo registration on module exit
     * or on an earlier unbind of the GPU-P function. */
    drm = drm_dev_alloc(&dxgdrm_driver, &adapter->dev);
    if (IS_ERR(drm)) {
        ret = PTR_ERR(drm);
        goto unlock;
    }
    ret = drm_dev_register(drm, 0);
    if (ret) {
        drm_dev_put(drm);
        goto unlock;
    }
    mutex_lock(&state_lock);
    render = drm;
    mutex_unlock(&state_lock);
    device_unlock(&adapter->dev);
    return 0;
unlock:
    device_unlock(&adapter->dev);
    bus_unregister_notifier(&pci_bus_type, &listener);
put_adapter:
    pci_dev_put(adapter);
    return ret;
}

static void __exit dxgdrm_exit(void)
{
    bus_unregister_notifier(&pci_bus_type, &listener);
    unpublish();
    pci_dev_put(adapter);
}

module_init(dxgdrm_init);
module_exit(dxgdrm_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Hyper-V GPU-P DRM buffer provider for dxgkrnl");
MODULE_VERSION("1.0");

