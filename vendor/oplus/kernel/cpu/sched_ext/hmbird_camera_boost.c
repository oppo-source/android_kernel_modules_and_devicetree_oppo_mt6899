#include <linux/kernel.h>
#include <linux/sysctl.h>
#include <linux/ktime.h>
#include <linux/rwsem.h>
#include <linux/rbtree.h>
#include <linux/jiffies.h>
#include <linux/spinlock.h>
#include <linux/hrtimer.h>
#include <linux/workqueue.h>
#include <kernel/sched/sched.h>

#include "hmbird_camera_boost.h"

#define HMBIRD_CAMERA_BOOST   BIT(28)

#define MAX_NR_PIPELINE   (8)
#define MSEC_PER_SEC    1000L
#define NSEC_PER_MSEC   1000000L
#define JIFFIES_MS      (MSEC_PER_SEC / HZ)
#define FRAME_MAX_UTIL    (1024)

typedef struct pipeline_status {
	unsigned long long start_time;
	unsigned long start_jiffies;
	unsigned long long stage;
	bool finished;
	unsigned long delayed_tick_count;
} pipeline_status_t;

static unsigned long hit_info[2];
static unsigned int boost_threshold = (30 * NSEC_PER_MSEC);
static unsigned int jiffies_delay = 8;
int boost_enable = 0;
raw_spinlock_t pipeline_lock;
pipeline_status_t g_pipeline[MAX_NR_PIPELINE];
static struct hrtimer hrtimer[MAX_NR_PIPELINE];
static DEFINE_RAW_SPINLOCK(camera_boost_lock);

void enable_camera_boost_timer(int pipeline)
{
	ktime_t ktime;

	ktime = ktime_set(0, boost_threshold); // unit: nsec
	hrtimer_start(&hrtimer[pipeline], ktime, HRTIMER_MODE_REL);
}

void disable_camera_boost_timer(int pipeline)
{
	hrtimer_cancel(&hrtimer[pipeline]);
}

enum hrtimer_restart mt_camera_timeout(struct hrtimer *timer)
{
	unsigned long lock_flags;
	int i = 0;
	for (i = 0; i < MAX_NR_PIPELINE; i++) {
		if (&hrtimer[i] == timer) {
			break;
		}
	}

	raw_spin_lock_irqsave(&camera_boost_lock, lock_flags);
	cpufreq_update_util(cpu_rq(0), HMBIRD_CAMERA_BOOST);
	raw_spin_unlock_irqrestore(&camera_boost_lock, lock_flags);

	return HRTIMER_NORESTART;
}

static void track_camera_pipeline_status_locked(int pipeline, int stage)
{
	unsigned long long now = ktime_get_ns();

	if (g_pipeline[pipeline].stage == 1 && stage == 0) {
		g_pipeline[pipeline].start_time = now;
		g_pipeline[pipeline].start_jiffies = jiffies;
		g_pipeline[pipeline].stage = 0;
		g_pipeline[pipeline].finished = false;
		disable_camera_boost_timer(pipeline);
		enable_camera_boost_timer(pipeline);
	} else if (g_pipeline[pipeline].stage == 0 && stage == 1) {
		g_pipeline[pipeline].stage = 1;
		g_pipeline[pipeline].finished = true;
		g_pipeline[pipeline].delayed_tick_count = 0;
		disable_camera_boost_timer(pipeline);
	} else {
		if (printk_ratelimit())
			pr_err("hmbird camera boost err: pipeline[%d].stage:%llu, new stage:%d",
							pipeline, g_pipeline[pipeline].stage, stage);
	}
}

static void camera_boost_init(void)
{
	unsigned long flag;

	raw_spin_lock_init(&pipeline_lock);

	raw_spin_lock_irqsave(&pipeline_lock, flag);
	for (int j = 0; j < MAX_NR_PIPELINE; j++) {
		g_pipeline[j].stage = 1;
		g_pipeline[j].delayed_tick_count = 0;
		g_pipeline[j].start_time = 0;
		g_pipeline[j].finished = true;
	}
	raw_spin_unlock_irqrestore(&pipeline_lock, flag);

	for (int i = 0; i < MAX_NR_PIPELINE; i++) {
		hrtimer_init(&hrtimer[i], CLOCK_MONOTONIC, HRTIMER_MODE_REL);
		hrtimer[i].function = &mt_camera_timeout;
	}
}

static void camera_boost_deinit(void)
{
	for (int i = 0; i < MAX_NR_PIPELINE; i++) {
		hrtimer_cancel(&hrtimer[i]);
	}
}


