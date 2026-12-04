#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/workqueue.h>
#include <linux/slab.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/delay.h>
#include <linux/random.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>
#include <linux/string.h>

#define PROC_NAME "tsulab"
#define WQ_NAME "tsulab_queue"
#define MAX_ACTIVE_WORKS 2
#define INITIAL_WORKS_COUNT 5
#define MAX_BATCH_WORKS 32

enum lab_work_state {
	LAB_CREATED,
	LAB_QUEUED,
	LAB_RUNNING,
	LAB_DONE,
	LAB_CANCELLED
};

struct lab_work {
	struct work_struct work;
	struct list_head list;
	unsigned int id;
	unsigned int stages;
	unsigned int completed;
	unsigned int delay_ms;
	enum lab_work_state state;
	bool cancel_requested;
};

static struct workqueue_struct *tsulab_wq;
static struct proc_dir_entry *proc_entry;
static DEFINE_MUTEX(items_lock);
static LIST_HEAD(items);
static unsigned int next_work_id = 1;
static bool stopping;

static void lab_work_handler(struct work_struct *work)
{
	struct lab_work *item = container_of(work, struct lab_work, work);
	unsigned int stage;

	mutex_lock(&items_lock);
	if (READ_ONCE(item->cancel_requested)) {
		item->state = LAB_CANCELLED;
		mutex_unlock(&items_lock);
		pr_info("tsulab: work %u cancelled before execution\n", item->id);
		return;
	}
	item->state = LAB_RUNNING;
	mutex_unlock(&items_lock);

	pr_info("tsulab: work %u started (stages: %u, stage delay: %u ms)\n",
		item->id, item->stages, item->delay_ms);

	for (stage = 0; stage < item->stages; ++stage) {
		if (READ_ONCE(item->cancel_requested)) {
			mutex_lock(&items_lock);
			item->state = LAB_CANCELLED;
			mutex_unlock(&items_lock);
			pr_info("tsulab: work %u cancelled at stage %u/%u\n",
				item->id, stage + 1, item->stages);
			return;
		}

		pr_info("tsulab: work %u executing stage %u/%u\n",
			item->id, stage + 1, item->stages);

		msleep(item->delay_ms);

		mutex_lock(&items_lock);
		item->completed = stage + 1;
		mutex_unlock(&items_lock);
	}

	mutex_lock(&items_lock);
	if (READ_ONCE(item->cancel_requested)) {
		item->state = LAB_CANCELLED;
		mutex_unlock(&items_lock);
		pr_info("tsulab: work %u cancelled after final stage\n", item->id);
		return;
	}
	item->state = LAB_DONE;
	mutex_unlock(&items_lock);

	pr_info("tsulab: work %u finished (%u/%u stages)\n",
		item->id, item->completed, item->stages);
}

static int enqueue_random_works(unsigned int count)
{
	unsigned int i;

	for (i = 0; i < count; ++i) {
		struct lab_work *item;

		item = kmalloc(sizeof(*item), GFP_KERNEL);
		if (!item)
			return -ENOMEM;

		INIT_WORK(&item->work, lab_work_handler);
		item->stages = 3 + (get_random_u32() % 4);
		item->completed = 0;
		item->delay_ms = 1000 + (get_random_u32() % 1501);
		item->state = LAB_CREATED;
		item->cancel_requested = false;

		mutex_lock(&items_lock);
		if (stopping) {
			mutex_unlock(&items_lock);
			kfree(item);
			return -EBUSY;
		}
		item->id = next_work_id++;
		list_add_tail(&item->list, &items);
		item->state = LAB_QUEUED;
		queue_work(tsulab_wq, &item->work);
		mutex_unlock(&items_lock);

		pr_info("tsulab: work %u queued (stages: %u, delay: %u ms)\n",
			item->id, item->stages, item->delay_ms);
	}

	return 0;
}

static const char *state_to_str(enum lab_work_state state)
{
	switch (state) {
	case LAB_CREATED:
		return "CREATED";
	case LAB_QUEUED:
		return "QUEUED";
	case LAB_RUNNING:
		return "RUNNING";
	case LAB_DONE:
		return "DONE";
	case LAB_CANCELLED:
		return "CANCELLED";
	default:
		return "UNKNOWN";
	}
}

