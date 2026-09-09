/**
 * @file blockforge_mod.c
 * @brief BlockForge Linux Kernel Module & Character Device Control Node.
 *
 * Implements /dev/blockforge_ctrl character device and /sys/class/blockforge/
 * sysfs attributes for user/kernel control, telemetry, and command dispatch.
 */

#include <linux/init.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/uaccess.h>
#include <linux/mutex.h>
#include <linux/ktime.h>
#include <linux/slab.h>
#include <linux/version.h>

#include "blockforge_mod.h"
#include "blockforge_bdev.c"

MODULE_LICENSE("GPL");
MODULE_AUTHOR("BlockForge Contributors");
MODULE_DESCRIPTION("BlockForge Character Device Control Driver");
MODULE_VERSION("1.0.0");

/* Global driver device instance */
struct bf_device g_bf_dev;

/* ========================================================================== */
/* Sysfs Attribute Handlers                                                   */
/* ========================================================================== */

static ssize_t version_show(struct device *dev, struct device_attribute *attr, char *buf)
{
    (void)dev;
    (void)attr;
    return scnprintf(buf, PAGE_SIZE, "%u.%u.%u (ABI rev %u)\n",
                     BF_KMOD_VERSION_MAJOR, BF_KMOD_VERSION_MINOR,
                     BF_KMOD_VERSION_PATCH, BF_KMOD_ABI_REVISION);
}

static ssize_t status_show(struct device *dev, struct device_attribute *attr, char *buf)
{
    const char *state_str = "unknown";
    (void)dev;
    (void)attr;

    mutex_lock(&g_bf_dev.lock);
    switch (g_bf_dev.state) {
        case BF_DRIVER_STATE_IDLE:   state_str = "idle"; break;
        case BF_DRIVER_STATE_ACTIVE: state_str = "active"; break;
        case BF_DRIVER_STATE_ERROR:  state_str = "error"; break;
        default:                     state_str = "uninitialized"; break;
    }
    mutex_unlock(&g_bf_dev.lock);

    return scnprintf(buf, PAGE_SIZE, "%s\n", state_str);
}

static ssize_t commands_total_show(struct device *dev, struct device_attribute *attr, char *buf)
{
    uint64_t cmds;
    (void)dev;
    (void)attr;

    mutex_lock(&g_bf_dev.lock);
    cmds = g_bf_dev.total_commands;
    mutex_unlock(&g_bf_dev.lock);

    return scnprintf(buf, PAGE_SIZE, "%llu\n", (unsigned long long)cmds);
}

static ssize_t debug_level_show(struct device *dev, struct device_attribute *attr, char *buf)
{
    uint32_t lvl;
    (void)dev;
    (void)attr;

    mutex_lock(&g_bf_dev.lock);
    lvl = g_bf_dev.debug_level;
    mutex_unlock(&g_bf_dev.lock);

    return scnprintf(buf, PAGE_SIZE, "%u\n", lvl);
}

static ssize_t debug_level_store(struct device *dev, struct device_attribute *attr,
                                const char *buf, size_t count)
{
    unsigned int val;
    int ret;
    (void)dev;
    (void)attr;

    ret = kstrtouint(buf, 10, &val);
    if (ret < 0) {
        return ret;
    }

    mutex_lock(&g_bf_dev.lock);
    g_bf_dev.debug_level = val;
    mutex_unlock(&g_bf_dev.lock);

    return (ssize_t)count;
}

static DEVICE_ATTR_RO(version);
static DEVICE_ATTR_RO(status);
static DEVICE_ATTR_RO(commands_total);
static DEVICE_ATTR_RW(debug_level);

static struct attribute *bf_attrs[] = {
    &dev_attr_version.attr,
    &dev_attr_status.attr,
    &dev_attr_commands_total.attr,
    &dev_attr_debug_level.attr,
    NULL,
};

static const struct attribute_group bf_attr_group = {
    .attrs = bf_attrs,
};

/* ========================================================================== */
/* File Operations                                                            */
/* ========================================================================== */

static int bf_open(struct inode *inode, struct file *filp)
{
    (void)inode;
    (void)filp;

    mutex_lock(&g_bf_dev.lock);
    g_bf_dev.active_clients++;
    if (g_bf_dev.state == BF_DRIVER_STATE_IDLE) {
        g_bf_dev.state = BF_DRIVER_STATE_ACTIVE;
    }
    if (g_bf_dev.debug_level > 0) {
        pr_info(BF_MOD_NAME ": client opened device (active_clients=%u)\n",
                g_bf_dev.active_clients);
    }
    mutex_unlock(&g_bf_dev.lock);

    return 0;
}

