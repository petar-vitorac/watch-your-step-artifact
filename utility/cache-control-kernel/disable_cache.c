#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/smp.h>
#include <linux/miscdevice.h>
#include <linux/fs.h>
#include <asm/msr.h>
#include <asm/processor.h>

MODULE_LICENSE("GPL");
MODULE_AUTHOR("XX");
MODULE_DESCRIPTION("Kernel module to disable and restore CPU caches on a specified core");

#ifndef MSR_IA32_MTRR_DEF_TYPE
#define MSR_IA32_MTRR_DEF_TYPE 0x2FF
#endif

static unsigned long long orig_mtrr_def_type;
static unsigned long orig_cr0;
static int target_cpu = 10;

static void disable_cache_on_cpu(void *info)
{

    printk(KERN_INFO "going to disable cache.");
    unsigned long cr0;

    preempt_disable();
    cr0 = read_cr0();
    orig_cr0 = cr0;

    cr0 |= (1 << 30);
    cr0 &= ~(1 << 29);
    write_cr0(cr0);

    asm volatile("wbinvd" ::: "memory");

    rdmsrl(MSR_IA32_MTRR_DEF_TYPE, orig_mtrr_def_type);
    wrmsrl(MSR_IA32_MTRR_DEF_TYPE, 0);

    preempt_enable();
    printk(KERN_INFO "cache disabled.");
}

static void restore_cache_on_cpu(void *info)
{
    printk(KERN_INFO "going to enable cache.");
    unsigned long cr0;

    preempt_disable();

    cr0 = orig_cr0;
    write_cr0(cr0);

    wrmsrl(MSR_IA32_MTRR_DEF_TYPE, orig_mtrr_def_type);

    asm volatile("wbinvd" ::: "memory");

    preempt_enable();
    printk(KERN_INFO "cache enabled.");
}



#define DEVICE_NAME "cache_control"

static long cache_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
    printk(KERN_INFO "cache ctrl dev received msg");
    int ret;
    switch (cmd)
    {
    case 0:
        ret = smp_call_function_single(target_cpu, disable_cache_on_cpu, NULL, 1);
        return ret;
    case 1:
        ret = smp_call_function_single(target_cpu, restore_cache_on_cpu, NULL, 1);
        return ret;
    default:
        return -EINVAL;
    }
}

static const struct file_operations cache_fops = {
    .owner = THIS_MODULE,
    .unlocked_ioctl = cache_ioctl,
};

static struct miscdevice cache_misc_device = {
    .minor = MISC_DYNAMIC_MINOR,
    .name = DEVICE_NAME,
    .fops = &cache_fops,
    .mode = 0666,
};

static int __init cache_disable_init(void)
{
    int ret;
    ret = misc_register(&cache_misc_device);
    if (ret)
        return ret;

    printk(KERN_INFO "cache_control device registered\n");
    return 0;
}

static void __exit cache_disable_exit(void)
{
    misc_deregister(&cache_misc_device);
    printk(KERN_INFO "cache_control device unregistered\n");
}

module_init(cache_disable_init);
module_exit(cache_disable_exit);
