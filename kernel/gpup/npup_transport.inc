// SPDX-License-Identifier: GPL-2.0-only
static int npup_wait_paging(void __user *page, u64 value)
{
	int i;
	u64 seen;

	for (i = 0; i < 500; i++) {
		if (copy_from_user(&seen, page, sizeof(seen)))
			return -EFAULT;
		if (seen == U64_MAX)
			return -EIO;
		if (seen >= value)
			return 0;
		usleep_range(500, 1000);
	}
	return -ETIMEDOUT;
}

static int npup_resident(struct dxgdevice *d, struct dxgpagingqueue *q,
			 struct d3dkmthandle allocation)
{
	struct dxgkvmb_command_makeresident *cmd;
	struct dxgkvmb_command_makeresident_return result = {};
	struct dxgvmbusmsg msg = {};
	int rc = init_message(&msg, d->adapter, d->process, sizeof(*cmd));

	if (rc)
		return rc;
	cmd = (void *)msg.msg;
	command_vgpu_to_host_init2(&cmd->hdr, DXGK_VMBCOMMAND_MAKERESIDENT,
				   d->process->host_handle);
	cmd->paging_queue = q->handle;
	cmd->alloc_count = 1;
	cmd->allocations[0] = allocation;
	rc = dxgvmb_send_sync_msg(msg.channel, msg.hdr, msg.size, &result, sizeof(result));
	free_message(&msg);
	if (rc < 0)
		return rc;
	rc = ntstatus2int(result.status);
	if (rc == STATUS_PENDING)
		rc = npup_wait_paging(q->mapped_address, result.paging_fence_value);
	return rc;
}

static int npup_signal(struct dxgadapter *a, struct dxgprocess *p, struct d3dkmthandle ctx,
		       struct d3dkmthandle fence, u64 value)
{
	struct dxgkvmb_command_signalsyncobject *cmd;
	struct dxgvmbusmsg msg = {};
	struct {
		struct d3dkmthandle fence, ctx;
		u64 value;
	} tail = {fence, ctx, value};
	int rc = init_message(&msg, a, p, sizeof(*cmd) + sizeof(tail));

	if (rc)
		return rc;
	cmd = (void *)msg.msg;
	command_vgpu_to_host_init2(&cmd->hdr, DXGK_VMBCOMMAND_SIGNALSYNCOBJECT, p->host_handle);
	cmd->object_count = 1;
	cmd->context_count = 1;
	memcpy(cmd + 1, &tail, sizeof(tail));
	if (dxggbl()->async_msg_enabled) {
		cmd->hdr.async_msg = 1;
		rc = dxgvmb_send_async_msg(msg.channel, msg.hdr, msg.size);
	} else {
		rc = dxgvmb_send_sync_msg_ntstatus(msg.channel, msg.hdr, msg.size);
	}
	free_message(&msg);
	return rc;
}
