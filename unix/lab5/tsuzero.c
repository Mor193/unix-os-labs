#include <linux/module.h>
#include <linux/init.h>
#include <linux/fs.h>
#include <linux/blkdev.h>
#include <linux/bio.h>
#include <linux/version.h>

#define TSUZERO_NAME "tsuzero"
#define TSUZERO_SECTORS 20480

static int tsuzero_major;
static struct gendisk *tsuzero_disk;

#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 16, 0)
static blk_qc_t tsuzero_submit_bio(struct bio *bio)
#else
static void tsuzero_submit_bio(struct bio *bio)
#endif
{
	struct bio_vec bvec;
	struct bvec_iter iter;

	if (bio_op(bio) != REQ_OP_READ) {
		bio->bi_status = BLK_STS_IOERR;
		bio_endio(bio);
#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 16, 0)
		return BLK_QC_T_NONE;
#else
		return;
#endif
	}

	bio_for_each_segment(bvec, bio, iter) {
		memzero_bvec(&bvec);
	}

	bio_endio(bio);
#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 16, 0)
	return BLK_QC_T_NONE;
#endif
}

static const struct block_device_operations tsuzero_fops = {
	.owner = THIS_MODULE,
	.submit_bio = tsuzero_submit_bio,
};

static int __init tsuzero_init(void)
{
	int ret;

	tsuzero_major = register_blkdev(0, TSUZERO_NAME);
	if (tsuzero_major <= 0)
		return tsuzero_major < 0 ? tsuzero_major : -EBUSY;

#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 9, 0)
	tsuzero_disk = blk_alloc_disk(NUMA_NO_NODE);
#else
	tsuzero_disk = blk_alloc_disk(NULL, NUMA_NO_NODE);
#endif
	if (IS_ERR(tsuzero_disk)) {
		unregister_blkdev(tsuzero_major, TSUZERO_NAME);
		return PTR_ERR(tsuzero_disk);
	}

	tsuzero_disk->major = tsuzero_major;
	tsuzero_disk->first_minor = 0;
	tsuzero_disk->minors = 1;
	snprintf(tsuzero_disk->disk_name, DISK_NAME_LEN, TSUZERO_NAME);
	tsuzero_disk->fops = &tsuzero_fops;
	set_capacity(tsuzero_disk, TSUZERO_SECTORS);

	ret = add_disk(tsuzero_disk);
	if (ret) {
		put_disk(tsuzero_disk);
		unregister_blkdev(tsuzero_major, TSUZERO_NAME);
		return ret;
	}

	return 0;
}

static void __exit tsuzero_exit(void)
{
	del_gendisk(tsuzero_disk);
	put_disk(tsuzero_disk);
	unregister_blkdev(tsuzero_major, TSUZERO_NAME);
}

module_init(tsuzero_init);
module_exit(tsuzero_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Istomin David");
MODULE_DESCRIPTION("Block device /dev/zero simulator");