static int lab_show(struct seq_file *file, void *unused)
{
	struct lab_work *item;
	unsigned int created = 0;
	unsigned int queued = 0;
	unsigned int running = 0;
	unsigned int done = 0;
	unsigned int cancelled = 0;

	mutex_lock(&items_lock);
	list_for_each_entry(item, &items, list) {
		switch (item->state) {
		case LAB_CREATED:
			created++;
			break;
		case LAB_QUEUED:
			queued++;
			break;
		case LAB_RUNNING:
			running++;
			break;
		case LAB_DONE:
			done++;
			break;
		case LAB_CANCELLED:
			cancelled++;
			break;
		}
	}

	seq_printf(file, "created: %u\n", created);
	seq_printf(file, "queued: %u\n", queued);
	seq_printf(file, "running: %u\n", running);
	seq_printf(file, "done: %u\n", done);
	seq_printf(file, "cancelled: %u\n", cancelled);

	list_for_each_entry(item, &items, list) {
		seq_printf(file, "work %u: %s (%u/%u stages, %u ms/stage)\n",
			   item->id, state_to_str(item->state),
			   item->completed, item->stages, item->delay_ms);
	}
	mutex_unlock(&items_lock);

	return 0;
}

static int lab_open(struct inode *inode, struct file *file)
{
	return single_open(file, lab_show, NULL);
}

static ssize_t lab_write(struct file *file, const char __user *buffer,
			 size_t size, loff_t *offset)
{
	char command[64];
	char *trimmed;
	size_t length;
	unsigned int count;
	struct lab_work *item;
	int ret;

	if (size == 0)
		return -EINVAL;

	length = min(size, sizeof(command) - 1);
	if (copy_from_user(command, buffer, length))
		return -EFAULT;
	command[length] = '\0';

	trimmed = strim(command);

	if (strcmp(trimmed, "cancel") == 0) {
		mutex_lock(&items_lock);
		list_for_each_entry(item, &items, list) {
			if (item->state == LAB_QUEUED || item->state == LAB_RUNNING) {
				WRITE_ONCE(item->cancel_requested, true);
				if (item->state == LAB_QUEUED && cancel_work(&item->work))
					item->state = LAB_CANCELLED;
			}
		}
		mutex_unlock(&items_lock);
		pr_info("tsulab: cancel requested for active and queued works\n");
		return size;
	}

	if (sscanf(trimmed, "start %u", &count) == 1) {
		if (count == 0 || count > MAX_BATCH_WORKS)
			return -EINVAL;
		ret = enqueue_random_works(count);
		if (ret < 0)
			return ret;
		return size;
	}

	return -EINVAL;
}

static const struct proc_ops tsulab_proc_ops = {
	.proc_open = lab_open,
	.proc_read = seq_read,
	.proc_write = lab_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int __init tsulab_init(void)
{
	int ret;

	tsulab_wq = alloc_workqueue(WQ_NAME, WQ_UNBOUND, MAX_ACTIVE_WORKS);
	if (!tsulab_wq)
		return -ENOMEM;

	proc_entry = proc_create(PROC_NAME, 0666, NULL, &tsulab_proc_ops);
	if (!proc_entry) {
		destroy_workqueue(tsulab_wq);
		return -ENOMEM;
	}

	ret = enqueue_random_works(INITIAL_WORKS_COUNT);
	if (ret < 0) {
		proc_remove(proc_entry);
		mutex_lock(&items_lock);
		stopping = true;
		mutex_unlock(&items_lock);
		flush_workqueue(tsulab_wq);
		destroy_workqueue(tsulab_wq);
		return ret;
	}

	pr_info("tsulab: module loaded, %u works queued (max_active=%d)\n",
		INITIAL_WORKS_COUNT, MAX_ACTIVE_WORKS);
	return 0;
}

static void __exit tsulab_exit(void)
{
	struct lab_work *item, *tmp;
	unsigned int total = 0;
	unsigned int done = 0;
	unsigned int cancelled = 0;

	if (proc_entry)
		proc_remove(proc_entry);

	mutex_lock(&items_lock);
	stopping = true;
	list_for_each_entry(item, &items, list) {
		WRITE_ONCE(item->cancel_requested, true);
	}
	mutex_unlock(&items_lock);

	list_for_each_entry(item, &items, list) {
		if (cancel_work_sync(&item->work)) {
			mutex_lock(&items_lock);
			if (item->state != LAB_DONE)
				item->state = LAB_CANCELLED;
			mutex_unlock(&items_lock);
		}
	}

	mutex_lock(&items_lock);
	list_for_each_entry_safe(item, tmp, &items, list) {
		total++;
		if (item->state == LAB_DONE) {
			done++;
			pr_info("tsulab: work %u summary -> DONE (%u/%u stages)\n",
				item->id, item->completed, item->stages);
		} else {
			cancelled++;
			pr_info("tsulab: work %u summary -> CANCELLED (%u/%u stages)\n",
				item->id, item->completed, item->stages);
		}
		list_del(&item->list);
		kfree(item);
	}
	mutex_unlock(&items_lock);

	if (tsulab_wq)
		destroy_workqueue(tsulab_wq);

	pr_info("tsulab: module unloaded (total: %u, completed: %u, cancelled: %u)\n",
		total, done, cancelled);
}

module_init(tsulab_init);
module_exit(tsulab_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Istomin David");
MODULE_DESCRIPTION("Linux kernel module executing multi-stage works via workqueue");