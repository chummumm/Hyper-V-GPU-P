// SPDX-License-Identifier: GPL-2.0-only
/* One GPU-P adapter per guest for this prototype. GPU state is associated
 * with a DRM file. PRIME and GEM remain managed by DRM core. */
#include <linux/module.h>
#include <linux/file.h>
#include <linux/pci.h>
#include <linux/compat.h>
#include <drm/drm_drv.h>
#include <drm/drm_file.h>
#include <drm/drm_gem.h>
#include <drm/drm_gem_shmem_helper.h>
#include <drm/drm_ioctl.h>
#include "dxgkrnl.h"
#include "gpup_drm.h"
#include <drm/drm_print.h>

static atomic64_t generation = ATOMIC64_INIT(1);
static atomic64_t stats_queries, stats_errors;
static atomic64_t cookies, bound, clients, losses, refused;
static atomic64_t allocations;
atomic64_t gpup_host_reads, gpup_live_fences;
static unsigned int bound_limit_mb = 2048, total_limit_mb = 3072;
module_param(bound_limit_mb, uint, 0444);
module_param(total_limit_mb, uint, 0444);
MODULE_PARM_DESC(bound_limit_mb, "Per-file mapped heap limit (MiB)");
MODULE_PARM_DESC(total_limit_mb, "Guest-wide mapped heap limit (MiB)");

static int read_count(char *buf, const struct kernel_param *kp)
{
	return sysfs_emit(buf, "%lld\n", atomic64_read(kp->arg));
}

static const struct kernel_param_ops count_ops = { .get = read_count };
module_param_cb(stats_queries, &count_ops, &stats_queries, 0444);
module_param_cb(stats_errors, &count_ops, &stats_errors, 0444);
module_param_cb(host_probes, &count_ops, &gpup_host_reads, 0444);
module_param_cb(bound_bytes, &count_ops, &bound, 0444);
module_param_cb(live_allocations, &count_ops, &allocations, 0444);
module_param_cb(live_fences, &count_ops, &gpup_live_fences, 0444);
module_param_cb(open_files, &count_ops, &clients, 0444);
module_param_cb(device_losses, &count_ops, &losses, 0444);
module_param_cb(quota_refusals, &count_ops, &refused, 0444);
module_param_cb(generation, &count_ops, &generation, 0444);

int gpup_charge(struct dxgallocation *a, u64 bytes)
{
	struct dxgprocess *p = a->process;

	if (!bytes || !PAGE_ALIGNED(bytes))
		return -EINVAL;
	if (bytes > (u64)bound_limit_mb << 20)
		goto fail;
	if (atomic64_add_return(bytes, &p->gpup_bound) <= (u64)bound_limit_mb << 20) {
		if (atomic64_add_return(bytes, &bound) <= (u64)total_limit_mb << 20) {
			a->gpup_bytes = bytes;
			atomic64_inc(&allocations);
			return 0;
		}
		atomic64_sub(bytes, &bound);
	}
	atomic64_sub(bytes, &p->gpup_bound);
fail:
	atomic64_inc(&refused);
	return -ENOMEM;
}

void gpup_uncharge(struct dxgallocation *a)
{
	if (!a->gpup_bytes)
		return;
	atomic64_dec(&allocations);
	atomic64_sub(a->gpup_bytes, &a->process->gpup_bound);
	atomic64_sub(a->gpup_bytes, &bound);
}

void gpup_reset(void)
{
	atomic64_inc(&generation);
	gpup_abort_fences(0, -ENODEV);
}

static int gpup_status(struct dxgprocess *p, int ret)
{
	if (p->gpup_epoch != atomic64_read(&generation))
		ret = -ENODEV;
	if (ret == -ENODEV || ret == -EIO || ret == -ETIMEDOUT || ret == -ENXIO) {
		if (!atomic_cmpxchg(&p->gpup_error, 0, ret)) {
			atomic64_inc(&losses);
			pr_warn_ratelimited("gpup: client %llu generation %llu lost (%d)\n",
					    p->gpup_cookie, p->gpup_epoch, ret);
		}
		gpup_abort_fences(p->gpup_cookie, ret);
	}
	if (ret < 0)
		atomic64_inc(&p->gpup_rejected);
	return atomic_read(&p->gpup_error) ?: ret;
}

