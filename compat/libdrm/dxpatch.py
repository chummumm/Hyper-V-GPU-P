from pathlib import Path
s=Path('source/xf86drm.c').read_text()
add="""        /* GPU-PV has a synthetic PCI transport. Only resolve the unique
         * graphics adapter on our DRM device. Keep its guest node and BDF. */
        if (dev->deviceinfo.pci->vendor_id == 0x1414 && dev->deviceinfo.pci->device_id == 0x008e) {
            extern int dxg_physical_ids(uint32_t *id);
            uint32_t id[4];
            int fd = open(node,O_RDWR|O_CLOEXEC);
            if(fd>=0) {
                drmVersionPtr v=drmGetVersion(fd);
                close(fd);
                if (v && v->name && !strcmp(v->name,"dxgdrm") && dxg_physical_ids(id)) {
                    dev->deviceinfo.pci->vendor_id=id[0];
                    dev->deviceinfo.pci->device_id=id[1];
                    dev->deviceinfo.pci->subvendor_id=id[2]&0xffffu;
                    dev->deviceinfo.pci->subdevice_id=id[2]>>16;
                    if (flags & DRM_DEVICE_GET_PCI_REVISION) dev->deviceinfo.pci->revision_id=id[3];
                }
                if(v)drmFreeVersion(v);
            }
        }
"""
t="""        ret = drmParsePciDeviceInfo(maj, min, dev->deviceinfo.pci, flags);
        if (ret)
            goto free_device;
"""
assert s.count(t)==1
Path('xf86drm.c').write_text(s.replace(t,t+add))

