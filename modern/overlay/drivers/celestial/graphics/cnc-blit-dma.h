/* SPDX-License-Identifier: GPL-2.0-only */
/* Kernel-only ownership for the SDK's twenty-byte DMA descriptor. */
typedef struct BLIT_DMA_BUFFER_STUFF_s {
	u32 phy_addr, kernel_virt_addr, kernel_needed_size;
	u32 user_virt_addr, user_needed_size;
} BLIT_DMA_BUFFER_STUFF_t;

typedef struct CSBlit_Device {
	CSBlit_HW_Device_t hwdev;
	struct kref refs;
	struct platform_device *pdev;
	bool ready, faulted;
} blit_dev;

struct blit_file {
	blit_dev *dev;
	struct mutex dma_user_lock;
	struct list_head buffers;
};
struct blit_buffer {
	struct list_head owner;
	struct kref refs;
	struct delayed_work retire;
	blit_dev *dev;
	void *cpu;
	dma_addr_t dma;
	size_t size;
};
static DEFINE_MUTEX(blit_lock);
static blit_dev *pblit_dev;

static void blit_device_release(struct kref *ref)
{
	blit_dev *dev = container_of(ref, blit_dev, refs);

	platform_device_unregister(dev->pdev);
	kfree(dev);
}

static bool blit_dma_idle(blit_dev *dev)
{
	u32 status, space, depth = GetCMDQueueDepth();

	lockdep_assert_held(&blit_lock);
	if (!depth)
		return false;
	space = ioread32((void __iomem *)(unsigned long)(dev->hwdev.RegBaseAddr + BLIT_REG_CMDQUE_EMPTY_CNT));
	space = (space >> BLIT_REG_CMDQUE_EMPTY_CNT_LSB) &
		((1U << BLIT_REG_CMDQUE_EMPTY_CNT_WIDTH) - 1);
	status = ioread32((void __iomem *)(unsigned long)(dev->hwdev.RegBaseAddr + BLIT_REG_STATUS));
	return space == depth && (status & BIT(BLIT_STATUS_BIT)) &&
		!(status & (BIT(BLIT_AHB_ERR_BIT) | BIT(BLIT_ERR_BIT)));
}

static void blit_retire_buffer(struct work_struct *work)
{
	struct blit_buffer *buffer = container_of(to_delayed_work(work), struct blit_buffer, retire);
	blit_dev *dev = buffer->dev;

	mutex_lock(&blit_lock);
	if (!blit_dma_idle(dev)) {
		/* No file/VMA can use this object now. Retain DMA storage while
		 * a command may still address it; never guess that reset drained it.
		 */
		mutex_unlock(&blit_lock);
		schedule_delayed_work(&buffer->retire, msecs_to_jiffies(100));
		return;
	}
	mutex_unlock(&blit_lock);
	dma_free_coherent(&dev->pdev->dev, buffer->size, buffer->cpu, buffer->dma);
	kfree(buffer);
	kref_put(&dev->refs, blit_device_release);
}

static void blit_buffer_release(struct kref *ref)
{
	struct blit_buffer *buffer = container_of(ref, struct blit_buffer, refs);

	/* VMA close can hold mmap_lock. Free DMA in process context without
	 * taking the controller/usercopy locks from that MMU callback.
	 */
	schedule_delayed_work(&buffer->retire, 0);
}

static int csblit_open(struct inode *inode, struct file *file)
{
	struct blit_file *context = kzalloc(sizeof(*context), GFP_KERNEL);
	int ret = 0;

	if (!context)
		return -ENOMEM;
	mutex_init(&context->dma_user_lock);
	INIT_LIST_HEAD(&context->buffers);
	mutex_lock(&blit_lock);
	if (!pblit_dev || !pblit_dev->ready)
		ret = -ENODEV;
	else {
		context->dev = pblit_dev;
		kref_get(&context->dev->refs);
		file->private_data = context;
	}
	mutex_unlock(&blit_lock);
	if (ret)
		kfree(context);
	return ret;
}

static int csblit_release(struct inode *inode, struct file *file)
{
	struct blit_file *context = file->private_data;
	struct blit_buffer *buffer, *next;

	mutex_lock(&blit_lock);
	list_for_each_entry_safe(buffer, next, &context->buffers, owner) {
		list_del(&buffer->owner);
		kref_put(&buffer->refs, blit_buffer_release);
	}
	mutex_unlock(&blit_lock);
	kref_put(&context->dev->refs, blit_device_release);
	kfree(context);
	return 0;
}

static struct blit_buffer *blit_find_buffer(struct blit_file *context, u32 address)
{
	struct blit_buffer *buffer;

	lockdep_assert_held(&blit_lock);
	list_for_each_entry(buffer, &context->buffers, owner)
		if (buffer->dma == address)
			return buffer;
	return NULL;
}