static int gpup_retire_ioctl(struct drm_device *dev, void *data, struct drm_file *file)
{
	struct dxgprocess *p = file->driver_priv;

	if (!p || p->tgid != current->tgid)
		return -EACCES;
	gpup_status(p, -ETIMEDOUT);
	return 0;
}

static int gpup_health_ioctl(struct drm_device *dev, void *data, struct drm_file *file)
{
	struct dxgprocess *p = file->driver_priv;
	struct gpup_health *h = data;

	if (!p)
		return -EACCES;
	*h = (struct gpup_health) {
		.abi = GPUP_ABI, .error = gpup_status(p, 0), .generation = p->gpup_epoch,
		.bound_bytes = atomic64_read(&p->gpup_bound),
		.limit_bytes = (u64)bound_limit_mb << 20,
		.submissions = atomic64_read(&p->gpup_submits),
		.kmd_version = READ_ONCE(p->gpup_kmd), .wddm_version = READ_ONCE(p->gpup_wddm),
		.profile = READ_ONCE(p->gpup_profile),
		.rejected = atomic64_read(&p->gpup_rejected),
	};
	return 0;
}

/* QUERYSTATISTICS returns the client's cumulative engine time, not the
 * elapsed time between a submission and a CPU fence wait. The WSL header
 * represents the node selector and result union as opaque byte arrays. */
static int gpup_running_ns(struct dxgprocess *p, struct dxgadapter *a,
			   u32 node, u64 *ns)
{
	struct d3dkmt_querystatistics q = {};
	s64 ticks;
	int ret;

	static_assert(offsetof(struct d3dkmt_querystatistics, result) == 0x18);
	static_assert(sizeof(q.result) == 0x308 && sizeof(q) == 0x328);
	q.type = _D3DKMT_QUERYSTATISTICS_PROCESS_NODE;
	q.adapter_luid = a->host_adapter_luid;
	/* QueryProcessNode.NodeId follows QueryResult. Process stays null,
	 * the VMBus header selects the owner, never the task reading /proc. */
	memcpy(q.size + offsetofend(struct d3dkmt_querystatistics, result),
	       &node, sizeof(node));
	atomic64_inc(&stats_queries);
	ret = dxgvmb_send_query_statistics(p->host_handle, a, &q);
	if (ret)
		return ret;
	memcpy(&ticks, &q.result, sizeof(ticks));
	if (ticks < 0 || check_mul_overflow((u64)ticks, 100ULL, ns))
		return -ERANGE;
	return 0;
}

/* Take only a matching live adapter. Avoid queueing behind a reset. */
static struct dxgadapter *gpup_stats_adapter(struct drm_device *dev)
{
	struct dxgglobal *g = dxggbl();
	struct dxgadapter *a, *match = NULL;

	if (!g || !down_read_trylock(&g->adapter_list_lock))
		return NULL;
	list_for_each_entry(a, &g->adapter_list_head, adapter_list_entry) {
		if (!a->pci_dev || &a->pci_dev->dev != dev->dev)
			continue;
		if (down_read_trylock(&a->core_lock)) {
			if (dxgadapter_is_active(a))
				match = a;
			else
				up_read(&a->core_lock);
		}
		break;
	}
	up_read(&g->adapter_list_lock);
	return match;
}

/* PROCESS_NODE accounts for a live set of WDDM devices. A VA display
 * may discard that entire set and reuse the same DRM file later. Keep
 * this transition independent of the (potentially sleeping) sampler.
 */
void gpup_stats_device_change(struct dxgprocess *p, bool active)
{
	bool was_active;

	spin_lock(&p->gpup_device_lock);
	was_active = p->gpup_devices != 0;
	if (active)
		p->gpup_devices++;
	else
		p->gpup_devices--;
	if (was_active != (p->gpup_devices != 0))
		smp_store_release(&p->gpup_stats_period, p->gpup_stats_period + 1);
	spin_unlock(&p->gpup_device_lock);
}

