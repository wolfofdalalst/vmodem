// SPDX-License-Identifier: GPL-2.0
/*
 * atmodem - virtual AT-command modem emulator character device (POC)
 *
 * Exposes /dev/atmodem0. Writing an AT command stores + evaluates it
 * immediately; the formatted response is then available to read() until
 * drained, at which point read() returns 0 (EOF) until the next write().
 */

#include <linux/module.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/printk.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/uaccess.h>
#include <linux/spinlock.h>
#include <linux/atomic.h>
#include <linux/timer.h>
#include <linux/jiffies.h>
#include <linux/version.h>
#include <linux/random.h>
#include <linux/ctype.h>
#include <linux/string.h>
#include <linux/minmax.h>
#include <linux/errno.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/ioctl.h>

#define DEVICE_NAME	"atmodem0"
#define CLASS_NAME	"atmodem"
#define PROC_NAME	"atmodem"
#define CMD_BUF_SIZE	128
#define RESP_BUF_SIZE	128
#define REG_DELAY_MS	3000

/* ioctl reset: no separate uapi header for a single-command POC ioctl;
 * a real driver would put this in a shared include/uapi/ header instead.
 */
#define ATMODEM_IOC_MAGIC	'a'
#define ATMODEM_IOC_RESET	_IO(ATMODEM_IOC_MAGIC, 0)

/* class_create() dropped its owner argument in Linux 6.4. */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)
#define atmodem_class_create(name) class_create(name)
#else
#define atmodem_class_create(name) class_create(THIS_MODULE, name)
#endif

/* del_timer_sync() was renamed timer_delete_sync() in Linux 6.9. */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 9, 0)
#define atmodem_timer_delete_sync(t) timer_delete_sync(t)
#else
#define atmodem_timer_delete_sync(t) del_timer_sync(t)
#endif

enum modem_state {
	STATE_SEARCHING,
	STATE_REGISTERED,
	STATE_CONNECTED,
};

static dev_t atmodem_devt;
static struct cdev atmodem_cdev;
static struct class *atmodem_class;
static struct device *atmodem_device;
static struct timer_list atmodem_reg_timer;
static struct proc_dir_entry *atmodem_proc;

/* Single fixed device node, no multi-instance support: one global,
 * spinlock-protected state block is enough. The spinlock (not a mutex)
 * is required because the registration timer below mutates this state
 * from softirq context, not just from open/read/write syscalls.
 */
static spinlock_t atmodem_lock;
static enum modem_state atmodem_state = STATE_SEARCHING;
static char atmodem_resp[RESP_BUF_SIZE];
static size_t atmodem_resp_len;
static size_t atmodem_resp_pos;

/* Only one opener at a time, mirroring a real serial port being
 * exclusive to a single session; avoids concurrent writers racing
 * the shared state machine.
 */
static atomic_t atmodem_is_open = ATOMIC_INIT(0);

/* Caller must hold atmodem_lock. */
static void atmodem_set_response_locked(const char *s)
{
	size_t n = strlen(s);

	if (n >= sizeof(atmodem_resp))
		n = sizeof(atmodem_resp) - 1;
	memcpy(atmodem_resp, s, n);
	atmodem_resp[n] = '\0';
	atmodem_resp_len = n;
	atmodem_resp_pos = 0;
}