static int cfg_hit_info_handler(struct ctl_table *table,
				int write, void *buffer, size_t *lenp,
				loff_t *ppos)
{
	int ret = -EPERM;
	static int cached[2] = {-1, -1};
	int pipeline_and_state[2] = {-1, -1};
	char buf[32];
	struct ctl_table tmp = { };
	static DEFINE_MUTEX(mutex);

	if (!boost_enable)
		return ret;

	mutex_lock(&mutex);
	if (!write) {
		ret = scnprintf(buf, sizeof(buf), "%d | %d", cached[0], cached[1]);
		if (ret < 0)
			goto unlock;
		tmp.data = &buf;
		tmp.maxlen = sizeof(buf);
		ret = proc_dostring(&tmp, write, buffer, lenp, ppos);
	} else {
		int pipeline;
		unsigned long flag;
		cached[0] = -1;
		cached[1] = -1;
		tmp.data = &pipeline_and_state;
		tmp.maxlen = sizeof(pipeline_and_state);
		ret = proc_dointvec(&tmp, write, buffer, lenp, ppos);

		if (ret || pipeline_and_state[1] < 0)
			goto unlock;

		pipeline = pipeline_and_state[1] % MAX_NR_PIPELINE;

		raw_spin_lock_irqsave(&pipeline_lock, flag);
		track_camera_pipeline_status_locked(pipeline, pipeline_and_state[0]);
		raw_spin_unlock_irqrestore(&pipeline_lock, flag);

		if (!ret) {
			cached[0] = pipeline_and_state[0];
			cached[1] = pipeline_and_state[1];
		}
	}
unlock:
	mutex_unlock(&mutex);
	return ret;
}

static inline unsigned int u32_devide_roundup(unsigned int a, unsigned int b)
{
	return (a + b - 1) / b;
}

static int cfg_boost_threshold_handler(struct ctl_table *table,
					int write, void *buffer, size_t *lenp,
					loff_t *ppos)
{
	int ret = -EPERM;
	unsigned int val;
	static DEFINE_MUTEX(mutex);

	struct ctl_table tmp = {
		.data = &val,
		.maxlen = sizeof(val),
		.mode = table->mode,
	};

	mutex_lock(&mutex);
	if (!write) {
		val = boost_threshold;
		ret = proc_dointvec(&tmp, write, buffer, lenp, ppos);
	} else {
		ret = proc_dointvec(&tmp, write, buffer, lenp, ppos);
		if (ret)
			goto unlock;
		boost_threshold = val;

		if (boost_threshold < 4 * NSEC_PER_MSEC)
			boost_threshold = 4 * NSEC_PER_MSEC;

		jiffies_delay = u32_devide_roundup(boost_threshold / NSEC_PER_MSEC, JIFFIES_MS);
	}
unlock:
	mutex_unlock(&mutex);
	return ret;
}

static int cfg_boost_enable_handler(struct ctl_table *table,
					int write, void *buffer, size_t *lenp,
					loff_t *ppos)
{
	int ret = -EPERM;
	unsigned int val;
	static DEFINE_MUTEX(mutex);

	struct ctl_table tmp = {
		.data = &val,
		.maxlen = sizeof(val),
		.mode = table->mode,
	};

	mutex_lock(&mutex);
	if (!write) {
		val = boost_enable;
		ret = proc_dointvec(&tmp, write, buffer, lenp, ppos);
	} else {
		ret = proc_dointvec(&tmp, write, buffer, lenp, ppos);
		if (ret)
			goto unlock;
		boost_enable = val;
	}
unlock:
	mutex_unlock(&mutex);
	return ret;
}

static struct ctl_table hmbird_camera_table[] = {
	{
		.procname	= "hit_info",
		.data		= &hit_info,
		.maxlen		= sizeof(unsigned long)*2,
		.mode		= 0666,
		.proc_handler	= cfg_hit_info_handler,
	},
	{
		.procname	= "boost_threshold",
		.data		= &boost_threshold,
		.maxlen		= sizeof(unsigned int),
		.mode		= 0666,
		.proc_handler	= cfg_boost_threshold_handler,
	},
	{
		.procname	= "boost_enable",
		.data		= &boost_enable,
		.maxlen		= sizeof(int),
		.mode		= 0666,
		.proc_handler	= cfg_boost_enable_handler,
	},
};

static struct ctl_table_header *hdr;
int hmbird_camera_init(void)
{
	camera_boost_init();

	hdr = register_sysctl("hmbird_camera", hmbird_camera_table);

	if (!hdr) {
		pr_info("hmbird_minidump_init failed.\n");
	} else {
		pr_info("hmbird_minidump_init success.\n");
	}
	return 0;
}

void hmbird_camera_deinit(void)
{
	if (hdr) {
		unregister_sysctl_table(hdr);
	}

	camera_boost_deinit();
}
