// SPDX-License-Identifier: GPL-2.0-only
#include "npup_transport.inc"

struct npup_buffer {
	struct list_head entry;
	struct dxgallocation alloc;
	u32 flags, handle;
	u64 va;
};

static void npup_free(struct npup_session *s, struct npup_buffer *b)
{
	struct dxgdevice *d = &s->d;
	struct d3dkmt_freegpuvirtualaddress unmap = {
	    .adapter = d->adapter->host_handle, .base_address = b->va, .size = b->alloc.gem_bytes};
	struct d3dkmt_destroyallocation2 drop = {
	    .device = d->handle, .alloc_count = 1, .flags.synchronous_destroy = 1};
	if (b->va)
		dxgvmb_send_free_gpu_va(d->process, d->adapter, &unmap);
	if (b->alloc.alloc_handle.v)
		dxgvmb_send_destroy_allocation(d->process, d, &drop, &b->alloc.alloc_handle);
	if (b->alloc.gpadl.gpadl_handle)
		vmbus_teardown_gpadl(dxgglobal_get_vmbus(), &b->alloc.gpadl);
	if (b->alloc.gem)
		gpup_unpin_gem(&b->alloc);
	kfree(b);
}

/* All submissions complete synchronously. Reclaim any GEM handles the
 * process has closed before the next allocation, including reused IDs. */
static void npup_collect(struct npup_session *s, struct drm_file *file)
{
	struct npup_buffer *b, *next;
	list_for_each_entry_safe(b, next, &s->buffers, entry)
	{
		struct drm_gem_object *obj = drm_gem_object_lookup(file, b->handle);
		bool live = obj == b->alloc.gem;
		if (obj)
			drm_gem_object_put(obj);
		if (!live) {
			list_del(&b->entry);
			s->bytes -= b->alloc.gem_bytes;
			atomic64_sub(b->alloc.gem_bytes, &npup_bytes);
			npup_free(s, b);
		}
	}
}

static void npup_drop_buffers(struct npup_session *s)
{
	struct npup_buffer *b, *next;
	list_for_each_entry_safe(b, next, &s->buffers, entry)
	{
		list_del(&b->entry);
		atomic64_sub(b->alloc.gem_bytes, &npup_bytes);
		npup_free(s, b);
	}
}

static int npup_bind(struct npup_session *s, struct npup_buffer *b)
{
	struct dxgdevice *d = &s->d;
	struct dxgkvmb_command_createallocation *cmd;
	struct dxgkvmb_command_createallocation_return result = {};
	struct dxgkvmb_command_allocinfo_return *info = &result.allocation_info[0];
	struct dxgvmbusmsg msg = {};
	struct d3dkmt_createstandardallocation heap = {
	    .type = _D3DKMT_STANDARDALLOCATIONTYPE_EXISTINGHEAP,
	    .existing_heap_data.size = b->alloc.gem_bytes,
	};
	struct dxgpagingqueue q = {};
	struct d3dkmt_createpagingqueue create = {.device = d->handle};
	struct d3dddi_mapgpuvirtualaddress map = {
	    .size_in_pages = b->alloc.gem_bytes >> PAGE_SHIFT,
	    .protection.write = 1,
	};
	u32 off = sizeof(*cmd) + sizeof(struct dxgkvmb_command_createallocation_allocinfo);
	int rc = init_message(&msg, d->adapter, d->process, off + sizeof(heap));

	if (rc)
		return rc;
	cmd = (void *)msg.msg;
	command_vgpu_to_host_init2(&cmd->hdr, DXGK_VMBCOMMAND_CREATEALLOCATION,
				   d->process->host_handle);
	cmd->device = d->handle;
	cmd->flags.standard_allocation = 1;
	cmd->flags.existing_sysmem = 1;
	cmd->priv_drv_data_size = sizeof(heap);
	cmd->alloc_count = 1;
	memcpy(msg.msg + off, &heap, sizeof(heap));
	rc = dxgvmb_send_sync_msg(msg.channel, msg.hdr, msg.size, &result, sizeof(result));
	free_message(&msg);
	if (rc || !info->allocation.v)
		return rc ?: -ENXIO;
	b->alloc.alloc_handle = info->allocation;
	if (info->allocation_size != b->alloc.gem_bytes)
		return -EINVAL;
	rc = create_existing_sysmem(d, info, &b->alloc, false, NULL);
	if (rc)
		return rc;
	rc = dxgvmb_send_create_paging_queue(d->process, d, &create, &q);
	if (rc || !q.handle.v || !q.mapped_address) {
		rc = rc ?: -ENXIO;
		goto out;
	}
	map.paging_queue = q.handle;
	/* The SHAVE cores use the 37xx 6-8 GiB virtual address window. */
	if (b->flags & DRM_IVPU_BO_SHAVE_MEM) {
		map.minimum_address = 0x180000000ULL;
		map.maximum_address = 0x1ffffffffULL;
	}
	map.allocation = info->allocation;
	rc = dxgvmb_send_map_gpu_va(d->process, (struct d3dkmthandle){}, d->adapter, &map);
	if (rc == STATUS_PENDING)
		rc = npup_wait_paging(q.mapped_address, map.paging_fence_value);
	if (!rc && map.virtual_address) {
		b->va = map.virtual_address;
		rc = npup_resident(d, &q, info->allocation);
	} else if (!rc) {
		rc = -EIO;
	}
out:
	if (q.mapped_address)
		dxg_unmap_iospace(q.mapped_address, PAGE_SIZE);
	if (create.paging_queue.v)
		dxgvmb_send_destroy_paging_queue(d->process, d->adapter, create.paging_queue);
	return rc;
}