static void gpup_sample(struct dxgprocess *p, struct drm_device *dev)
{
	struct dxgadapter *a;
	unsigned long now = jiffies;
	u64 period;
	int idx, i;

	if (!atomic64_read(&p->gpup_submits) || !mutex_trylock(&p->gpup_stats_lock))
		return;
	period = smp_load_acquire(&p->gpup_stats_period);
	if (!(period & 1) || atomic_read(&p->gpup_error) ||
	    (period == p->gpup_sampled_period && time_before(now, p->gpup_stats_next)) ||
	    p->gpup_epoch != atomic64_read(&generation) || !drm_dev_enter(dev, &idx))
		goto out;
	a = gpup_stats_adapter(dev);
	if (!a)
		goto leave;
	if (p->gpup_sampled_period != period) {
		/* The host counter restarts with the first new device. The
		 * DRM client keeps its previously observed running time. */
		for (i = 0; i < ARRAY_SIZE(p->gpup_stats); i++)
			p->gpup_stats[i].base = p->gpup_stats[i].ns;
		p->gpup_sampled_period = period;
	}
	/* A dup() or another monitor shares the snapshot. Poll only used nodes.
	 * After a quiet interval keep the last value until a new submission. */
	for (i = 0; i < ARRAY_SIZE(p->gpup_stats); ++i) {
		u64 jobs = atomic64_read(&p->gpup_jobs[i]);
		u64 ns;
		int ret;

		if (!jobs || (jobs == p->gpup_stats[i].jobs && p->gpup_stats[i].settled))
			continue;
		if (smp_load_acquire(&p->gpup_stats_period) != period)
			goto release;
		ret = gpup_running_ns(p, a, i, &ns);
		/* An in-flight reply from a retired period is stale. Do not
		 * apply its result or its retry delay to the next device. */
		if (smp_load_acquire(&p->gpup_stats_period) != period)
			goto release;
		if (ret || check_add_overflow(ns, p->gpup_stats[i].base, &ns)) {
			/* Telemetry failure must never retire this client. */
			atomic64_inc(&stats_errors);
			p->gpup_stats_next = jiffies + 5 * HZ;
			goto release;
		}
		if (jobs != p->gpup_stats[i].jobs || ns > p->gpup_stats[i].ns)
			p->gpup_stats[i].last_active = now;
		p->gpup_stats[i].settled =
			time_after(now, p->gpup_stats[i].last_active + 2 * HZ);
		p->gpup_stats[i].jobs = jobs;
		if (ns >= p->gpup_stats[i].ns)
			WRITE_ONCE(p->gpup_stats[i].ns, ns);
		smp_store_release(&p->gpup_stats_valid, p->gpup_stats_valid | BIT(i));
	}
	p->gpup_stats_next = jiffies + msecs_to_jiffies(100);
release:
	dxgadapter_release_lock_shared(a);
leave:
	drm_dev_exit(idx);
out:
	mutex_unlock(&p->gpup_stats_lock);
}


/* The suffix is the host ordinal, so even duplicate engine classes have
 * stable names independent of which queue the client happened to use first.
 * Keep the original names for 7D67 for existing monitors. */
static const char *gpup_fdinfo_engine(struct dxgprocess *p, unsigned int node,
				     char *buf, size_t len)
{
	static const char * const legacy[] = {
		"render", "video0", "copy", "video-enhance", "video1", "compute",
	};
	static const u8 original[] = {
		GPUP_NODE_RENDER, GPUP_NODE_VCS, GPUP_NODE_COPY,
		GPUP_NODE_VECS, GPUP_NODE_VCS, GPUP_NODE_COMPUTE,
	};
	u8 kind = READ_ONCE(p->gpup_kinds[node]);
	const char *name;

	if (READ_ONCE(p->gpup_profile) == GPUP_ARLS &&
	    node < ARRAY_SIZE(original) && original[node] == kind)
		return legacy[node];
	switch (kind) {
	case GPUP_NODE_RENDER: name = "render"; break;
	case GPUP_NODE_COPY: name = "copy"; break;
	case GPUP_NODE_COMPUTE: name = "compute"; break;
	case GPUP_NODE_VECS: name = "video-enhance"; break;
	case GPUP_NODE_CODEC:
	case GPUP_NODE_VCS:
	case GPUP_NODE_ENCODE: name = "video"; break;
	default: name = "other"; break;
	}
	scnprintf(buf, len, "%s-%u", name, node);
	return buf;
}