static int bf_release(struct inode *inode, struct file *filp)
{
    (void)inode;
    (void)filp;

    mutex_lock(&g_bf_dev.lock);
    if (g_bf_dev.active_clients > 0) {
        g_bf_dev.active_clients--;
    }
    if (g_bf_dev.active_clients == 0 && g_bf_dev.state == BF_DRIVER_STATE_ACTIVE) {
        g_bf_dev.state = BF_DRIVER_STATE_IDLE;
    }
    if (g_bf_dev.debug_level > 0) {
        pr_info(BF_MOD_NAME ": client closed device (remaining_clients=%u)\n",
                g_bf_dev.active_clients);
    }
    mutex_unlock(&g_bf_dev.lock);

    return 0;
}

static long bf_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
    void __user *user_arg = (void __user *)arg;
    (void)filp;

    if (_IOC_TYPE(cmd) != BF_IOCTL_MAGIC) {
        return -ENOTTY;
    }

    switch (cmd) {
        case BF_IOCTL_GET_VERSION: {
            bf_ioctl_version_t ver;
            memset(&ver, 0, sizeof(ver));
            ver.major = BF_KMOD_VERSION_MAJOR;
            ver.minor = BF_KMOD_VERSION_MINOR;
            ver.patch = BF_KMOD_VERSION_PATCH;
            ver.abi_revision = BF_KMOD_ABI_REVISION;
            ver.capabilities = BF_CAP_DIRECT_IO | BF_CAP_BLK_MQ |
                               BF_CAP_NVME_PRP | BF_CAP_RING_BUFFER;
            strncpy(ver.driver_name, BF_MOD_NAME, sizeof(ver.driver_name) - 1);

            if (copy_to_user(user_arg, &ver, sizeof(ver))) {
                return -EFAULT;
            }
            return 0;
        }

        case BF_IOCTL_GET_STATUS: {
            bf_ioctl_status_t status;
            ktime_t now = ktime_get();
            s64 uptime_ns = ktime_to_ns(ktime_sub(now, g_bf_dev.load_time));

            memset(&status, 0, sizeof(status));
            mutex_lock(&g_bf_dev.lock);
            status.state = g_bf_dev.state;
            status.active_clients = g_bf_dev.active_clients;
            status.total_commands = g_bf_dev.total_commands;
            status.total_bytes = g_bf_dev.total_bytes;
            status.uptime_seconds = (uint64_t)(uptime_ns > 0 ? (uptime_ns / 1000000000LL) : 0);
            status.kernel_mem_bytes = sizeof(struct bf_device);
            status.debug_level = g_bf_dev.debug_level;
            mutex_unlock(&g_bf_dev.lock);

            if (copy_to_user(user_arg, &status, sizeof(status))) {
                return -EFAULT;
            }
            return 0;
        }

        case BF_IOCTL_RESET_STATS: {
            mutex_lock(&g_bf_dev.lock);
            g_bf_dev.total_commands = 0;
            g_bf_dev.total_bytes = 0;
            if (g_bf_dev.debug_level > 0) {
                pr_info(BF_MOD_NAME ": stats reset to zero\n");
            }
            mutex_unlock(&g_bf_dev.lock);
            return 0;
        }

        case BF_IOCTL_SUBMIT_CMD: {
            bf_ioctl_cmd_t req;
            ktime_t t_start, t_end;

            if (copy_from_user(&req, user_arg, sizeof(req))) {
                return -EFAULT;
            }

            t_start = ktime_get();

            /* Validate command */
            switch (req.cmd_type) {
                case BF_CMD_TYPE_PING:
                case BF_CMD_TYPE_SYNC:
                case BF_CMD_TYPE_BARRIER:
                case BF_CMD_TYPE_ECHO:
                    break;
                default:
                    return -EINVAL;
            }

            /* Record metrics */
            mutex_lock(&g_bf_dev.lock);
            g_bf_dev.total_commands++;
            g_bf_dev.total_bytes += ((uint64_t)req.num_blocks * (uint64_t)req.block_size);
            mutex_unlock(&g_bf_dev.lock);

            t_end = ktime_get();
            req.latency_ns = (uint64_t)ktime_to_ns(ktime_sub(t_end, t_start));
            req.status = 0;

            if (copy_to_user(user_arg, &req, sizeof(req))) {
                return -EFAULT;
            }
            return 0;
        }

        case BF_IOCTL_REGISTER_RING: {
            bf_ioctl_ring_cfg_t cfg;
            if (copy_from_user(&cfg, user_arg, sizeof(cfg))) {
                return -EFAULT;
            }

            /* Validate ring configuration: non-zero power-of-two */
            if (cfg.ring_entries == 0 || (cfg.ring_entries & (cfg.ring_entries - 1)) != 0) {
                return -EINVAL;
            }
            if (cfg.sq_ring_addr == 0 || cfg.cq_ring_addr == 0) {
                return -EINVAL;
            }

            if (g_bf_dev.debug_level > 0) {
                pr_info(BF_MOD_NAME ": ring buffer registered (entries=%u, sq=0x%llx, cq=0x%llx)\n",
                        cfg.ring_entries, (unsigned long long)cfg.sq_ring_addr,
                        (unsigned long long)cfg.cq_ring_addr);
            }
            return 0;
        }

        default:
            return -ENOTTY;
    }
}