static void atmodem_process_command(const char *cmd)
{
	char resp[RESP_BUF_SIZE];
	unsigned long flags;
	enum modem_state st;
	int sig;

	spin_lock_irqsave(&atmodem_lock, flags);
	st = atmodem_state;

	if (strcmp(cmd, "AT") == 0) {
		snprintf(resp, sizeof(resp), "\r\nOK\r\n");
	} else if (strcmp(cmd, "AT+CREG?") == 0) {
		snprintf(resp, sizeof(resp), "\r\n+CREG: 0,%d\r\n\r\nOK\r\n",
			 st == STATE_SEARCHING ? 0 : 1);
	} else if (strcmp(cmd, "AT+CSQ") == 0) {
		/* 99 is the standard GSM "signal not known/detectable" value. */
		sig = st == STATE_SEARCHING ? 99 : (int)(get_random_u32() % 32);
		snprintf(resp, sizeof(resp), "\r\n+CSQ: %d,99\r\n\r\nOK\r\n", sig);
	} else if (strncmp(cmd, "ATD", 3) == 0) {
		if (st == STATE_SEARCHING) {
			snprintf(resp, sizeof(resp), "\r\nNO CARRIER\r\n");
		} else if (st == STATE_REGISTERED) {
			atmodem_state = STATE_CONNECTED;
			snprintf(resp, sizeof(resp), "\r\nCONNECT\r\n");
		} else {
			/* already CONNECTED: dialing again is an error, as on a real modem */
			snprintf(resp, sizeof(resp), "\r\nERROR\r\n");
		}
	} else if (strcmp(cmd, "ATH") == 0) {
		if (st == STATE_CONNECTED)
			atmodem_state = STATE_REGISTERED;
		/* hangup with nothing to hang up on is a harmless no-op */
		snprintf(resp, sizeof(resp), "\r\nOK\r\n");
	} else if (strcmp(cmd, "AT+CGMI") == 0) {
		snprintf(resp, sizeof(resp), "\r\nVMODEM\r\n\r\nOK\r\n");
	} else if (strcmp(cmd, "ATI") == 0) {
		snprintf(resp, sizeof(resp),
			 "\r\nVMODEM Virtual Modem v0.1\r\n\r\nOK\r\n");
	} else {
		snprintf(resp, sizeof(resp), "\r\nERROR\r\n");
	}

	atmodem_set_response_locked(resp);
	spin_unlock_irqrestore(&atmodem_lock, flags);
}

static void atmodem_reg_timer_cb(struct timer_list *t)
{
	unsigned long flags;

	spin_lock_irqsave(&atmodem_lock, flags);
	if (atmodem_state == STATE_SEARCHING)
		atmodem_state = STATE_REGISTERED;
	spin_unlock_irqrestore(&atmodem_lock, flags);
}

static const char *atmodem_state_name(enum modem_state st)
{
	switch (st) {
	case STATE_SEARCHING:
		return "SEARCHING";
	case STATE_REGISTERED:
		return "REGISTERED";
	case STATE_CONNECTED:
		return "CONNECTED";
	default:
		return "UNKNOWN";
	}
}

static int atmodem_proc_show(struct seq_file *m, void *v)
{
	unsigned long flags;
	enum modem_state st;

	spin_lock_irqsave(&atmodem_lock, flags);
	st = atmodem_state;
	spin_unlock_irqrestore(&atmodem_lock, flags);

	seq_printf(m, "state: %s\n", atmodem_state_name(st));
	return 0;
}

static int atmodem_proc_open(struct inode *inode, struct file *file)
{
	return single_open(file, atmodem_proc_show, NULL);
}

static const struct proc_ops atmodem_proc_ops = {
	.proc_open = atmodem_proc_open,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static long atmodem_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	unsigned long flags;

	switch (cmd) {
	case ATMODEM_IOC_RESET:
		spin_lock_irqsave(&atmodem_lock, flags);
		atmodem_state = STATE_SEARCHING;
		atmodem_resp_len = 0;
		atmodem_resp_pos = 0;
		spin_unlock_irqrestore(&atmodem_lock, flags);
		/* Re-arm the registration timer so the demo sequence can be
		 * repeated without rmmod/insmod.
		 */
		mod_timer(&atmodem_reg_timer, jiffies + msecs_to_jiffies(REG_DELAY_MS));
		return 0;
	default:
		return -ENOTTY;
	}
}

static int atmodem_open(struct inode *inode, struct file *file)
{
	if (atomic_cmpxchg(&atmodem_is_open, 0, 1) != 0)
		return -EBUSY;
	return 0;
}

static int atmodem_release(struct inode *inode, struct file *file)
{
	atomic_set(&atmodem_is_open, 0);
	return 0;
}

static ssize_t atmodem_write(struct file *file, const char __user *buf,
			      size_t count, loff_t *ppos)
{
	char cmd[CMD_BUF_SIZE];
	/* Oversized writes are silently truncated to the command buffer,
	 * not rejected: real AT commands are always short.
	 */
	size_t copied = min(count, sizeof(cmd) - 1);
	size_t len = copied;
	size_t i;

	if (copy_from_user(cmd, buf, copied))
		return -EFAULT;
	cmd[copied] = '\0';

	while (len > 0 && (cmd[len - 1] == '\r' || cmd[len - 1] == '\n' ||
			    cmd[len - 1] == ' ' || cmd[len - 1] == '\t'))
		cmd[--len] = '\0';

	for (i = 0; i < len; i++)
		cmd[i] = toupper(cmd[i]);

	atmodem_process_command(cmd);

	return copied;
}