static int npup_device(struct npup_session *s)
{
	struct dxgdevice *d = &s->d;
	struct d3dkmt_createdevice create = {};
	struct dxgkvmb_command_createcontextvirtual *c;
	struct dxgvmbusmsg msg = {};
	u32 size = sizeof(*c) - 1;
	int rc;

	if (s->ctx.v)
		return 0;
	if (!d->handle.v)
		d->handle = dxgvmb_send_create_device(d->adapter, d->process, &create);
	if (!d->handle.v)
		return -ENXIO;
	rc = init_message(&msg, d->adapter, d->process, size);
	if (rc)
		return rc;
	c = (void *)msg.msg;
	command_vgpu_to_host_init2(&c->hdr, DXGK_VMBCOMMAND_CREATECONTEXTVIRTUAL,
				   d->process->host_handle);
	c->device = d->handle;
	c->engine_affinity = 1;
	rc = dxgvmb_send_sync_msg(msg.channel, msg.hdr, msg.size, c, size);
	if (!rc)
		s->ctx = c->context;
	free_message(&msg);
	return rc ?: (s->ctx.v ? 0 : -ENXIO);
}

static struct npup_buffer *npup_lookup(struct drm_file *file, u32 handle)
{
	struct npup_session *s = file->driver_priv;
	struct npup_buffer *b;
	struct drm_gem_object *obj = drm_gem_object_lookup(file, handle);
	if (!obj)
		return NULL;
	list_for_each_entry(b, &s->buffers, entry)
	{
		if (b->alloc.gem == obj) {
			drm_gem_object_put(obj);
			return b;
		}
	}
	drm_gem_object_put(obj);
	return NULL;
}

static int npup_create(struct drm_device *dev, void *arg, struct drm_file *file)
{
	struct npup_session *s = file->driver_priv;
	struct drm_ivpu_bo_create *req = arg;
	struct drm_gem_shmem_object *obj;
	struct npup_buffer *b;
	int rc;
	if (!req->size || req->size > SZ_256M || (req->flags & ~DRM_IVPU_BO_FLAGS))
		return -EINVAL;
	mutex_lock(&s->lock);
	rc = s->failed;
	if (rc)
		goto out;
	npup_collect(s, file);
	rc = -ENOMEM;
	if (s->bytes + PAGE_ALIGN(req->size) > SZ_512M)
		goto out;
	rc = npup_device(s);
	if (rc)
		goto out;
	obj = drm_gem_shmem_create(dev, PAGE_ALIGN(req->size));
	if (IS_ERR(obj)) {
		rc = PTR_ERR(obj);
		goto out;
	}
	b = kzalloc(sizeof(*b), GFP_KERNEL);
	rc = -ENOMEM;
	if (!b)
		goto put;
	b->flags = req->flags;
	rc = gpup_pin_gem(&b->alloc, &obj->base);
	if (!rc)
		rc = drm_gem_create_mmap_offset(&obj->base);
	if (!rc)
		rc = npup_bind(s, b);
	if (!rc)
		rc = drm_gem_handle_create(file, &obj->base, &req->handle);
	if (!rc) {
		req->vpu_addr = b->va;
		b->handle = req->handle;
		atomic64_add(b->alloc.gem_bytes, &npup_bytes);
		list_add(&b->entry, &s->buffers);
		s->bytes += b->alloc.gem_bytes;
	} else {
		npup_free(s, b);
	}
put:
	drm_gem_object_put(&obj->base);
out:
	mutex_unlock(&s->lock);
	if (rc)
		pr_info_ratelimited("npup: BO bytes=%llu flags=%x rc=%d\n", req->size, req->flags,
				    rc);
	return rc;
}

static int npup_info(struct drm_device *dev, void *arg, struct drm_file *file)
{
	struct npup_session *s = file->driver_priv;
	struct drm_ivpu_bo_info *req = arg;
	struct npup_buffer *b;
	mutex_lock(&s->lock);
	b = npup_lookup(file, req->handle);
	if (b) {
		req->vpu_addr = b->va;
		req->flags = b->flags;
		req->size = b->alloc.gem_bytes;
		req->mmap_offset = drm_vma_node_offset_addr(&b->alloc.gem->vma_node);
	}
	mutex_unlock(&s->lock);
	return b ? 0 : -ENOENT;
}

#include "npup_submit.inc"
#define NPUP_IOCTLS                                                                                \
	DRM_IOCTL_DEF_DRV(IVPU_BO_CREATE, npup_create, DRM_RENDER_ALLOW),                          \
	    DRM_IOCTL_DEF_DRV(IVPU_BO_INFO, npup_info, DRM_RENDER_ALLOW),                          \
	    DRM_IOCTL_DEF_DRV(IVPU_SUBMIT, npup_submit, DRM_RENDER_ALLOW),                         \
	    DRM_IOCTL_DEF_DRV(IVPU_BO_WAIT, npup_wait, DRM_RENDER_ALLOW),
