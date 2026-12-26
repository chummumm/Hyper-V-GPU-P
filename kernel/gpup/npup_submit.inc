// SPDX-License-Identifier: GPL-2.0-only
/* Synchronous test path for trusted Level Zero clients in this VM. */
static int npup_run_batch(struct npup_session *s, u64 va, u32 len)
{
	struct dxgdevice *d = &s->d;
	struct d3dkmt_createsynchronizationobject2 args = {.device = d->handle};
	struct dxgsyncobject so = {.monitored_fence = 1};
	struct dxgkvmb_command_submitcommand *cmd;
	struct dxgvmbusmsg msg = {};
	int rc;
	args.info.type = _D3DDDI_MONITORED_FENCE;
	args.info.monitored_fence.engine_affinity = 1;
	rc = dxgvmb_send_create_sync_object(d->process, d->adapter, &args, &so);
	if (rc || !args.sync_object.v || !so.mapped_address) {
		rc = rc ?: -ENXIO;
		goto out;
	}
	rc = init_message(&msg, d->adapter, d->process, sizeof(*cmd));
	if (rc)
		goto out;
	cmd = (void *)msg.msg;
	command_vgpu_to_host_init2(&cmd->hdr, DXGK_VMBCOMMAND_SUBMITCOMMAND,
				   d->process->host_handle);
	cmd->args.broadcast_context_count = 1;
	cmd->args.broadcast_context[0] = s->ctx;
	cmd->args.command_buffer = va;
	cmd->args.command_length = len;
	dma_wmb();
	if (dxggbl()->async_msg_enabled) {
		cmd->hdr.async_msg = 1;
		rc = dxgvmb_send_async_msg(msg.channel, msg.hdr, msg.size);
	} else {
		rc = dxgvmb_send_sync_msg_ntstatus(msg.channel, msg.hdr, msg.size);
	}
	free_message(&msg);
	if (!rc)
		rc = npup_signal(d->adapter, d->process, s->ctx, args.sync_object, 1);
	if (!rc)
		rc = npup_wait_paging(so.mapped_address, 1);
	dma_rmb();
out:
	if (so.mapped_address)
		dxg_unmap_iospace(so.mapped_address, PAGE_SIZE);
	if (args.sync_object.v)
		dxgvmb_send_destroy_sync_object(d->process, args.sync_object);
	return rc;
}

static int npup_submit(struct drm_device *dev, void *arg, struct drm_file *file)
{
	struct drm_ivpu_submit *q = arg;
	struct npup_session *s = file->driver_priv;
	struct npup_buffer *b;
	struct iosys_map view = {};
	u32 *handles, i, off, len, commands = 0, nn = 0;
	u8 *base;
	int rc;
	if (!q->buffer_count || q->buffer_count > 4096 || q->engine > 1 || q->flags ||
	    !IS_ALIGNED(q->commands_offset, 8) || !capable(CAP_SYS_ADMIN))
		return -EINVAL;
	handles = memdup_array_user(u64_to_user_ptr(q->buffers_ptr), q->buffer_count, sizeof(u32));
	if (IS_ERR(handles))
		return PTR_ERR(handles);
	mutex_lock(&s->lock);
	rc = s->failed;
	if (rc)
		goto out;
	rc = -ENOENT;
	for (i = 0; i < q->buffer_count; i++)
		if (!npup_lookup(file, handles[i]))
			goto out;
	b = npup_lookup(file, handles[0]);
	if (!b || q->commands_offset > b->alloc.gem_bytes - 48)
		goto out;
	rc = drm_gem_vmap_unlocked(b->alloc.gem, &view);
	if (rc)
		goto out;
	base = view.vaddr + q->commands_offset;
	len = get_unaligned_le32(base);
	off = get_unaligned_le32(base + 4);
	rc = -EINVAL;
	if (len > b->alloc.gem_bytes - q->commands_offset || off < 48 || off >= len)
		goto unmap;
	while (off < len) {
		u16 type, size;
		if (len - off < 4)
			goto unmap;
		type = get_unaligned_le16(base + off);
		size = get_unaligned_le16(base + off + 2);
		if (size < 4 || size > len - off)
			goto unmap;
		switch (type) {
		case 0x0001:
		case 0x0100:
		case 0x0101:
		case 0x0102:
		case 0x0103:
		case 0x0202:
		case 0x0302:
			break;
		case 0x0306:
			nn++;
			break;
		default:
			rc = -EOPNOTSUPP;
			goto unmap;
		}
		commands++;
		off += size;
	}
	rc = npup_run_batch(s, b->va + q->commands_offset, len);
	if (!rc)
		atomic64_add(nn, &npup_jobs);
	else {
		atomic64_inc(&npup_errors);
		s->failed = rc < 0 ? rc : -EIO;
		rc = s->failed;
	}
unmap:
	drm_gem_vunmap_unlocked(b->alloc.gem, &view);
	pr_debug("npup: submit bo=%u commands=%u inference=%u rc=%d\n", q->buffer_count, commands,
		 nn, rc);
out:
	mutex_unlock(&s->lock);
	kfree(handles);
	return rc;
}

static int npup_wait(struct drm_device *dev, void *arg, struct drm_file *file)
{
	struct npup_session *s = file->driver_priv;
	struct drm_ivpu_bo_wait *q = arg;
	int rc;
	mutex_lock(&s->lock);
	rc = npup_lookup(file, q->handle) ? s->failed : -ENOENT;
	mutex_unlock(&s->lock);
	q->job_status = rc ? DRM_IVPU_JOB_STATUS_ABORTED : DRM_IVPU_JOB_STATUS_SUCCESS;
	return rc;
}