static ssize_t atmodem_read(struct file *file, char __user *buf,
			     size_t count, loff_t *ppos)
{
	char local[RESP_BUF_SIZE];
	size_t avail, to_copy;
	unsigned long flags;

	/* copy_to_user() can sleep and must not be called under a spinlock,
	 * so snapshot into a stack buffer first and release the lock before
	 * touching user memory.
	 */
	spin_lock_irqsave(&atmodem_lock, flags);
	if (atmodem_resp_pos >= atmodem_resp_len) {
		spin_unlock_irqrestore(&atmodem_lock, flags);
		return 0;
	}
	avail = atmodem_resp_len - atmodem_resp_pos;
	to_copy = min(count, avail);
	memcpy(local, atmodem_resp + atmodem_resp_pos, to_copy);
	spin_unlock_irqrestore(&atmodem_lock, flags);

	if (copy_to_user(buf, local, to_copy))
		return -EFAULT;

	spin_lock_irqsave(&atmodem_lock, flags);
	atmodem_resp_pos += to_copy;
	spin_unlock_irqrestore(&atmodem_lock, flags);

	return to_copy;
}

static const struct file_operations atmodem_fops = {
	.owner = THIS_MODULE,
	.open = atmodem_open,
	.release = atmodem_release,
	.read = atmodem_read,
	.write = atmodem_write,
	.unlocked_ioctl = atmodem_ioctl,
};

static int __init atmodem_init(void)
{
	int ret;

	ret = alloc_chrdev_region(&atmodem_devt, 0, 1, DEVICE_NAME);
	if (ret < 0) {
		pr_err("atmodem: failed to allocate chrdev region\n");
		return ret;
	}

	cdev_init(&atmodem_cdev, &atmodem_fops);
	atmodem_cdev.owner = THIS_MODULE;

	ret = cdev_add(&atmodem_cdev, atmodem_devt, 1);
	if (ret < 0) {
		pr_err("atmodem: failed to add cdev\n");
		goto err_chrdev;
	}

	atmodem_class = atmodem_class_create(CLASS_NAME);
	if (IS_ERR(atmodem_class)) {
		ret = PTR_ERR(atmodem_class);
		pr_err("atmodem: failed to create class\n");
		goto err_cdev;
	}

	atmodem_device = device_create(atmodem_class, NULL, atmodem_devt, NULL,
					DEVICE_NAME);
	if (IS_ERR(atmodem_device)) {
		ret = PTR_ERR(atmodem_device);
		pr_err("atmodem: failed to create device\n");
		goto err_class;
	}

	atmodem_proc = proc_create(PROC_NAME, 0444, NULL, &atmodem_proc_ops);
	if (!atmodem_proc) {
		pr_err("atmodem: failed to create /proc/%s\n", PROC_NAME);
		ret = -ENOMEM;
		goto err_device;
	}

	spin_lock_init(&atmodem_lock);
	atmodem_state = STATE_SEARCHING;
	atmodem_resp_len = 0;
	atmodem_resp_pos = 0;

	timer_setup(&atmodem_reg_timer, atmodem_reg_timer_cb, 0);
	mod_timer(&atmodem_reg_timer, jiffies + msecs_to_jiffies(REG_DELAY_MS));

	pr_info("atmodem: loaded, /dev/%s ready (state=SEARCHING)\n", DEVICE_NAME);
	return 0;

err_device:
	device_destroy(atmodem_class, atmodem_devt);
err_class:
	class_destroy(atmodem_class);
err_cdev:
	cdev_del(&atmodem_cdev);
err_chrdev:
	unregister_chrdev_region(atmodem_devt, 1);
	return ret;
}

static void __exit atmodem_exit(void)
{
	atmodem_timer_delete_sync(&atmodem_reg_timer);
	remove_proc_entry(PROC_NAME, NULL);
	device_destroy(atmodem_class, atmodem_devt);
	class_destroy(atmodem_class);
	cdev_del(&atmodem_cdev);
	unregister_chrdev_region(atmodem_devt, 1);
	pr_info("atmodem: unloaded\n");
}

module_init(atmodem_init);
module_exit(atmodem_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Ayush Gupta");
MODULE_DESCRIPTION("Virtual AT-command modem emulator character device (POC)");
MODULE_VERSION("0.1");