static void gpup_fdinfo(struct drm_printer *pr, struct drm_file *file)
{
	char name[32];
	struct dxgprocess *p = file->driver_priv;
	unsigned long valid;
	int i;

	static_assert(GPUP_NODE_LIMIT == ARRAY_SIZE(p->gpup_jobs));
	static_assert(GPUP_NODE_LIMIT == ARRAY_SIZE(p->gpup_stats));
	drm_show_memory_stats(pr, file);
	if (!p)
		return;
	gpup_sample(p, file->minor->dev);
	valid = smp_load_acquire(&p->gpup_stats_valid);
	for_each_set_bit(i, &valid, GPUP_NODE_LIMIT)
		drm_printf(pr, "drm-engine-%s:\t%llu ns\n",
			   gpup_fdinfo_engine(p, i, name, sizeof(name)),
			   READ_ONCE(p->gpup_stats[i].ns));
	drm_printf(pr, "gpup-bound-bytes:\t%lld\n", atomic64_read(&p->gpup_bound));
	drm_printf(pr, "gpup-error:\t%d\n", atomic_read(&p->gpup_error));
	for (i = 0; i < ARRAY_SIZE(p->gpup_jobs); i++)
		drm_printf(pr, "gpup-jobs-%d:\t%lld\n", i, atomic64_read(&p->gpup_jobs[i]));
}

static int gpup_open(struct drm_device *dev, struct drm_file *file)
{
	struct dxgprocess *p;
	u64 epoch;
	int idx;

	if (!drm_is_render_client(file))
		return 0;
	if (!drm_dev_enter(dev, &idx))
		return -ENODEV;
	epoch = atomic64_read(&generation);
	p = dxgprocess_create();
	if (p && epoch != atomic64_read(&generation)) {
		/* An open spanning reset must not inherit the next epoch. */
		kref_put(&p->process_kref, dxgprocess_release);
		kref_put(&p->process_mem_kref, dxgprocess_mem_release);
		p = NULL;
	}
	drm_dev_exit(idx);
	if (!p)
		return -ENODEV;
	mutex_init(&p->gpup_stats_lock);
	spin_lock_init(&p->gpup_device_lock);
	p->gpup_stats_next = jiffies;
	p->gpup_epoch = epoch;
	p->gpup_cookie = atomic64_inc_return(&cookies);
	atomic64_inc(&clients);
	file->driver_priv = p;
	return 0;
}

static void gpup_close(struct drm_device *dev, struct drm_file *file)
{
	struct dxgprocess *p = file->driver_priv;

	if (p) {
		file->driver_priv = NULL;
		gpup_abort_fences(p->gpup_cookie, -ECANCELED);
		kref_put(&p->process_kref, dxgprocess_release);
		kref_put(&p->process_mem_kref, dxgprocess_mem_release);
		atomic64_dec(&clients);
	}
}

/* Large objects use the chunked PFN list, never a single legacy GPADL.
 * The ordinary per-file and guest accounting still apply at bind time. */
static bool gpup_large_gem(void)
{
	struct dxgglobal *global = dxggbl();

	return global && READ_ONCE(global->map_guest_pages_enabled) &&
	       bound_limit_mb >= 1024 && total_limit_mb >= 1024;
}

static int gpup_info_ioctl(struct drm_device *dev, void *data, struct drm_file *file)
{
	struct gpup_info *info = data;

	if (!file->driver_priv)
		return -EACCES;
	info->abi = GPUP_ABI;
	info->flags = GPUP_CAP_REQUIRED | GPUP_CAP_XE_ROUTES | GPUP_CAP_NEW_CLIENT;
	if (gpup_large_gem())
		info->flags |= GPUP_CAP_LARGE_GEM;
#define GPUP_BIT(name, id) | BIT_ULL(id)
	info->operations = 0 GPUP_OPS(GPUP_BIT);
#undef GPUP_BIT
	return 0;
}

/* Each independent VA allocator needs its own drm_file and dxgprocess.
 * Derive a peer of this render client, never a primary node or a path
 * supplied by userspace. As in DRM leasing, opening the same file gives
 * DRM core a fresh handle table. Recheck access and use current credentials
 * even when a different task originally opened the underlying device.
 */