static const struct file_operations bf_fops = {
    .owner          = THIS_MODULE,
    .open           = bf_open,
    .release        = bf_release,
    .unlocked_ioctl = bf_ioctl,
#ifdef CONFIG_COMPAT
    .compat_ioctl   = bf_ioctl,
#endif
};

/* ========================================================================== */
/* Module Lifecycle                                                           */
/* ========================================================================== */

static int __init bf_mod_init(void)
{
    int ret;

    memset(&g_bf_dev, 0, sizeof(g_bf_dev));
    mutex_init(&g_bf_dev.lock);
    g_bf_dev.load_time = ktime_get();
    g_bf_dev.state = BF_DRIVER_STATE_IDLE;
    g_bf_dev.debug_level = 0;

    /* 1. Allocate dynamic character device region */
    ret = alloc_chrdev_region(&g_bf_dev.dev_num, 0, BF_MAX_DEVICES, BF_CHRDEV_NAME);
    if (ret < 0) {
        pr_err(BF_MOD_NAME ": failed to allocate chrdev region (ret=%d)\n", ret);
        goto err_out;
    }

    /* 2. Initialize and register cdev */
    cdev_init(&g_bf_dev.cdev, &bf_fops);
    g_bf_dev.cdev.owner = THIS_MODULE;

    ret = cdev_add(&g_bf_dev.cdev, g_bf_dev.dev_num, BF_MAX_DEVICES);
    if (ret < 0) {
        pr_err(BF_MOD_NAME ": failed to add cdev (ret=%d)\n", ret);
        goto err_unregister_chrdev;
    }

    /* 3. Create sysfs device class (compatible across Linux < 6.4 and >= 6.4) */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)
    g_bf_dev.class = class_create(BF_SYSFS_CLASS_NAME);
#else
    g_bf_dev.class = class_create(THIS_MODULE, BF_SYSFS_CLASS_NAME);
#endif
    if (IS_ERR(g_bf_dev.class)) {
        ret = (int)PTR_ERR(g_bf_dev.class);
        pr_err(BF_MOD_NAME ": failed to create device class (ret=%d)\n", ret);
        goto err_cdev_del;
    }

    /* 4. Create device node (/dev/blockforge_ctrl) */
    g_bf_dev.device = device_create(g_bf_dev.class, NULL, g_bf_dev.dev_num,
                                    NULL, BF_CHRDEV_NAME);
    if (IS_ERR(g_bf_dev.device)) {
        ret = (int)PTR_ERR(g_bf_dev.device);
        pr_err(BF_MOD_NAME ": failed to create device node (ret=%d)\n", ret);
        goto err_class_destroy;
    }

    /* 5. Create sysfs attribute group */
    ret = sysfs_create_group(&g_bf_dev.device->kobj, &bf_attr_group);
    if (ret < 0) {
        pr_warn(BF_MOD_NAME ": failed to create sysfs attributes (ret=%d)\n", ret);
        /* Non-fatal: device can still function via ioctl */
    }

    pr_info(BF_MOD_NAME ": driver initialized (major=%d, minor=%d, node=/dev/%s)\n",
            MAJOR(g_bf_dev.dev_num), MINOR(g_bf_dev.dev_num), BF_CHRDEV_NAME);

    /* 6. Initialize blk-mq virtual block device (/dev/blockforge0) */
    ret = bf_bdev_module_init();
    if (ret < 0) {
        pr_warn(BF_MOD_NAME ": failed to initialize block device (ret=%d), continuing in ctrl-only mode\n", ret);
    }

    return 0;

err_class_destroy:
    class_destroy(g_bf_dev.class);
err_cdev_del:
    cdev_del(&g_bf_dev.cdev);
err_unregister_chrdev:
    unregister_chrdev_region(g_bf_dev.dev_num, BF_MAX_DEVICES);
err_out:
    mutex_destroy(&g_bf_dev.lock);
    return ret;
}

static void __exit bf_mod_exit(void)
{
    bf_bdev_module_exit();

    if (g_bf_dev.device) {
        sysfs_remove_group(&g_bf_dev.device->kobj, &bf_attr_group);
        device_destroy(g_bf_dev.class, g_bf_dev.dev_num);
    }
    if (g_bf_dev.class) {
        class_destroy(g_bf_dev.class);
    }
    cdev_del(&g_bf_dev.cdev);
    unregister_chrdev_region(g_bf_dev.dev_num, BF_MAX_DEVICES);
    mutex_destroy(&g_bf_dev.lock);

    pr_info(BF_MOD_NAME ": driver unloaded cleanly\n");
}

module_init(bf_mod_init);
module_exit(bf_mod_exit);