static int blit_dma_ioctl(struct blit_file *context, unsigned int cmd, unsigned long arg)
{
	BLIT_DMA_BUFFER_STUFF_t request;
	struct blit_buffer *buffer;
	blit_dev *dev = context->dev;
	unsigned int order;
	int ret;

	if (mutex_lock_interruptible(&context->dma_user_lock))
		return -ERESTARTSYS;
	if (copy_from_user(&request, (void __user *)arg, sizeof(request))) {
		ret = -EFAULT;
		goto out;
	}
	mutex_lock(&blit_lock);
	ret = dev->ready ? 0 : -ENODEV;
	buffer = cmd == BLIT_FREE_DMA ? blit_find_buffer(context, request.phy_addr) : NULL;
	mutex_unlock(&blit_lock);
	if (ret)
		goto out;
	if (cmd == BLIT_FREE_DMA) {
		if (!buffer) {
			ret = -ENOENT;
			goto out;
		}
		/* Caller-supplied kernel pointer and size never select storage.
		 * A failed response retains the allocation so FREE can be retried.
		 */
		request.phy_addr = request.kernel_virt_addr = request.kernel_needed_size = 0;
		if (copy_to_user((void __user *)arg, &request, sizeof(request))) {
			ret = -EFAULT;
			goto out;
		}
		mutex_lock(&blit_lock);
		list_del(&buffer->owner);
		mutex_unlock(&blit_lock);
		kref_put(&buffer->refs, blit_buffer_release);
		ret = 0;
		goto out;
	}
	if (!request.user_needed_size) {
		ret = -EINVAL;
		goto out;
	}
	order = get_order(request.user_needed_size);
	if (order > MAX_PAGE_ORDER || order + PAGE_SHIFT >= 32) {
		ret = -E2BIG;
		goto out;
	}
	buffer = kzalloc(sizeof(*buffer), GFP_KERNEL);
	if (!buffer) { ret = -ENOMEM; goto out; }
	buffer->dev = dev;
	buffer->size = PAGE_SIZE << order;
	buffer->cpu = dma_alloc_coherent(&dev->pdev->dev, buffer->size, &buffer->dma, GFP_KERNEL);
	if (!buffer->cpu) { kfree(buffer); ret = -ENOMEM; goto out; }
	if (buffer->dma > U32_MAX || buffer->size - 1 > U32_MAX - buffer->dma) {
		ret = -EOVERFLOW;
		goto free_dma;
	}
	request.phy_addr = buffer->dma;
	/* The shipped ARM library treats this field as opaque. */
	request.kernel_virt_addr = 0;
	request.kernel_needed_size = buffer->size;
	if (copy_to_user((void __user *)arg, &request, sizeof(request))) {
		ret = -EFAULT;
		goto free_dma;
	}
	kref_init(&buffer->refs);
	INIT_DELAYED_WORK(&buffer->retire, blit_retire_buffer);
	mutex_lock(&blit_lock);
	if (!dev->ready) {
		mutex_unlock(&blit_lock);
		ret = -ENODEV;
		goto free_dma;
	}
	kref_get(&dev->refs);
	list_add_tail(&buffer->owner, &context->buffers);
	mutex_unlock(&blit_lock);
	ret = 0;
	goto out;
free_dma:
	/* Unpublished storage has not been submitted to the engine. */
	dma_free_coherent(&dev->pdev->dev, buffer->size, buffer->cpu, buffer->dma);
	kfree(buffer);
out:
	mutex_unlock(&context->dma_user_lock);
	return ret;
}

static void blit_vma_open(struct vm_area_struct *vma)
{
	struct blit_buffer *buffer = vma->vm_private_data;

	kref_get(&buffer->refs);
}
static void blit_vma_close(struct vm_area_struct *vma)
{
	struct blit_buffer *buffer = vma->vm_private_data;

	kref_put(&buffer->refs, blit_buffer_release);
}
static const struct vm_operations_struct blit_vm_ops = {
	.open = blit_vma_open, .close = blit_vma_close,
};

static int csblit_mmap(struct file *file, struct vm_area_struct *vma)
{
	struct blit_file *context = file->private_data;
	struct blit_buffer *buffer;
	const struct vm_operations_struct *original_ops = vma->vm_ops;
	unsigned long page, pages;
	int ret = -ENOENT;

	mutex_lock(&blit_lock);
	if (!context->dev->ready) { ret = -ENODEV; goto out; }
	list_for_each_entry(buffer, &context->buffers, owner) {
		page = buffer->dma >> PAGE_SHIFT;
		pages = buffer->size >> PAGE_SHIFT;
		if (vma->vm_pgoff < page || vma->vm_pgoff - page >= pages)
			continue;
		if (vma_pages(vma) > pages - (vma->vm_pgoff - page)) {
			ret = -EINVAL;
			goto out;
		}
		vma->vm_pgoff -= page;
		ret = dma_mmap_coherent(&context->dev->pdev->dev, vma, buffer->cpu, buffer->dma, buffer->size);
		if (ret) goto out;
		/* This SoC uses the direct/PFN DMA backend. Do not replace an
		 * unexpected backend's private fault/close state.
		 */
		if (vma->vm_ops != original_ops || vma->vm_private_data) { ret = -EOPNOTSUPP; goto out; }
		vma->vm_private_data = buffer;
		vma->vm_ops = &blit_vm_ops;
		kref_get(&buffer->refs);
		break;
	}
out:
	mutex_unlock(&blit_lock);
	return ret;
}
