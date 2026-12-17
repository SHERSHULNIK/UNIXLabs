#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/random.h>
#include <linux/workqueue.h>

#define JOB_COUNT 3

static const char * const stage_names[] = {
	"prepare",
	"process",
	"verify",
};

struct tsulab_job {
	struct work_struct work;
	unsigned int id;
	unsigned int delay_ms[ARRAY_SIZE(stage_names)];
};

static struct workqueue_struct *job_queue;
static struct tsulab_job jobs[JOB_COUNT];

static void run_job(struct work_struct *work)
{
	struct tsulab_job *job = container_of(work, struct tsulab_job, work);
	size_t stage;

	for (stage = 0; stage < ARRAY_SIZE(stage_names); ++stage) {
		pr_info("tsulab_workqueue: job %u, stage %zu/%zu (%s), %u ms\n",
			job->id, stage + 1, ARRAY_SIZE(stage_names),
			stage_names[stage], job->delay_ms[stage]);
		msleep(job->delay_ms[stage]);
	}

	pr_info("tsulab_workqueue: job %u completed\n", job->id);
}

static int __init tsulab_workqueue_init(void)
{
	unsigned int i;
	size_t stage;

	job_queue = alloc_ordered_workqueue("tsulab_workqueue", 0);
	if (!job_queue)
		return -ENOMEM;

	for (i = 0; i < JOB_COUNT; ++i) {
		jobs[i].id = i + 1;
		for (stage = 0; stage < ARRAY_SIZE(stage_names); ++stage)
			jobs[i].delay_ms[stage] = 1000 + get_random_u32_below(501);
		INIT_WORK(&jobs[i].work, run_job);
		queue_work(job_queue, &jobs[i].work);
	}

	pr_info("tsulab_workqueue: queued %d jobs, one active at a time\n",
		JOB_COUNT);
	return 0;
}

static void __exit tsulab_workqueue_exit(void)
{
	destroy_workqueue(job_queue);
	pr_info("tsulab_workqueue: unloaded, %d jobs completed, 0 cancelled\n",
		JOB_COUNT);
}

module_init(tsulab_workqueue_init);
module_exit(tsulab_workqueue_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("TSU laboratory module with a dedicated workqueue");