static int gpup_new_client_ioctl(struct drm_device *dev, void *data, struct drm_file *file)
{
	const struct gpup_new_client *req = data;
	struct dxgprocess *p = file->driver_priv;
	struct file *source = file->filp, *peer;
	struct drm_file *new_file;
	int ret, fd;

	if (!p || p->tgid != current->tgid || !drm_is_render_client(file) ||
	    !source || (source->f_flags & O_ACCMODE) != O_RDWR)
		return -EACCES;
	if (in_compat_syscall() || req->abi != GPUP_ABI)
		return -EOPNOTSUPP;
	if (req->flags)
		return -EINVAL;
	ret = gpup_status(p, 0);
	if (ret)
		return ret;
	ret = file_permission(source, MAY_READ | MAY_WRITE);
	if (ret)
		return ret;
	fd = get_unused_fd_flags(O_CLOEXEC);
	if (fd < 0)
		return fd;
	peer = dentry_open(&source->f_path, O_RDWR, current_cred());
	if (IS_ERR(peer)) {
		ret = PTR_ERR(peer);
		goto fail;
	}
	new_file = peer->private_data;
	if (peer->f_op != source->f_op || !new_file || new_file == file ||
	    new_file->minor != file->minor || !new_file->driver_priv) {
		ret = -ENODEV;
		goto drop;
	}
	ret = gpup_status(p, 0);
	if (ret)
		goto drop;
	/* Returning the fd directly avoids a copy_to_user after fd_install. */
	fd_install(fd, peer);
	return fd;

drop:
	fput(peer);
fail:
	put_unused_fd(fd);
	return ret;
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
	/* Destruction remains available after loss. */
	if (r->operation >= GPUP_OP_DESTROYALLOCATION2 && r->operation <= GPUP_OP_CLOSEADAPTER)
		ret = gpup_dispatch(p, cmd, u64_to_user_ptr(r->payload));
	else {
		ret = gpup_status(p, 0);
		if (!ret) {
			int rc = gpup_dispatch(p, cmd, u64_to_user_ptr(r->payload));

			ret = gpup_status(p, rc);
			if (!rc && ret && r->operation == GPUP_OP_CREATESYNCFILE) {
				/* fd_install already transferred ownership to the
				 * caller. Report loss via the fence, including a
				 * retire racing with event registration. */
				gpup_abort_fences(p->gpup_cookie, ret);
				ret = 0;
			}
		}
	}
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

	ret = gpup_status(p, 0);
	if (ret) {
		drm_dev_exit(idx);
		return ret;
	}
	obj = drm_gem_object_lookup(file, r->handle);
	if (!obj)
		ret = -ENOENT;
	else if (obj->dev != dev || obj->import_attach)
		ret = -EXDEV;
	else
		ret = gpup_status(p, gpup_create_allocation(p, u64_to_user_ptr(r->payload), obj));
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

    if (req->flags || !req->size || req->size > GPUP_LARGE_GEM_SIZE ||
        (req->size > DXGDRM_MAX_SIZE && !gpup_large_gem()))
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
	DRM_IOCTL_DEF_DRV(GPUP_NEW_CLIENT, gpup_new_client_ioctl, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(GPUP_BIND, gpup_bind_ioctl, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(GPUP_RETIRE, gpup_retire_ioctl, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(GPUP_HEALTH, gpup_health_ioctl, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(GPUP_INFO, gpup_info_ioctl, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(GPUP_SUBMIT, gpup_submit_ioctl, DRM_RENDER_ALLOW),
};
static const struct file_operations gpup_fops = {
	.owner = THIS_MODULE,
	DRM_GEM_FOPS,
#ifdef CONFIG_PROC_FS
	.show_fdinfo = drm_show_fdinfo,
#endif
};
static const struct drm_driver gpup_driver = {
	.driver_features = DRIVER_GEM | DRIVER_RENDER | DRIVER_SYNCOBJ | DRIVER_SYNCOBJ_TIMELINE,
	.fops = &gpup_fops,
	.open = gpup_open,
	.postclose = gpup_close,
	.show_fdinfo = gpup_fdinfo,
	.ioctls = gpup_ioctls,
	.num_ioctls = ARRAY_SIZE(gpup_ioctls),
	DRM_GEM_SHMEM_DRIVER_OPS,
	.name = "accelp",
	.desc = "Hyper-V GPU-P render driver",
	.major = 0,
	.minor = 6,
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
